import contextlib
import io
import json
import pathlib
import tempfile
import unittest
from unittest import mock

import dash_periods

PERIOD_US = 2_000_000
FRAME_US = 100_000
AUDIO_US = 100_000
START_US = 1_000_000


def records(first_us=START_US, frames=60):
    lines = [
        {"t": 1, "kind": "port_attached", "ticket": 1, "port_api": 1},
        {"t": 2, "kind": "media_event", "event": "play", "current_time_us": 0},
        {"t": 3, "kind": "player_state", "ticket": 1, "state": "ready",
         "clock_us": first_us},
        {"t": 4, "kind": "player_state", "ticket": 1, "state": "presenting",
         "clock_us": first_us},
        {"t": 5, "kind": "media_event", "event": "playing",
         "current_time_us": first_us},
    ]
    for index in range(frames):
        pts = first_us + index * FRAME_US
        instant = 10 + index * FRAME_US * 1000
        lines.append({"t": instant, "kind": "video_presented", "ticket": 1,
                      "track": 1, "pts_us": pts, "duration_us": FRAME_US,
                      "clock_us": pts})
        lines.append({"t": instant, "kind": "audio_rendered", "ticket": 1,
                      "track": 2, "pts_us": pts, "duration_us": AUDIO_US,
                      "frames": 4800, "sample_rate": 48000})
    return lines


def text(lines):
    header = {"schema": 1, "kind": "header", "producer": "umbra"}
    return "".join(json.dumps(line) + "\n" for line in [header, *lines])


def judge(lines, boundaries=3):
    output = io.StringIO()
    passed = dash_periods.judge(text(lines), PERIOD_US, boundaries, output)
    return passed, output.getvalue()


def video_at(lines, pts):
    return next(line for line in lines
                if line["kind"] == "video_presented" and line["pts_us"] == pts)


class JudgeTest(unittest.TestCase):
    def test_continuous_playback_across_the_boundaries_passes(self):
        passed, report = judge(records())
        self.assertTrue(passed, report)
        self.assertIn("3 period boundaries crossed without a stall", report)

    def test_too_few_boundaries_fail(self):
        passed, report = judge(records(), boundaries=4)
        self.assertFalse(passed)
        self.assertIn("video crossed 3 period boundaries and 4 are needed", report)
        self.assertIn("audio crossed 3 period boundaries and 4 are needed", report)

    def test_a_waiting_event_after_playing_fails(self):
        lines = records()
        lines.append({"t": 9_000_000_000, "kind": "media_event",
                      "event": "waiting", "current_time_us": 7_000_000})
        passed, report = judge(lines)
        self.assertFalse(passed)
        self.assertIn("C11 failed", report)

    def test_a_starved_port_fails(self):
        lines = records()
        lines.append({"t": 9_000_000_000, "kind": "player_state", "ticket": 1,
                      "state": "starved", "clock_us": 6_900_000})
        passed, report = judge(lines)
        self.assertFalse(passed)
        self.assertIn("the port starved at 6900000 us", report)

    def test_an_element_error_fails(self):
        lines = records()
        lines.append({"t": 9_000_000_000, "kind": "media_event",
                      "event": "error", "current_time_us": 6_900_000})
        passed, report = judge(lines)
        self.assertFalse(passed)
        self.assertIn("the element dispatched error", report)

    def test_a_missing_frame_fails(self):
        lines = records()
        lines.remove(video_at(lines, 4_000_000))
        passed, report = judge(lines)
        self.assertFalse(passed)
        self.assertIn("video jumps by 100000 us after the frame at 3900000 us", report)

    def test_a_repeated_frame_fails(self):
        lines = records()
        lines.append(dict(video_at(lines, 4_500_000)))
        passed, report = judge(lines)
        self.assertFalse(passed)
        self.assertIn("video jumps by -100000 us", report)

    def test_a_drop_away_from_a_boundary_is_accounted_for(self):
        with mock.patch.object(dash_periods, "BOUNDARY_WINDOW_US", 200_000):
            lines = records()
            frame = video_at(lines, 4_900_000)
            frame.update(kind="video_dropped", reason="late")
            passed, report = judge(lines)
        self.assertTrue(passed, report)

    def test_a_drop_beside_a_boundary_fails(self):
        lines = records()
        frame = video_at(lines, 4_000_000)
        frame.update(kind="video_dropped", reason="late")
        passed, report = judge(lines)
        self.assertFalse(passed)
        self.assertIn("a frame at 4000000 us was dropped beside", report)

    def test_a_frozen_picture_fails_without_any_event(self):
        lines = records()
        for line in lines:
            if line["kind"] in ("video_presented", "audio_rendered"):
                if line["pts_us"] >= 4_000_000:
                    line["t"] += 900_000_000
        passed, report = judge(lines)
        self.assertFalse(passed)
        self.assertIn("no frame was presented for 1000 ms", report)

    def test_an_audio_jump_fails(self):
        lines = records()
        span = next(line for line in lines
                    if line["kind"] == "audio_rendered"
                    and line["pts_us"] == 4_000_000)
        lines.remove(span)
        passed, report = judge(lines)
        self.assertFalse(passed)
        self.assertIn("C7 failed", report)

    def test_a_log_that_cannot_be_read_fails(self):
        output = io.StringIO()
        self.assertFalse(dash_periods.judge("", PERIOD_US, 1, output))
        self.assertIn("C0 failed", output.getvalue())


class RunTest(unittest.TestCase):
    def test_the_run_lasts_long_enough_for_a_slow_audio_clock(self):
        milliseconds = dash_periods.play_milliseconds(5, 60)
        self.assertEqual(milliseconds, 360_000)
        steps = dash_periods.scenario(milliseconds)["steps"]
        self.assertEqual(steps[-1], {"after": {"ms": 360_000}, "do": "quit"})

    def test_the_manifest_names_the_stream(self):
        url = dash_periods.entry_url(dash_periods.ASSET_ID)
        self.assertIn("/periods_60/", url)
        self.assertEqual(dash_periods.PERIOD_SECONDS, 3600 // 60)

    def test_the_live_run_needs_to_be_asked_for(self):
        with contextlib.redirect_stdout(io.StringIO()):
            status = dash_periods.main(["lux-cli", "--output", "out"], environ={})
        self.assertEqual(status, dash_periods.SKIPPED)

    def run_main(self, directory, status, log):
        def play(executable, url, output, milliseconds):
            output.mkdir(parents=True, exist_ok=True)
            (output / "evidence.jsonl").write_text(log, encoding="utf-8")
            (output / "lux-cli.log").write_text("console\n", encoding="utf-8")
            return status, output / "evidence.jsonl", output / "lux-cli.log"

        printed = io.StringIO()
        with mock.patch.object(dash_periods.assets, "run", return_value=0), \
                mock.patch.object(dash_periods, "play", play), \
                contextlib.redirect_stdout(printed), \
                mock.patch.object(dash_periods, "judge", return_value=True):
            result = dash_periods.main(
                ["lux-cli", "--output", directory],
                environ={"LUX_RUN_LIVE_CONFORMANCE": "1"})
        return result, printed.getvalue()

    def test_a_failed_or_hung_player_fails_the_run(self):
        with tempfile.TemporaryDirectory() as directory:
            self.assertEqual(self.run_main(directory, 0, text(records()))[0], 0)
            result, printed = self.run_main(directory, 14, text(records()))
            self.assertEqual(result, 1)
            self.assertIn("exited with status 14", printed)
            result, printed = self.run_main(directory, None, "")
            self.assertEqual(result, 1)
            self.assertIn("did not finish in time", printed)

    def test_an_unreachable_server_skips_the_run(self):
        with mock.patch.object(dash_periods.assets, "run", return_value=77):
            status = dash_periods.main(
                ["lux-cli", "--output", "out"],
                environ={"LUX_RUN_LIVE_CONFORMANCE": "1"})
        self.assertEqual(status, 77)

    def test_a_previous_log_is_not_judged_again(self):
        with tempfile.TemporaryDirectory() as directory:
            output = pathlib.Path(directory)
            (output / "evidence.jsonl").write_text("stale", encoding="utf-8")
            with mock.patch.object(dash_periods.subprocess, "run") as run:
                run.return_value.returncode = 2
                status, log, _ = dash_periods.play("lux-cli", "url", output, 1000)
            self.assertEqual(status, 2)
            self.assertFalse(log.exists())


if __name__ == "__main__":
    unittest.main()
