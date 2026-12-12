import fractions
import json
import pathlib
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

import av_sync
import generate_clip
import verify_clip


ROOT = pathlib.Path(__file__).resolve().parents[2]
TOOL = pathlib.Path(__file__).with_name("av_sync.py")


def capture(offset_ms, drift_ppm=0.0, count=120):
    events = []
    for index in range(count):
        media_time = index * 1000.0
        audio_time = media_time
        video_time = audio_time + offset_ms + media_time * drift_ppm / 1_000_000.0
        events.append({
            "media_time_ms": media_time,
            "video_present_ms": video_time,
            "audio_audible_ms": audio_time,
            "phase": "steady_state",
        })
    return {
        "schema": 1,
        "metadata": {"route": "synthetic", "display": "synthetic"},
        "calibration": {"offset_ms": 0, "uncertainty_ms": 0.1},
        "events": events,
    }


class AvSyncTest(unittest.TestCase):
    def test_ts_clip_uses_zero_mux_delay(self):
        with mock.patch.object(generate_clip.subprocess, "run",
                               return_value=subprocess.CompletedProcess([], 0)) as run:
            result = generate_clip.main([
                "capture.ts", "--container", "ts", "--fps", "25", "--sample-rate", "48000",
            ])
            self.assertEqual(result, 0)
            invocation = run.call_args.args[0]
            self.assertEqual(invocation[invocation.index("-muxdelay") + 1], "0")
            self.assertEqual(invocation[invocation.index("-muxpreload") + 1], "0")

    def test_native_vorbis_encoder_is_opt_in(self):
        for encoder, expected_codec, expected_strict in (
                (None, "libvorbis", False), ("libvorbis", "libvorbis", False),
                ("vorbis", "vorbis", True)):
            with self.subTest(encoder=encoder), mock.patch.object(
                    generate_clip.subprocess, "run",
                    return_value=subprocess.CompletedProcess([], 0)) as run:
                arguments = [
                    "capture.webm", "--container", "webm", "--fps", "25",
                    "--sample-rate", "48000",
                ]
                if encoder is not None:
                    arguments.extend(["--vorbis-encoder", encoder])
                result = generate_clip.main(arguments)
                self.assertEqual(result, 0)
                invocation = run.call_args.args[0]
                self.assertEqual(invocation[invocation.index("-c:a") + 1],
                                 expected_codec)
                self.assertEqual("-strict" in invocation, expected_strict)
                if expected_strict:
                    self.assertEqual(invocation[invocation.index("-strict") + 1],
                                     "experimental")

    def test_beep_length_defaults_to_ten_milliseconds(self):
        for extra, expected in (([], "0.01"), (["--beep-ms", "100"], "0.1")):
            with self.subTest(extra=extra), mock.patch.object(
                    generate_clip.subprocess, "run",
                    return_value=subprocess.CompletedProcess([], 0)) as run:
                result = generate_clip.main([
                    "capture.mp4", "--container", "mp4", "--fps", "25",
                    "--sample-rate", "48000", *extra,
                ])
                self.assertEqual(result, 0)
                invocation = run.call_args.args[0]
                audio = invocation[invocation.index("-i", invocation.index("-i") + 1) + 1]
                self.assertIn(f"\\,{expected})", audio)

    def test_beep_length_out_of_range_is_rejected(self):
        for value in ("0", "501"):
            with self.subTest(value=value), mock.patch("sys.stderr"), \
                    self.assertRaises(SystemExit) as error:
                generate_clip.main([
                    "capture.mp4", "--container", "mp4", "--fps", "25",
                    "--sample-rate", "48000", "--beep-ms", value,
                ])
            self.assertEqual(error.exception.code, 2)

    def test_vorbis_encoder_rejects_non_webm_container(self):
        with mock.patch("sys.stderr"), self.assertRaises(SystemExit) as error:
            generate_clip.main([
                "capture.mp4", "--container", "mp4", "--fps", "25",
                "--sample-rate", "48000", "--vorbis-encoder", "vorbis",
            ])
        self.assertEqual(error.exception.code, 2)

    def test_clip_probe_validates_container_codecs_rates(self):
        for container, format_name, video_codec, audio_codec in (
            ("mp4", "mov,mp4", "h264", "aac"),
            ("ts", "mpegts", "h264", "aac"),
            ("webm", "matroska,webm", "vp9", "vorbis"),
        ):
            with self.subTest(container=container):
                verify_clip.verify({
                    "format": {"format_name": format_name},
                    "streams": [
                        {"codec_type": "video", "codec_name": video_codec,
                         "r_frame_rate": "25/1", "avg_frame_rate": "25/1"},
                        {"codec_type": "audio", "codec_name": audio_codec,
                         "sample_rate": "48000"},
                    ],
                }, container, "25", 48000)

    def test_fractional_frame_rate_tolerance(self):
        info = {
            "format": {"format_name": "matroska,webm"},
            "streams": [
                {"codec_type": "video", "codec_name": "vp9",
                 "r_frame_rate": "19001/317", "avg_frame_rate": "19001/317"},
                {"codec_type": "audio", "codec_name": "vorbis",
                 "sample_rate": "48000"},
            ],
        }
        verify_clip.verify(info, "webm", "59.94", 48000)
        video = info["streams"][0]
        video["r_frame_rate"] = "5994/100"
        video["avg_frame_rate"] = "0/0"
        verify_clip.verify(info, "webm", "59.94", 48000)
        boundary_rate = fractions.Fraction("60000/1001") * fractions.Fraction(
            "1000001/1000000")
        video["r_frame_rate"] = (
            f"{boundary_rate.numerator}/{boundary_rate.denominator}")
        verify_clip.verify(info, "webm", "59.94", 48000)
        for rate in ("60/1", "599399/10000", "0/0"):
            with self.subTest(rate=rate):
                video["r_frame_rate"] = rate
                video["avg_frame_rate"] = rate
                with self.assertRaises(verify_clip.ClipError):
                    verify_clip.verify(info, "webm", "59.94", 48000)

    def test_positive_offset_is_measured_within_quarter_of_target(self):
        document = capture(40)
        _, events, uncertainty = self.read(document)
        report = av_sync.summarise(events, uncertainty, 50)
        self.assertLess(abs(report["mean_offset_ms"] - 40), 5)
        self.assertAlmostEqual(report["mean_offset_ms"], 40)

    def test_negative_offset_is_measured_within_quarter_of_target(self):
        document = capture(-40)
        _, events, uncertainty = self.read(document)
        report = av_sync.summarise(events, uncertainty, 50)
        self.assertLess(abs(report["mean_offset_ms"] + 40), 5)
        self.assertAlmostEqual(report["mean_offset_ms"], -40)

    def test_d02_target_and_hard_failure_bounds_are_distinct(self):
        for offset, hard_failure in ((20, False), (40, False), (41, True),
                                     (-20, False), (-60, False), (-61, True)):
            with self.subTest(offset=offset):
                document = capture(offset, count=2)
                _, events, uncertainty = self.read(document)
                report = av_sync.summarise(events, uncertainty, 50)
                self.assertEqual(report["hard_failure"], hard_failure)
                self.assertEqual(report["target_exceeded"], abs(offset) > 20)

    def test_skewed_audio_rate_is_reported_as_drifting(self):
        document = capture(0, drift_ppm=1000)
        _, events, uncertainty = self.read(document)
        report = av_sync.summarise(events, uncertainty, 50)
        steady = report["phases"]["steady_state"]
        self.assertTrue(steady["drifting"])
        self.assertGreater(steady["drift_slope_ppm"], 999)
        self.assertTrue(report["drifting"])
        self.assertGreater(report["drift_slope_ppm"], 999)

    def test_transient_settle_time_is_measured_against_twenty_ms_target(self):
        document = capture(30, count=6)
        document["events"] = document["events"][:3]
        for event in document["events"]:
            event["phase"] = "startup"
        document["events"][2]["video_present_ms"] -= 15
        _, events, uncertainty = self.read(document)
        report = av_sync.summarise(events, uncertainty, 50)
        startup = report["phases"]["startup"]
        self.assertTrue(startup["settled_within_20ms"])
        self.assertAlmostEqual(startup["settle_time_ms"], 1992.5)

    def test_capture_calibration_is_subtracted(self):
        document = capture(12)
        document["calibration"]["offset_ms"] = 9
        _, events, uncertainty = self.read(document)
        report = av_sync.summarise(events, uncertainty, 50)
        self.assertAlmostEqual(report["mean_offset_ms"], 3)

    def test_cli_writes_json_and_svg_report(self):
        with tempfile.TemporaryDirectory() as directory:
            root = pathlib.Path(directory)
            source = root / "capture.json"
            output = root / "report.json"
            plot = root / "report.svg"
            source.write_text(json.dumps(capture(3)), encoding="utf-8")
            result = subprocess.run([
                sys.executable, str(TOOL), "analyse", str(source),
                "--json", str(output), "--plot", str(plot), "--enforce",
            ], capture_output=True, text=True, check=False, cwd=ROOT)
            self.assertEqual(result.returncode, 0, result.stderr)
            report = json.loads(output.read_text(encoding="utf-8"))
            self.assertAlmostEqual(report["mean_offset_ms"], 3)
            self.assertIn("<svg", plot.read_text(encoding="utf-8"))

    def test_bluetooth_route_is_reported_without_failing_enforcement(self):
        document = capture(100)
        document["metadata"]["route"] = "Bluetooth headphones"
        with tempfile.TemporaryDirectory() as directory:
            root = pathlib.Path(directory)
            source = root / "capture.json"
            output = root / "report.json"
            source.write_text(json.dumps(document), encoding="utf-8")
            result = subprocess.run([
                sys.executable, str(TOOL), "analyse", str(source),
                "--json", str(output), "--enforce",
            ], capture_output=True, text=True, check=False, cwd=ROOT)
            self.assertEqual(result.returncode, 0, result.stderr)
            report = json.loads(output.read_text(encoding="utf-8"))
            self.assertTrue(report["gating_exempt"])
            self.assertTrue(report["target_exceeded"])

    def test_missing_steady_state_is_reported_and_strictly_enforced(self):
        for route in ("wired output", "Bluetooth headphones"):
            with self.subTest(route=route), tempfile.TemporaryDirectory() as directory:
                root = pathlib.Path(directory)
                source = root / "capture.json"
                output = root / "report.json"
                document = capture(0, count=2)
                document["metadata"]["route"] = route
                for event in document["events"]:
                    event["phase"] = "startup"
                source.write_text(json.dumps(document), encoding="utf-8")
                command = [
                    sys.executable, str(TOOL), "analyse", str(source),
                    "--json", str(output),
                ]
                for flags, expected in (([], 0), (["--enforce"], 0),
                                        (["--require-steady-state"], 1),
                                        (["--enforce", "--require-steady-state"], 1)):
                    with self.subTest(flags=flags):
                        result = subprocess.run(command + flags, capture_output=True,
                                                text=True, check=False, cwd=ROOT)
                        self.assertEqual(result.returncode, expected, result.stderr)
                        report = json.loads(output.read_text(encoding="utf-8"))
                        self.assertTrue(report["steady_state_missing"])
                        self.assertEqual(report["gating_failure"], expected == 1)

    def test_strict_enforcement_accepts_steady_state_within_tolerance(self):
        with tempfile.TemporaryDirectory() as directory:
            root = pathlib.Path(directory)
            source = root / "capture.json"
            output = root / "report.json"
            source.write_text(json.dumps(capture(0, count=2)), encoding="utf-8")
            result = subprocess.run([
                sys.executable, str(TOOL), "analyse", str(source),
                "--json", str(output), "--enforce", "--require-steady-state",
            ], capture_output=True, text=True, check=False, cwd=ROOT)
            self.assertEqual(result.returncode, 0, result.stderr)
            report = json.loads(output.read_text(encoding="utf-8"))
            self.assertFalse(report["steady_state_missing"])
            self.assertFalse(report["gating_failure"])
            source.write_text(json.dumps(capture(41, count=2)), encoding="utf-8")
            result = subprocess.run([
                sys.executable, str(TOOL), "analyse", str(source),
                "--json", str(output), "--enforce", "--require-steady-state",
            ], capture_output=True, text=True, check=False, cwd=ROOT)
            self.assertEqual(result.returncode, 1, result.stderr)
            report = json.loads(output.read_text(encoding="utf-8"))
            self.assertFalse(report["steady_state_missing"])
            self.assertTrue(report["hard_failure"])

    def test_expected_markers_reject_a_truncated_capture(self):
        with tempfile.TemporaryDirectory() as directory:
            root = pathlib.Path(directory)
            source = root / "capture.json"
            output = root / "report.json"
            command = [
                sys.executable, str(TOOL), "analyse", str(source),
                "--json", str(output), "--expected-markers", "600",
            ]
            for count, expected_status in ((600, 0), (599, 1), (601, 1)):
                with self.subTest(count=count):
                    source.write_text(json.dumps(capture(0, count=count)), encoding="utf-8")
                    result = subprocess.run(command, capture_output=True, text=True, check=False)
                    self.assertEqual(result.returncode, expected_status, result.stderr)
                    report = json.loads(output.read_text(encoding="utf-8"))
                    self.assertEqual(report["expected_markers"], 600)
                    self.assertEqual(report["marker_count_mismatch"], count != 600)

    def test_media_time_can_reset_after_a_seek(self):
        document = capture(0, count=2)
        document["events"][1]["media_time_ms"] = 0
        _, events, uncertainty = self.read(document)
        report = av_sync.summarise(events, uncertainty, 50)
        self.assertAlmostEqual(report["mean_offset_ms"], 0)

    def test_non_monotonic_capture_times_are_rejected(self):
        document = capture(0, count=2)
        document["events"][1]["video_present_ms"] = 0
        document["events"][1]["audio_audible_ms"] = 0
        with self.assertRaises(av_sync.CaptureError):
            self.read(document)

    def test_invalid_phase_type_is_rejected(self):
        document = capture(0, count=1)
        document["events"][0]["phase"] = []
        with self.assertRaises(av_sync.CaptureError):
            self.read(document)

    def test_flash_and_beep_onsets_are_detected_from_signal_levels(self):
        document = {
            "schema": 1,
            "calibration": {"offset_ms": 0, "uncertainty_ms": 0.1},
            "frames": [
                {"media_time_ms": 0, "present_ms": 0, "luma": 0.1},
                {"media_time_ms": 50, "present_ms": 50, "luma": 0.1},
                {"media_time_ms": 100, "present_ms": 100, "luma": 0.95},
                {"media_time_ms": 150, "present_ms": 150, "luma": 0.1},
                {"media_time_ms": 200, "present_ms": 200, "luma": 0.95},
                {"media_time_ms": 250, "present_ms": 250, "luma": 0.1},
            ],
            "audio": {
                "sample_rate_hz": 48000,
                "first_sample_position": 0,
                "first_sample_capture_ms": 0,
                "windows": [
                    {"sample_position": 0, "level": 0.01},
                    {"sample_position": 2400, "level": 0.01},
                    {"sample_position": 4800, "level": 0.5},
                    {"sample_position": 7200, "level": 0.01},
                    {"sample_position": 9600, "level": 0.5},
                    {"sample_position": 12000, "level": 0.01},
                ],
            },
        }
        _, events, _ = self.read(document)
        self.assertEqual(len(events), 2)
        self.assertEqual([event["video_present_ms"] for event in events], [100, 200])
        self.assertEqual([event["audio_audible_ms"] for event in events], [100, 200])
        windows = document["audio"]["windows"]
        for window in windows:
            window["capture_ms"] = window["sample_position"] / 48
        windows[4]["capture_ms"] = 237
        _, events, _ = self.read(document)
        self.assertEqual([event["audio_audible_ms"] for event in events], [100, 237])
        windows[4]["capture_ms"] = 149
        with self.assertRaisesRegex(av_sync.CaptureError, "increasing capture times"):
            self.read(document)

    def test_startup_phase_uses_elapsed_wall_time_at_each_rate(self):
        for rate in (0.5, 2.0):
            with self.subTest(rate=rate):
                document = {
                    "metadata": {"playback_rate": rate, "startup_capture_ms": 1000},
                    "frames": [
                        {"media_time_ms": 0, "present_ms": 1000, "luma": 0},
                        {"media_time_ms": 4999 * rate, "present_ms": 5999, "luma": 1},
                        {"media_time_ms": 4999.5 * rate, "present_ms": 5999.5, "luma": 0},
                        {"media_time_ms": 5000 * rate, "present_ms": 6000, "luma": 1},
                    ],
                    "audio": {
                        "sample_rate_hz": 1000,
                        "first_sample_position": 0,
                        "first_sample_capture_ms": 0,
                        "windows": [
                            {"sample_position": 5999, "level": 1},
                            {"sample_position": 6000, "level": 0},
                            {"sample_position": 6001, "level": 1},
                        ],
                    },
                }
                events = av_sync.signal_events(document, 0.8, 0.1)
                self.assertEqual([event["phase"] for event in events],
                                 ["startup", "steady_state"])
                document["frames"][1]["phase"] = "after_seek"
                events = av_sync.signal_events(document, 0.8, 0.1)
                self.assertEqual(events[0]["phase"], "after_seek")

    def read(self, document):
        with tempfile.TemporaryDirectory() as directory:
            source = pathlib.Path(directory) / "capture.json"
            source.write_text(json.dumps(document), encoding="utf-8")
            return av_sync.read_capture(source)


if __name__ == "__main__":
    unittest.main()
