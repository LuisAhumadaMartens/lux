import contextlib
import importlib.util
import io
import json
import pathlib
import sys
import unittest
from unittest import mock


ROOT = pathlib.Path(__file__).resolve().parents[2]
SPEC = importlib.util.spec_from_file_location(
    "capture_integration", ROOT / "test/av_sync/capture_integration.py"
)
integration = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(integration)


class CaptureIntegrationTest(unittest.TestCase):
    def invoke(self, rate=None, analyser_result=0, phases=None, pair_count=None):
        commands = []

        def run(command, cwd=integration.ROOT):
            commands.append(command)
            if len(commands) == 2:
                self.assertEqual(cwd, pathlib.Path(command[-2]).parent)
            if len(commands) == 3 and rate is not None and analyser_result == 0:
                report = pathlib.Path(command[command.index("--json") + 1])
                report.write_text(json.dumps({
                    "event_count": integration.clip_seconds(rate) if pair_count is None else pair_count,
                    "metadata": {"playback_rate": float(rate)},
                    "phases": phases if phases is not None else {
                        "startup": {}, "steady_state": {},
                    },
                }), encoding="utf-8")
            return analyser_result if len(commands) == 3 else 0

        arguments = ["capture_integration.py", "runner", "analyser"]
        if rate is not None:
            arguments.append(rate)
        with (mock.patch.object(sys, "argv", arguments),
              mock.patch.object(integration.shutil, "which", return_value="ffmpeg"),
              mock.patch.object(integration, "run", side_effect=run),
              contextlib.redirect_stderr(io.StringIO())):
            result = integration.main()
        return result, commands

    def test_default_preserves_legacy_invocation(self):
        result, commands = self.invoke()
        self.assertEqual(result, 0)
        self.assertEqual(commands[0][commands[0].index("--duration") + 1], "8")
        self.assertNotIn("--beep-ms", commands[0])
        self.assertNotIn("--rate", commands[1])
        self.assertIn("--enforce", commands[2])
        self.assertNotIn("--require-steady-state", commands[2])

    def test_explicit_rates_require_complete_enforced_capture(self):
        for rate, duration in (("0.5", "8"), ("1.5", "18"), ("2.0", "24")):
            with self.subTest(rate=rate):
                result, commands = self.invoke(rate)
                self.assertEqual(result, 0)
                self.assertEqual(commands[0][commands[0].index("--duration") + 1],
                                 duration)
                self.assertEqual(commands[0][commands[0].index("--beep-ms") + 1], "100")
                self.assertEqual(commands[1][1:3], ["--rate", rate])
                self.assertIn("--enforce", commands[2])
                self.assertIn("--require-steady-state", commands[2])
                self.assertEqual(self.invoke(rate, analyser_result=1)[0], 1)
                self.assertEqual(self.invoke(rate, phases={"startup": {}})[0], 1)

    def test_rejects_a_missing_flash_and_its_matching_beep(self):
        self.assertEqual(self.invoke("0.5", pair_count=7)[0], 1)

    def test_rejects_spurious_marker_pairs(self):
        self.assertEqual(self.invoke("2.0", pair_count=25)[0], 1)


if __name__ == "__main__":
    unittest.main()
