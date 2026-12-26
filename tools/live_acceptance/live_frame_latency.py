import argparse
import contextlib
import datetime
import functools
import http.server
import json
import pathlib
import socket
import ssl
import statistics
import subprocess
import sys
import tempfile
import threading
import time
import urllib.parse
import urllib.request

from live_acceptance import (Case, CheckFailed, check_rtmp_play, expect_exit, media_events,
                             read_evidence, require, run_case)

WIDTH = 320
HEIGHT = 192
FPS = 30
STREAM = 42
SEGMENT_SECONDS = 2
PLAY_SECONDS = 12
UDP_PLAY_SECONDS = 24
MEDIAMTX_PLAY_SECONDS = 20
TS_DATAGRAM_BYTES = 7 * 188
RTP_HEADER_BYTES = 12
RTMP_LATENCY_URL = "rtmp://127.0.0.1:1935/live/frame-latency"
SRT_LATENCY_URL = "srt://127.0.0.1:8891?streamid=read:live/frame-latency"
RTSP_LATENCY_URL = "rtsp://127.0.0.1:8554/live/frame-latency"
LL_HLS_PUBLISH_URL = "rtmp://127.0.0.1:1937/live/frame-latency"
LL_HLS_LATENCY_URL = "https://127.0.0.1:8890/live/frame-latency/index.m3u8"
LL_HLS_PLAY_SECONDS = 20
LL_MAX_TARGET_US = 2 * SEGMENT_SECONDS * 1_000_000
LL_DASH_PLAY_SECONDS = 20
LL_DASH_CHUNK_SECONDS = 0.2
LL_DASH_TARGET_SECONDS = 3
LL_DASH_TIME_NAME = "time"
LL_DASH_VIDEO_PREFIX = "chunk-stream0-"
LL_DASH_READY_SEGMENTS = 3
LL_DASH_HOLD_SECONDS = 1
LL_DASH_POLL_SECONDS = 0.01
MIN_IN_PROGRESS_SEGMENTS = 5
MIN_PRESENTED_FRAMES = FPS * (PLAY_SECONDS - 4)
MAX_LATENCY_NS = 20_000_000_000


def clock_ns():
    if sys.platform == "darwin":
        return time.clock_gettime_ns(time.CLOCK_MONOTONIC_RAW)
    return time.monotonic_ns()


def stamped_frame(number):
    word = 0x80000000 | (STREAM << 24) | number
    cell_width, cell_height = WIDTH // 16, HEIGHT // 16
    background = bytes([96]) * (WIDTH // 2)
    luma = bytearray()
    for row in range(8):
        levels = []
        for column in range(8):
            index = row * 8 + column
            bit = (word >> (31 - index % 32)) & 1
            light = bit ^ (index >= 32)
            levels.append(bytes([235 if light else 16]) * cell_width)
        luma.extend((b"".join(levels) + background) * cell_height)
    luma.extend(background * HEIGHT)
    return luma + bytes([128]) * (WIDTH * HEIGHT // 2)


def frame_latencies(records, source_times):
    result = []
    previous_frame = -1
    previous_time = -1
    for record in records:
        kind = record.get("kind")
        require(kind != "lost", "playback evidence lost records")
        if kind != "video_presented":
            continue
        frame = record.get("frame")
        presented = record.get("t")
        require(record.get("stream") == STREAM and type(frame) is int
                and frame in source_times, f"presented frame has no source stamp: {record}")
        require(frame > previous_frame and type(presented) is int and presented > previous_time,
                f"presented frame {frame} or its timestamp is out of order")
        injected = source_times[frame]
        latency = presented - injected
        require(0 <= latency <= MAX_LATENCY_NS,
                f"frame {frame} has an implausible age of {latency / 1e9:.3f} s")
        result.append({"frame": frame, "source_ns": injected, "presentation_ns": presented,
                       "latency_ns": latency})
        previous_frame, previous_time = frame, presented
    require(len(result) >= MIN_PRESENTED_FRAMES,
            f"expected at least {MIN_PRESENTED_FRAMES} measured frames, found {len(result)}")
    return result


def encoder_command(output):
    return [
        "ffmpeg", "-nostdin", "-hide_banner", "-loglevel", "error",
        "-f", "rawvideo", "-pixel_format", "yuv420p", "-video_size", f"{WIDTH}x{HEIGHT}",
        "-framerate", str(FPS), "-i", "pipe:0",
        "-f", "lavfi", "-i", "sine=frequency=1000:sample_rate=48000",
        "-map", "0:v", "-map", "1:a", "-c:v", "libx264", "-threads:v", "1",
        "-preset", "ultrafast", "-tune", "zerolatency", "-g", str(FPS * SEGMENT_SECONDS),
        "-sc_threshold", "0", "-c:a", "aac", "-shortest", *output,
    ]


def publish_frames(pipe, source_log, stop):
    start = time.monotonic_ns()
    try:
        for number in range(1 << 24):
            frame = stamped_frame(number)
            due = start + number * 1_000_000_000 // FPS
            if stop.wait(max(0, due - time.monotonic_ns()) / 1e9):
                break
            injected = clock_ns()
            pending = memoryview(frame)
            while pending:
                pending = pending[pipe.write(pending):]
            source_log.write(json.dumps({"frame": number, "source_ns": injected}) + "\n")
    except BrokenPipeError:
        return


class MediaHandler(http.server.SimpleHTTPRequestHandler):
    def log_message(self, *_):
        pass


@contextlib.contextmanager
def live_encoder(directory, output):
    stop = threading.Event()
    with (directory / "encoder.log").open("wb") as stderr, \
            (directory / "source.jsonl").open("w", encoding="utf-8") as source_log, \
            subprocess.Popen(encoder_command(output), stdin=subprocess.PIPE,
                             stderr=stderr, bufsize=0) as encoder:
        publisher = threading.Thread(target=publish_frames,
                                     args=(encoder.stdin, source_log, stop))
        publisher.start()
        try:
            yield encoder, stop
            require(encoder.poll() is None and publisher.is_alive(),
                    "FFmpeg stopped publishing during playback")
        finally:
            stop.set()
            if encoder.poll() is None:
                encoder.kill()
            publisher.join()


@contextlib.contextmanager
def serve_hls(directory, media_directory):
    playlist = media_directory / "live.m3u8"
    output = ["-f", "hls", "-hls_time", str(SEGMENT_SECONDS), "-hls_list_size", "7",
              "-hls_flags", "temp_file+delete_segments+omit_endlist", str(playlist)]
    handler = functools.partial(MediaHandler, directory=media_directory)
    with http.server.ThreadingHTTPServer(("127.0.0.1", 0), handler) as server, \
            live_encoder(directory, output) as (encoder, stop):
        server_thread = threading.Thread(target=server.serve_forever)
        server_thread.start()
        try:
            deadline = time.monotonic() + 20
            while encoder.poll() is None and time.monotonic() < deadline:
                if playlist.exists() and playlist.read_text(encoding="utf-8").count("#EXTINF:") >= 4:
                    yield f"http://127.0.0.1:{server.server_port}/{playlist.name}"
                    return
                stop.wait(0.05)
            raise CheckFailed("FFmpeg did not publish four live segments within 20 s")
        finally:
            server.shutdown()
            server_thread.join()


@contextlib.contextmanager
def hls_origin(directory, _ca_bundle=None):
    with tempfile.TemporaryDirectory(prefix="lux-live-") as media_directory, \
            serve_hls(directory, pathlib.Path(media_directory)) as url:
        yield url


def find_segment(media_directory, name):
    entries = {entry.name: entry for entry in pathlib.Path(media_directory).iterdir()}
    return entries.get(name) or entries.get(f"{name}.tmp")


def growing_file(source, path, stop):
    deadline = time.monotonic() + 2 * SEGMENT_SECONDS
    while True:
        complete = not path.exists()
        data = source.read()
        if data:
            yield data
        elif complete:
            return
        elif stop.wait(LL_DASH_POLL_SECONDS) or time.monotonic() >= deadline:
            raise TimeoutError(f"{path.name} was not completed")


class LowLatencyDashHandler(MediaHandler):
    protocol_version = "HTTP/1.1"

    def __init__(self, *args, deliveries, stop, **kwargs):
        self.deliveries = deliveries
        self.stop = stop
        super().__init__(*args, **kwargs)

    def do_GET(self):
        name = urllib.parse.urlsplit(self.path).path.removeprefix("/")
        try:
            if name == LL_DASH_TIME_NAME:
                self.send_time()
            elif name.startswith("chunk-"):
                self.send_segment(name)
            else:
                super().do_GET()
        except (BrokenPipeError, ConnectionResetError, TimeoutError):
            self.close_connection = True

    def send_time(self):
        now = datetime.datetime.now(datetime.timezone.utc)
        body = now.isoformat(timespec="milliseconds").replace("+00:00", "Z").encode()
        self.send_response(200)
        self.send_header("Content-Type", "text/plain")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def send_segment(self, name):
        deadline = time.monotonic() + LL_DASH_HOLD_SECONDS
        while True:
            path = find_segment(self.directory, name)
            if path is not None:
                try:
                    source = path.open("rb")
                    break
                except FileNotFoundError:
                    continue
            if self.stop.wait(LL_DASH_POLL_SECONDS) or time.monotonic() >= deadline:
                self.send_error(404)
                return
        with source:
            in_progress = path.name != name
            self.deliveries.append({"segment": name, "in_progress": in_progress})
            self.send_response(200)
            self.send_header("Content-Type", "video/iso.segment")
            self.send_header("Transfer-Encoding", "chunked")
            self.end_headers()
            pieces = growing_file(source, path, self.stop) if in_progress else [source.read()]
            for piece in pieces:
                self.wfile.write(f"{len(piece):x}\r\n".encode() + piece + b"\r\n")
            self.wfile.write(b"0\r\n\r\n")


def ll_dash_output(manifest, time_url):
    return ["-f", "dash", "-ldash", "1", "-streaming", "1",
            "-use_template", "1", "-use_timeline", "0",
            "-seg_duration", str(SEGMENT_SECONDS), "-frag_type", "duration",
            "-frag_duration", str(LL_DASH_CHUNK_SECONDS), "-window_size", "7",
            "-write_prft", "1", "-target_latency", str(LL_DASH_TARGET_SECONDS),
            "-utc_timing_url", time_url, str(manifest)]


@contextlib.contextmanager
def ll_dash_origin(directory, _ca_bundle=None):
    deliveries = []
    stop = threading.Event()
    with tempfile.TemporaryDirectory(prefix="lux-live-") as media:
        media_directory = pathlib.Path(media)
        manifest = media_directory / "live.mpd"
        handler = functools.partial(LowLatencyDashHandler, directory=media_directory,
                                    deliveries=deliveries, stop=stop)
        with http.server.ThreadingHTTPServer(("127.0.0.1", 0), handler) as server:
            base = f"http://127.0.0.1:{server.server_port}"
            server_thread = threading.Thread(target=server.serve_forever)
            server_thread.start()
            try:
                output = ll_dash_output(manifest, f"{base}/{LL_DASH_TIME_NAME}")
                with live_encoder(directory, output) as (encoder, encoder_stop):
                    ready = media_directory / (
                        f"{LL_DASH_VIDEO_PREFIX}{LL_DASH_READY_SEGMENTS:05d}.m4s")
                    deadline = time.monotonic() + 20
                    while not (ready.exists() and manifest.exists()):
                        require(encoder.poll() is None and time.monotonic() < deadline,
                                "FFmpeg did not publish the low-latency DASH stream within 20 s")
                        encoder_stop.wait(0.05)
                    yield f"{base}/{manifest.name}"
            finally:
                stop.set()
                server.shutdown()
                server_thread.join()
                (directory / "origin.jsonl").write_text(
                    "".join(json.dumps(delivery) + "\n" for delivery in deliveries),
                    encoding="utf-8")


def check_chunked_delivery(deliveries):
    partial = sum(1 for delivery in deliveries
                  if delivery["in_progress"]
                  and delivery["segment"].startswith(LL_DASH_VIDEO_PREFIX))
    require(partial >= MIN_IN_PROGRESS_SEGMENTS,
            f"only {partial} video segments were requested while FFmpeg was still writing them")


@contextlib.contextmanager
def datagram_origin(directory, scheme, muxer, packet_bytes):
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as probe:
        probe.bind(("127.0.0.1", 0))
        port = probe.getsockname()[1]
    output = ["-f", muxer, "-flush_packets", "1",
              f"{scheme}://127.0.0.1:{port}?pkt_size={packet_bytes}"]
    with live_encoder(directory, output):
        yield f"{scheme}://@127.0.0.1:{port}"


def udp_origin(directory, _ca_bundle=None):
    return datagram_origin(directory, "udp", "mpegts", TS_DATAGRAM_BYTES)


def rtp_origin(directory, _ca_bundle=None):
    return datagram_origin(directory, "rtp", "rtp_mpegts", TS_DATAGRAM_BYTES + RTP_HEADER_BYTES)


def rtmp_has_output(progress):
    try:
        lines = progress.read_text(encoding="utf-8").splitlines()
    except FileNotFoundError:
        return False
    for line in lines:
        key, _, value = line.partition("=")
        value = value.strip()
        if key == "frame" and value.isdecimal() and int(value) > 0:
            return True
    return False


@contextlib.contextmanager
def rtmp_publisher(directory, url):
    progress = directory / "encoder-progress.txt"
    progress.unlink(missing_ok=True)
    output = ["-progress", str(progress), "-f", "flv", "-flvflags", "no_duration_filesize",
              "-flush_packets", "1", url]
    with live_encoder(directory, output) as (encoder, stop):
        deadline = time.monotonic() + 10
        while encoder.poll() is None and time.monotonic() < deadline:
            if rtmp_has_output(progress):
                yield stop
                return
            stop.wait(0.05)
        raise CheckFailed(f"FFmpeg did not start publishing to {url}; see encoder.log")


@contextlib.contextmanager
def rtmp_origin(directory, _ca_bundle=None):
    with rtmp_publisher(directory, RTMP_LATENCY_URL):
        yield RTMP_LATENCY_URL


def wait_for_rtsp_stream(url, stop):
    server = urllib.parse.urlsplit(url)
    request = f"DESCRIBE {url} RTSP/1.0\r\nCSeq: 1\r\nAccept: application/sdp\r\n\r\n".encode()
    deadline = time.monotonic() + 10
    while time.monotonic() < deadline:
        try:
            with socket.create_connection((server.hostname, server.port), timeout=2) as connection:
                connection.sendall(request)
                with connection.makefile("rb") as reply:
                    if reply.readline().startswith(b"RTSP/1.0 200 "):
                        return
        except OSError:
            pass
        stop.wait(0.1)
    raise CheckFailed(f"no stream at {url} within 10 s")


@contextlib.contextmanager
def republished_origin(directory, url):
    with rtmp_publisher(directory, RTMP_LATENCY_URL) as stop:
        wait_for_rtsp_stream(RTSP_LATENCY_URL, stop)
        yield url


def srt_origin(directory, _ca_bundle=None):
    return republished_origin(directory, SRT_LATENCY_URL)


def rtsp_origin(directory, _ca_bundle=None):
    return republished_origin(directory, RTSP_LATENCY_URL)


def wait_for_playlist(url, ca_bundle, stop):
    context = ssl.create_default_context(cafile=ca_bundle)
    deadline = time.monotonic() + 20
    while time.monotonic() < deadline:
        try:
            with urllib.request.urlopen(url, context=context, timeout=10) as response:
                if response.read().startswith(b"#EXTM3U"):
                    return
        except OSError:
            pass
        stop.wait(0.1)
    raise CheckFailed(f"no playlist at {url} within 20 s")


@contextlib.contextmanager
def ll_hls_origin(directory, ca_bundle=None):
    with rtmp_publisher(directory, LL_HLS_PUBLISH_URL) as stop:
        wait_for_playlist(LL_HLS_LATENCY_URL, ca_bundle, stop)
        yield LL_HLS_LATENCY_URL


def check_live_playback(result, records):
    expect_exit(result, 0)
    require(any(record.get("kind") == "live" and record.get("trigger") == "playing"
                for record in records), "playback did not start on a live presentation")


def check_low_latency_playback(result, records):
    check_live_playback(result, records)
    playing = media_events(records, "playing")
    require(playing, "low-latency playback did not reach playing")
    stalls = [index for index in media_events(records, "waiting") if index > playing[0]]
    require(not stalls, f"low-latency playback stalled {len(stalls)} times after it started")
    targets = [record["target_latency_us"] for record in records
               if record.get("kind") == "live" and record.get("target_latency_us") is not None]
    require(targets, "low-latency playback reported no target latency")
    require(max(targets) <= LL_MAX_TARGET_US,
            f"the target latency reached {max(targets) / 1e6:.3f} s, so playback was not low latency")


def check_udp_playback(result, records):
    expect_exit(result, 0)
    require(media_events(records, "playing"), "UDP playback did not reach playing")


def check_continuous_playback(result, records):
    expect_exit(result, 0)
    check_rtmp_play(records)


PROTOCOLS = {
    "hls": (hls_origin, PLAY_SECONDS + 1, check_live_playback),
    "udp": (udp_origin, UDP_PLAY_SECONDS, check_udp_playback),
    "rtp": (rtp_origin, UDP_PLAY_SECONDS, check_udp_playback),
    "rtmp": (rtmp_origin, MEDIAMTX_PLAY_SECONDS, check_continuous_playback),
    "srt": (srt_origin, MEDIAMTX_PLAY_SECONDS, check_continuous_playback),
    "rtsp": (rtsp_origin, MEDIAMTX_PLAY_SECONDS, check_continuous_playback),
    "ll-hls": (ll_hls_origin, LL_HLS_PLAY_SECONDS, check_low_latency_playback),
    "ll-dash": (ll_dash_origin, LL_DASH_PLAY_SECONDS, check_low_latency_playback),
}


def run(lux_cli, directory, protocol="hls", ca_bundle=None):
    directory.mkdir(parents=True, exist_ok=True)
    report = directory / "latency.json"
    report.unlink(missing_ok=True)
    origin, play_seconds, check_playback = PROTOCOLS[protocol]
    low_latency = "true" if protocol.startswith("ll-") else "false"
    with origin(directory, ca_bundle) as url:
        case = Case(
            name=f"{protocol}-frame-latency", url=url, timeout_s=30,
            steps=[{"do": "play"},
                   {"after": {"ms": play_seconds * 1000}, "do": "quit"}],
            settings={"decode.prefer_hardware": "never",
                      "live.low_latency.enabled": low_latency,
                      "live.catchup.min_rate_percent": "100",
                      "live.catchup.max_rate_percent": "100"},
            check=check_playback,
            arguments=["--ca-bundle", str(ca_bundle)] if ca_bundle else [],
        )
        outcome = run_case(lux_cli, case, directory)
        require(outcome["passed"], outcome.get("reason", "live playback failed"))
    if protocol == "ll-dash":
        check_chunked_delivery(read_evidence(
            (directory / "origin.jsonl").read_text(encoding="utf-8")))
    source = read_evidence((directory / "source.jsonl").read_text(encoding="utf-8"))
    source_times = {record["frame"]: record["source_ns"] for record in source}
    records = read_evidence((directory / "evidence.jsonl").read_text(encoding="utf-8"))
    samples = frame_latencies(records, source_times)
    ages = [sample["latency_ns"] for sample in samples]
    report.write_text(json.dumps({
        "protocol": protocol,
        "clock": "host monotonic",
        "endpoint": "headless video sink",
        "median_ns": statistics.median(ages),
        "max_ns": max(ages),
        "frames": samples,
    }, indent=2) + "\n", encoding="utf-8")
    return report


def main(argv=None):
    parser = argparse.ArgumentParser(description="Measure desktop live frame latency.")
    parser.add_argument("lux_cli")
    parser.add_argument("output", type=pathlib.Path)
    parser.add_argument("--protocol", choices=PROTOCOLS, default="hls")
    parser.add_argument("--ca-bundle", type=pathlib.Path,
                        help="certificate that signs the low-latency HLS origin")
    args = parser.parse_args(argv)
    try:
        print(run(args.lux_cli, args.output, args.protocol, args.ca_bundle))
    except (CheckFailed, OSError, ValueError) as error:
        print(f"Live {args.protocol.upper()} latency: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
