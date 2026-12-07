import subprocess
import sys
import unittest


RUNNER = sys.argv.pop()


class CaptureRunnerCliTest(unittest.TestCase):
    def test_valid_rates_reach_argument_validation(self):
        for rate in ("0.5", "2", ".5", "2.", "5e-1", "2E+0"):
            with self.subTest(rate=rate):
                result = subprocess.run(
                    [RUNNER, "--rate", rate], capture_output=True, text=True,
                    check=False,
                )
                self.assertEqual(result.returncode, 2)
                self.assertIn("usage:", result.stderr)

    def test_invalid_rates_are_rejected(self):
        for rate in ("", "0", "-1", "+1", "nan", "inf", "1e9999", "1e-9999",
                     " 0.5", "0.5 ", "0.5x", "1e", "0x1p0", "."):
            with self.subTest(rate=rate):
                result = subprocess.run(
                    [RUNNER, "--rate", rate], capture_output=True, text=True,
                    check=False,
                )
                self.assertEqual(result.returncode, 2)
                self.assertIn("invalid playback rate", result.stderr)


if __name__ == "__main__":
    unittest.main()
