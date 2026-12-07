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

    def test_rejects_a_failed_exit(self):
        self.assertIn("exited with 3", self.check(returncode=3))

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


if __name__ == "__main__":
    unittest.main()
