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


if __name__ == "__main__":
    unittest.main()
