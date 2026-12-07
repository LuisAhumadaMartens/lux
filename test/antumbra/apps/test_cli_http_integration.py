import contextlib
import io
import pathlib
import subprocess
import sys
import unittest
from types import SimpleNamespace
from unittest import mock

import cli_http_integration_test as cli


class MediaRequestTests(unittest.TestCase):
    def test_requires_each_fixture(self):
        server = SimpleNamespace(request_paths=["/a.ts"])
        errors = io.StringIO()
        with contextlib.redirect_stderr(errors):
            self.assertEqual(cli.check_media_requests(server, ("a.ts", "b.webm")), 1)
        self.assertIn("b.webm", errors.getvalue())
        self.assertNotIn("a.ts", errors.getvalue())
        server.request_paths.append("/b.webm")
        self.assertEqual(cli.check_media_requests(server, ("a.ts", "b.webm")), 0)

    def test_http_rejects_success_without_requests(self):
        with (
            mock.patch.object(sys, "argv", ["test", "player", "."]),
            mock.patch.object(cli, "play", return_value=0),
            contextlib.redirect_stderr(io.StringIO()),
        ):
            self.assertEqual(cli.main(), 1)

    def test_https_rejects_success_without_requests(self):
        context = mock.Mock()
        context.wrap_socket.side_effect = lambda sock, **kwargs: sock
        with (
            mock.patch.object(
                cli.subprocess, "run", return_value=subprocess.CompletedProcess([], 0)
            ),
            mock.patch.object(cli.ssl, "SSLContext", return_value=context),
            mock.patch.object(cli, "reject", return_value=True),
            mock.patch.object(cli, "play", return_value=0),
            contextlib.redirect_stderr(io.StringIO()),
        ):
            self.assertEqual(cli.https_test("player", pathlib.Path(".")), 1)


class PacedPlaybackTests(unittest.TestCase):
    def check(self, returncode=0, stdout=b"dropped_frames=0\n",
              stderr=b"I Audio output opened: driver dummy\n", elapsed=2.1):
        return cli.check_paced_playback(returncode, stdout, stderr, elapsed, 2.0)

    def test_accepts_paced_playback_with_audio(self):
        self.assertIsNone(self.check())

    def test_accepts_playback_within_the_tolerance(self):
        self.assertIsNone(self.check(elapsed=1.75))

    def test_rejects_drained_playback(self):
        self.assertIn("not paced", self.check(elapsed=0.8))

    def test_rejects_playback_without_an_audio_output(self):
        self.assertIn("audio output", self.check(stderr=b""))

    def test_rejects_dropped_frames(self):
        self.assertIn("dropped", self.check(stdout=b"dropped_frames=3\n"))

    def test_accepts_forced_drops_below_the_frame_count(self):
        self.assertIsNone(
            cli.check_paced_playback(
                0, b"dropped_frames=120\n", b"", 2.1, 2.0,
                expect_audio=False, forced_drop_frames=240,
            )
        )

    def test_rejects_forced_drops_that_never_happen(self):
        self.assertIn(
            "No frame was dropped",
            cli.check_paced_playback(
                0, b"dropped_frames=0\n", b"", 2.1, 2.0,
                expect_audio=False, forced_drop_frames=240,
            ),
        )

    def test_rejects_forced_drops_of_every_frame(self):
        self.assertIn(
            "Every frame",
            cli.check_paced_playback(
                0, b"dropped_frames=240\n", b"", 2.1, 2.0,
                expect_audio=False, forced_drop_frames=240,
            ),
        )

    def test_rejects_a_missing_drop_statistic_when_drops_are_forced(self):
        self.assertIn(
            "missing",
            cli.check_paced_playback(
                0, b"", b"", 2.1, 2.0,
                expect_audio=False, forced_drop_frames=240,
            ),
        )

    def test_rejects_a_failed_exit(self):
        self.assertIn("exited with 3", self.check(returncode=3))

    def test_accepts_a_video_only_clip_without_an_audio_output(self):
        self.assertIsNone(
            cli.check_paced_playback(
                0, b"dropped_frames=0\n", b"", 2.1, 2.0, expect_audio=False
            )
        )

    def test_splits_a_fragmented_file_at_its_first_moof(self):
        data = (
            (16).to_bytes(4, "big") + b"ftyp" + bytes(8)
            + (12).to_bytes(4, "big") + b"moof" + bytes(4)
        )
        init, media = cli.split_at_moof(data)
        self.assertEqual(init, data[:16])
        self.assertEqual(media, data[16:])
        with self.assertRaises(ValueError):
            cli.split_at_moof(init)


class ProgressTests(unittest.TestCase):
    STATS = (
        b"dropped_frames=0\ntimeupdate_events=9\ntimeupdate_monotonic=true\n"
        b"timeupdate_last_seconds=2.000\nduration_seconds=2.000\n"
    )

    def check(self, stats=STATS, duration=2.0):
        return cli.check_progress(cli.parse_stats(stats), duration)

    def test_parses_each_statistic_line(self):
        stats = cli.parse_stats(self.STATS)
        self.assertEqual(stats["timeupdate_events"], "9")
        self.assertEqual(stats["duration_seconds"], "2.000")

    def test_accepts_positions_that_reach_the_duration(self):
        self.assertIsNone(self.check())

    def test_rejects_positions_that_go_backwards(self):
        stats = self.STATS.replace(b"monotonic=true", b"monotonic=false")
        self.assertIn("backwards", self.check(stats))

    def test_rejects_missing_statistics(self):
        self.assertIn("missing", self.check(b"dropped_frames=0\n"))

    def test_rejects_too_few_events(self):
        stats = self.STATS.replace(b"events=9", b"events=1")
        self.assertIn("Only 1", self.check(stats))

    def test_rejects_positions_that_stop_short(self):
        stats = self.STATS.replace(b"last_seconds=2.000", b"last_seconds=1.200")
        self.assertIn("last timeupdate", self.check(stats))

    def test_paced_playback_checks_the_progress_when_asked(self):
        stats = self.STATS.replace(b"monotonic=true", b"monotonic=false")
        problem = cli.check_paced_playback(
            0, stats, b"Audio output opened", 2.1, 2.0, expect_progress=True
        )
        self.assertIn("backwards", problem)


if __name__ == "__main__":
    unittest.main()
