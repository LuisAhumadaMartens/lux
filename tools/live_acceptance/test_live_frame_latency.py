import contextlib
import datetime
import functools
import http.client
import http.server
import pathlib
import socketserver
import subprocess
import tempfile
import threading
import unittest
import urllib.parse
from unittest.mock import Mock, patch

from live_acceptance import CheckFailed
from live_frame_latency import (HEIGHT, LL_HLS_LATENCY_URL, LL_HLS_PUBLISH_URL, PROTOCOLS,
                                RTMP_LATENCY_URL, RTSP_LATENCY_URL, SRT_LATENCY_URL, STREAM, WIDTH,
                                LowLatencyDashHandler, check_chunked_delivery,
                                check_continuous_playback, check_live_playback,
                                check_low_latency_playback, check_udp_playback, find_segment,
                                frame_latencies, growing_file, ll_dash_output, ll_hls_origin,
                                rtmp_origin, rtp_origin, rtsp_origin, srt_origin, stamped_frame,
                                udp_origin, wait_for_playlist, wait_for_rtsp_stream)


def presented(frame, time):
    return {"kind": "video_presented", "stream": STREAM, "frame": frame, "t": time}


class FrameStampTest(unittest.TestCase):
    def test_frame_id_and_stream_survive_the_complementary_luma_grid(self):
        frame_number = 0x01021F
        plane = stamped_frame(frame_number)
        expected = 0x80000000 | (STREAM << 24) | frame_number
        self.assertEqual(len(plane), WIDTH * HEIGHT * 3 // 2)
        levels = []
        for index in range(64):
            x = (2 * (index % 8) + 1) * WIDTH // 32
            y = (2 * (index // 8) + 1) * HEIGHT // 32
            levels.append(plane[y * WIDTH + x])
        for index, (direct, complement) in enumerate(zip(levels[:32], levels[32:])):
            bit = (expected >> (31 - index)) & 1
            self.assertEqual((direct, complement), (235, 16) if bit else (16, 235))


class FrameLatenciesTest(unittest.TestCase):
    @patch("live_frame_latency.MIN_PRESENTED_FRAMES", 2)
    def test_measures_recorded_observations_without_filling_dropped_frames(self):
        records = [{"kind": "video_dropped", "frame": 9},
                   presented(8, 900), presented(10, 1300)]
        self.assertEqual(frame_latencies(records, {8: 100, 10: 300}), [
            {"frame": 8, "source_ns": 100, "presentation_ns": 900, "latency_ns": 800},
            {"frame": 10, "source_ns": 300, "presentation_ns": 1300, "latency_ns": 1000},
        ])

    def test_rejects_unknown_or_missing_frame_stamps(self):
        for record in (presented(5, 1000), {"kind": "video_presented", "t": 1000},
                       dict(presented(3, 1000), stream=STREAM + 1)):
            with self.subTest(record=record), self.assertRaisesRegex(CheckFailed, "no source stamp"):
                frame_latencies([record], {3: 100})

    def test_rejects_duplicate_frames_and_reversed_timestamps(self):
        for second in (presented(3, 1100), presented(4, 900)):
            with self.subTest(second=second), self.assertRaisesRegex(CheckFailed, "out of order"):
                frame_latencies([presented(3, 1000), second], {3: 100, 4: 200})

    def test_rejects_different_clock_epochs(self):
        for timestamp in (99, 20_000_000_101):
            with self.subTest(timestamp=timestamp), self.assertRaisesRegex(CheckFailed, "implausible"):
                frame_latencies([presented(1, timestamp)], {1: 100})

    def test_rejects_lost_evidence(self):
        with self.assertRaisesRegex(CheckFailed, "lost records"):
            frame_latencies([{"kind": "lost", "count": 1}], {})

    def test_rejects_incomplete_measurements(self):
        with self.assertRaisesRegex(CheckFailed, "found 0"):
            frame_latencies([], {})


class PlaybackEvidenceTest(unittest.TestCase):
    def test_udp_uses_playing_event_without_adaptive_live_timeline(self):
        result = subprocess.CompletedProcess(["lux-cli"], 0)
        records = [{"kind": "media_event", "event": "playing"}]
        check_udp_playback(result, records)
        with self.assertRaisesRegex(CheckFailed, "live presentation"):
            check_live_playback(result, records)

    def test_udp_requires_playing_and_successful_exit(self):
        with self.assertRaisesRegex(CheckFailed, "did not reach playing"):
            check_udp_playback(subprocess.CompletedProcess(["lux-cli"], 0), [])
        with self.assertRaisesRegex(CheckFailed, "exited 1"):
            check_udp_playback(subprocess.CompletedProcess(["lux-cli"], 1), [
                {"kind": "media_event", "event": "playing"},
            ])

    def test_continuous_playback_requires_sound_and_rejects_stalls_after_startup(self):
        result = subprocess.CompletedProcess(["lux-cli"], 0)
        records = [{"kind": "media_event", "event": "playing"},
                   {"kind": "media_event", "event": "timeupdate", "current_time_us": 5_000_000}]
        records.extend(presented(frame, frame) for frame in range(100))
        with self.assertRaisesRegex(CheckFailed, "no audio"):
            check_continuous_playback(result, records)
        records.append({"kind": "audio_rendered"})
        check_continuous_playback(result, records)
        records.append({"kind": "media_event", "event": "waiting"})
        with self.assertRaisesRegex(CheckFailed, "stalled"):
            check_continuous_playback(result, records)


class LowLatencyEvidenceTest(unittest.TestCase):
    result = subprocess.CompletedProcess(["lux-cli"], 0)

    def records(self, target_us):
        return [{"kind": "media_event", "event": "playing"},
                {"kind": "live", "trigger": "playing", "target_latency_us": target_us}]

    def test_accepts_a_target_within_two_segments(self):
        check_low_latency_playback(self.result, self.records(500_000))

    def test_rejects_regular_latency_and_a_missing_target(self):
        with self.assertRaisesRegex(CheckFailed, "not low latency"):
            check_low_latency_playback(self.result, self.records(6_000_000))
        with self.assertRaisesRegex(CheckFailed, "no target latency"):
            check_low_latency_playback(self.result, self.records(None))

    def test_rejects_stalls_after_startup(self):
        records = self.records(500_000) + [{"kind": "media_event", "event": "waiting"}]
        with self.assertRaisesRegex(CheckFailed, "stalled 1 times"):
            check_low_latency_playback(self.result, records)


class LowLatencyOriginTest(unittest.TestCase):
    def test_publishes_over_rtmp_and_plays_the_playlist_once_it_is_served(self):
        @contextlib.contextmanager
        def publisher(_directory, url):
            self.assertEqual(url, LL_HLS_PUBLISH_URL)
            yield threading.Event()

        with patch("live_frame_latency.rtmp_publisher", publisher), \
                patch("live_frame_latency.wait_for_playlist") as wait, \
                ll_hls_origin(pathlib.Path("unused"), "ca.pem") as url:
            self.assertEqual(url, LL_HLS_LATENCY_URL)
        self.assertEqual(wait.call_args.args[:2], (LL_HLS_LATENCY_URL, "ca.pem"))

    def test_retries_until_the_playlist_is_served(self):
        response = Mock()
        response.read.return_value = b"#EXTM3U\n"
        opened = [OSError("not ready"), contextlib.nullcontext(response)]
        stop = Mock()
        with patch("live_frame_latency.ssl.create_default_context"), \
                patch("live_frame_latency.urllib.request.urlopen", side_effect=opened):
            wait_for_playlist(LL_HLS_LATENCY_URL, None, stop)
        stop.wait.assert_called_once()

    def test_bounds_the_wait_for_a_playlist(self):
        stop = Mock()
        with patch("live_frame_latency.ssl.create_default_context"), \
                patch("live_frame_latency.time.monotonic", side_effect=[0, 0, 21]), \
                patch("live_frame_latency.urllib.request.urlopen", side_effect=OSError), \
                self.assertRaisesRegex(CheckFailed, "no playlist"):
            wait_for_playlist(LL_HLS_LATENCY_URL, None, stop)

    def test_the_configuration_serves_both_urls_over_tls(self):
        directory = pathlib.Path(__file__).parent
        configuration = (directory / "mediamtx_ll.yml").read_text(encoding="utf-8")
        publish, path = LL_HLS_PUBLISH_URL.split("://", 1)[1].split("/", 1)
        play = LL_HLS_LATENCY_URL.split("://", 1)[1].split("/", 1)
        self.assertEqual(play[1], path + "/index.m3u8")
        self.assertIn(f"\nrtmpAddress: {publish}\n", configuration)
        self.assertIn(f"\nhlsAddress: {play[0]}\n", configuration)
        self.assertIn(f"\n  {path}:\n", configuration)
        for line in ("hlsEncryption: true", "hlsVariant: lowLatency"):
            self.assertIn(f"\n{line}\n", configuration)
        serve = (directory / "serve.sh").read_text(encoding="utf-8")
        self.assertIn("mediamtx_ll.yml", serve)
        for address in (publish, play[0]):
            self.assertIn(f"/dev/tcp/{address.replace(':', '/')}", serve)


class ScriptedEncoder:
    def __init__(self, *steps):
        self.steps = list(steps)

    def wait(self, _interval):
        if not self.steps:
            return True
        self.steps.pop(0)()
        return False


def append(path, data):
    with path.open("ab") as output:
        output.write(data)


class GrowingSegmentTest(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.directory = pathlib.Path(temporary.name)
        self.complete = self.directory / "chunk-stream0-00001.m4s"
        self.partial = self.directory / "chunk-stream0-00001.m4s.tmp"

    def test_a_finished_segment_wins_over_its_temporary_file(self):
        self.assertIsNone(find_segment(self.directory, self.complete.name))
        self.partial.write_bytes(b"a")
        self.assertEqual(find_segment(self.directory, self.complete.name), self.partial)
        self.complete.write_bytes(b"ab")
        self.assertEqual(find_segment(self.directory, self.complete.name), self.complete)

    def test_follows_every_write_until_the_encoder_renames_the_file(self):
        self.partial.write_bytes(b"one")

        def finish():
            append(self.partial, b"three")
            self.partial.rename(self.complete)

        encoder = ScriptedEncoder(lambda: append(self.partial, b"two"), finish)
        with self.partial.open("rb") as source:
            pieces = list(growing_file(source, self.partial, encoder))
        self.assertEqual(pieces, [b"one", b"two", b"three"])

    def test_gives_up_on_a_segment_the_encoder_never_completes(self):
        self.partial.write_bytes(b"one")
        with self.partial.open("rb") as source, \
                self.assertRaisesRegex(TimeoutError, "was not completed"):
            list(growing_file(source, self.partial, ScriptedEncoder()))


class LowLatencyDashOriginTest(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.directory = pathlib.Path(temporary.name)
        self.deliveries = []
        self.encoder = ScriptedEncoder()
        handler = functools.partial(LowLatencyDashHandler, directory=self.directory,
                                    deliveries=self.deliveries, stop=self.encoder)
        server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), handler)
        thread = threading.Thread(target=server.serve_forever)
        thread.start()
        self.addCleanup(server.server_close)
        self.addCleanup(thread.join)
        self.addCleanup(server.shutdown)
        self.port = server.server_port

    def get(self, path):
        connection = http.client.HTTPConnection("127.0.0.1", self.port, timeout=10)
        self.addCleanup(connection.close)
        connection.request("GET", path)
        response = connection.getresponse()
        return response, response.read()

    def test_streams_a_segment_while_it_is_being_written(self):
        partial = self.directory / "chunk-stream0-00002.m4s.tmp"
        complete = self.directory / "chunk-stream0-00002.m4s"
        partial.write_bytes(b"first")

        def finish():
            append(partial, b"last")
            partial.rename(complete)

        self.encoder.steps = [finish]
        response, body = self.get(f"/{complete.name}")
        self.assertEqual((response.status, body), (200, b"firstlast"))
        self.assertEqual(response.getheader("Transfer-Encoding"), "chunked")
        response, body = self.get(f"/{complete.name}")
        self.assertEqual((response.status, body), (200, b"firstlast"))
        self.assertEqual(self.deliveries, [{"segment": complete.name, "in_progress": True},
                                           {"segment": complete.name, "in_progress": False}])

    def test_holds_a_request_until_the_encoder_opens_the_segment(self):
        complete = self.directory / "chunk-stream0-00003.m4s"
        self.encoder.steps = [lambda: complete.write_bytes(b"late")]
        response, body = self.get(f"/{complete.name}")
        self.assertEqual((response.status, body), (200, b"late"))

    def test_refuses_a_segment_that_never_appears(self):
        response, _ = self.get("/chunk-stream0-00009.m4s")
        self.assertEqual(response.status, 404)
        self.assertEqual(self.deliveries, [])

    def test_serves_the_manifest_and_a_utc_time(self):
        (self.directory / "live.mpd").write_bytes(b"<MPD/>")
        response, body = self.get("/live.mpd")
        self.assertEqual((response.status, body), (200, b"<MPD/>"))
        response, body = self.get("/time")
        self.assertEqual(response.status, 200)
        text = body.decode()
        self.assertTrue(text.endswith("Z"), text)
        self.assertIsNotNone(datetime.datetime.fromisoformat(text).tzinfo)


class LowLatencyDashEvidenceTest(unittest.TestCase):
    def deliveries(self, prefix, count, in_progress=True):
        return [{"segment": f"{prefix}{number:05d}.m4s", "in_progress": in_progress}
                for number in range(count)]

    def test_asks_ffmpeg_for_chunked_low_latency_segments(self):
        output = ll_dash_output(pathlib.Path("live.mpd"), "http://127.0.0.1:1/time")
        for option, value in (("-ldash", "1"), ("-streaming", "1"), ("-frag_duration", "0.2"),
                              ("-utc_timing_url", "http://127.0.0.1:1/time")):
            self.assertEqual(output[output.index(option) + 1], value)
        self.assertEqual(output[-1], "live.mpd")

    def test_accepts_video_fetched_while_it_was_being_written(self):
        check_chunked_delivery(self.deliveries("chunk-stream0-", 5))

    def test_rejects_finished_or_audio_only_partial_segments(self):
        deliveries = (self.deliveries("chunk-stream0-", 4)
                      + self.deliveries("chunk-stream0-", 9, in_progress=False)
                      + self.deliveries("chunk-stream1-", 9))
        with self.assertRaisesRegex(CheckFailed, "only 4 video segments"):
            check_chunked_delivery(deliveries)


class RtmpOriginTest(unittest.TestCase):
    def test_waits_for_a_published_frame_and_discards_stale_progress(self):
        with tempfile.TemporaryDirectory() as temporary:
            directory = pathlib.Path(temporary)
            progress = directory / "encoder-progress.txt"
            progress.write_text("frame=300\n", encoding="utf-8")
            encoder = Mock()
            encoder.poll.return_value = None
            stop = Mock()

            @contextlib.contextmanager
            def encoder_with_progress(actual_directory, output):
                self.assertEqual(actual_directory, directory)
                self.assertEqual(output[-1], RTMP_LATENCY_URL)
                self.assertIn("flv", output)
                self.assertFalse(progress.exists())
                progress.write_text("frame=0\n", encoding="utf-8")

                def publish_frame(_interval):
                    progress.write_text("frame=  1\n", encoding="utf-8")

                stop.wait.side_effect = publish_frame
                yield encoder, stop

            with patch("live_frame_latency.live_encoder", encoder_with_progress), \
                    rtmp_origin(directory) as url:
                self.assertEqual(url, RTMP_LATENCY_URL)
                stop.wait.assert_called_once()

    def test_reports_encoder_failure_before_playback(self):
        encoder = Mock()
        encoder.poll.return_value = 1
        with tempfile.TemporaryDirectory() as temporary, \
                patch("live_frame_latency.live_encoder",
                      return_value=contextlib.nullcontext((encoder, Mock()))), \
                self.assertRaisesRegex(CheckFailed, "see encoder.log"), \
                rtmp_origin(pathlib.Path(temporary)):
            self.fail("playback started without a publisher")

    def test_bounds_the_wait_when_the_encoder_produces_no_frames(self):
        encoder = Mock()
        encoder.poll.return_value = None
        stop = Mock()
        with tempfile.TemporaryDirectory() as temporary, \
                patch("live_frame_latency.time.monotonic", side_effect=[0, 0, 11]), \
                patch("live_frame_latency.live_encoder",
                      return_value=contextlib.nullcontext((encoder, stop))), \
                self.assertRaisesRegex(CheckFailed, "did not start publishing"), \
                rtmp_origin(pathlib.Path(temporary)):
            self.fail("playback started without an encoded frame")
        stop.wait.assert_called_once()


class RtspStreamWaitTest(unittest.TestCase):
    def test_retries_until_the_media_server_describes_the_stream(self):
        replies = [b"RTSP/1.0 404 Not Found\r\n\r\n", b"RTSP/1.0 200 OK\r\n\r\n"]
        requests = []

        class DescribeHandler(socketserver.StreamRequestHandler):
            def handle(self):
                requests.append(self.rfile.readline())
                while self.rfile.readline() not in (b"\r\n", b""):
                    pass
                self.wfile.write(replies.pop(0))

        with socketserver.TCPServer(("127.0.0.1", 0), DescribeHandler) as server:
            thread = threading.Thread(target=server.serve_forever)
            thread.start()
            url = f"rtsp://127.0.0.1:{server.server_address[1]}/live/frame-latency"
            stop = Mock()
            try:
                wait_for_rtsp_stream(url, stop)
            finally:
                server.shutdown()
                thread.join()
        self.assertEqual(requests, [f"DESCRIBE {url} RTSP/1.0\r\n".encode()] * 2)
        stop.wait.assert_called_once()

    def test_bounds_the_wait_for_a_stream(self):
        stop = Mock()
        with patch("live_frame_latency.time.monotonic", side_effect=[0, 0, 11]), \
                patch("live_frame_latency.socket.create_connection", side_effect=OSError), \
                self.assertRaisesRegex(CheckFailed, "no stream at"):
            wait_for_rtsp_stream(RTSP_LATENCY_URL, stop)
        stop.wait.assert_called_once()


class DatagramOriginTest(unittest.TestCase):
    def test_publishes_to_the_port_that_the_player_listens_on(self):
        for origin, scheme, muxer, packet_bytes in ((udp_origin, "udp", "mpegts", 1316),
                                                    (rtp_origin, "rtp", "rtp_mpegts", 1328)):
            outputs = []

            @contextlib.contextmanager
            def encoder(_directory, output):
                outputs.append(output)
                yield Mock(), Mock()

            with self.subTest(scheme=scheme), \
                    patch("live_frame_latency.live_encoder", encoder), \
                    origin(pathlib.Path("unused")) as url:
                port = int(url.removeprefix(f"{scheme}://@127.0.0.1:"))
                self.assertEqual(outputs[0][:2], ["-f", muxer])
                self.assertEqual(outputs[0][-1],
                                 f"{scheme}://127.0.0.1:{port}?pkt_size={packet_bytes}")


class RepublishedOriginTest(unittest.TestCase):
    directory = pathlib.Path(__file__).parent

    def test_publishes_over_rtmp_and_plays_once_the_media_server_has_the_stream(self):
        for origin, expected in ((srt_origin, SRT_LATENCY_URL), (rtsp_origin, RTSP_LATENCY_URL)):
            published = []
            stop = Mock()

            @contextlib.contextmanager
            def publisher(_directory, url):
                published.append(url)
                yield stop

            with self.subTest(url=expected), \
                    patch("live_frame_latency.rtmp_publisher", publisher), \
                    patch("live_frame_latency.wait_for_rtsp_stream") as wait, \
                    origin(pathlib.Path("unused")) as url:
                self.assertEqual(url, expected)
                self.assertEqual(published, [RTMP_LATENCY_URL])
                wait.assert_called_once_with(RTSP_LATENCY_URL, stop)

    def test_the_media_server_serves_every_measured_url(self):
        configuration = (self.directory / "mediamtx.yml").read_text(encoding="utf-8")
        path = RTMP_LATENCY_URL.split("/", 3)[3]
        self.assertEqual(RTSP_LATENCY_URL.split("/", 3)[3], path)
        self.assertEqual(SRT_LATENCY_URL.partition("streamid=")[2], f"read:{path}")
        self.assertIn(f"\n  {path}:\n", configuration)
        for enabled, address, url in (("rtsp", "rtspAddress", RTSP_LATENCY_URL),
                                      ("srt", "srtAddress", SRT_LATENCY_URL)):
            listener = urllib.parse.urlsplit(url).netloc
            self.assertIn(f"\n{enabled}: true\n", configuration)
            self.assertIn(f"\n{address}: {listener}\n", configuration)

    def test_the_workflow_measures_every_protocol(self):
        workflow = (self.directory.parents[1] / ".github/workflows/live-acceptance.yml").read_text(
            encoding="utf-8")
        measured = [line.rpartition("--protocol ")[2].split()[0]
                    for line in workflow.splitlines() if "--protocol " in line]
        self.assertEqual(sorted([*measured, "hls"]), sorted(PROTOCOLS))

