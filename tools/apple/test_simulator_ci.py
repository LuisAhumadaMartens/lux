import contextlib
import io
import json
import re
import unittest
from unittest import mock

import simulator_ci


def runtime(platform, release, families, available=True):
    return {
        "identifier": f"com.apple.CoreSimulator.SimRuntime.{platform}-{release.replace('.', '-')}",
        "name": f"{platform} {release}",
        "version": release,
        "isAvailable": available,
        "supportedDeviceTypes": [
            {"identifier": f"device.{family}", "name": family, "productFamily": family}
            for family in families
        ],
    }


class SimulatorCITest(unittest.TestCase):
    def test_matrix_matches_compatibility_floor_and_required_coverage(self):
        compatibility = (simulator_ci.ROOT / "docs/compatibility.md").read_text(encoding="utf-8")
        floor = re.search(r"\| iOS, iPadOS, tvOS \| (\d+) \|", compatibility)
        self.assertIsNotNone(floor)
        self.assertEqual(simulator_ci.MINIMUM, int(floor.group(1)))
        rows = json.loads(simulator_ci.MATRIX.read_text(encoding="utf-8"))["include"]
        keys = [(row["device"], row["runtime"], row["sanitizer"]) for row in rows]
        self.assertEqual(len(keys), len(set(keys)))
        self.assertEqual(set(keys), {
            (device, release, "none")
            for device in simulator_ci.PLATFORMS
            for release in ("minimum", "latest")
        } | {("iPhone", "latest", sanitizer) for sanitizer in ("address", "thread")})
        for row in rows:
            self.assertEqual(row["platform"], simulator_ci.PLATFORMS[row["device"]][0] + " Simulator")

    def test_selection_filters_platform_major_availability_and_family(self):
        runtimes = [
            runtime("iOS", "17.0", ["iPhone", "iPad"]),
            runtime("iOS", "26.0", ["iPhone"]),
            runtime("iOS", "26.2", ["iPhone", "iPad"]),
            runtime("iOS", "26.3", ["iPhone"], False),
            runtime("tvOS", "26.5", ["Apple TV"]),
        ]
        selected, device = simulator_ci.select_runtime(runtimes, "iPad", "latest", "26.6")
        self.assertEqual(selected["version"], "26.2")
        self.assertEqual(device["productFamily"], "iPad")
        selected, _ = simulator_ci.select_runtime(runtimes, "iPhone", "minimum", "26.6")
        self.assertEqual(selected["version"], "17.0")
        self.assertEqual(simulator_ci.select_runtime(runtimes, "Apple TV", "minimum", "26.6"), None)

    def test_missing_latest_or_incompatible_device_is_error(self):
        with self.assertRaises(RuntimeError):
            simulator_ci.select_runtime([runtime("iOS", "17.0", ["iPhone"])], "iPhone", "latest", "26.6")
        with self.assertRaises(RuntimeError):
            simulator_ci.select_runtime([runtime("iOS", "17.0", ["iPhone"])], "iPad", "minimum", "26.6")

    def test_prefers_general_runtime_over_single_device_variant(self):
        general = runtime("iOS", "26.0", ["iPhone", "iPad"])
        variant = runtime("iOS", "26.0", ["iPhone"])
        variant["identifier"] += "-special"
        selected, _ = simulator_ci.select_runtime([variant, general], "iPhone", "latest", "26.0")
        self.assertEqual(selected, general)

    def test_dynamic_matrix_omits_only_unavailable_minimum_runtimes(self):
        matrix = json.loads(simulator_ci.MATRIX.read_text(encoding="utf-8"))
        runtimes = [
            runtime("iOS", "17.2", ["iPhone", "iPad"]),
            runtime("iOS", "26.0", ["iPhone", "iPad"]),
            runtime("tvOS", "26.0", ["Apple TV"]),
        ]
        selected, gaps = simulator_ci.matrix_for_runtimes(
            matrix, runtimes, {"iOS": "26.0", "tvOS": "26.0"}
        )
        self.assertEqual(len(selected["include"]), 7)
        self.assertNotIn(("Apple TV", "minimum"), {
            (row["device"], row["runtime"]) for row in selected["include"]
        })
        self.assertEqual(gaps, ["Coverage gap: tvOS 17 runtime is unavailable; Apple TV was not tested."])
        runtimes.append(runtime("tvOS", "17.0", ["Apple TV"]))
        selected, gaps = simulator_ci.matrix_for_runtimes(
            matrix, runtimes, {"iOS": "26.0", "tvOS": "26.0"}
        )
        self.assertEqual(selected, matrix)
        self.assertEqual(gaps, [])

    def test_dynamic_matrix_requires_latest_and_compatible_devices(self):
        matrix = json.loads(simulator_ci.MATRIX.read_text(encoding="utf-8"))
        sdks = {"iOS": "26.0", "tvOS": "26.0"}
        with self.assertRaises(RuntimeError):
            simulator_ci.matrix_for_runtimes(
                matrix, [runtime("iOS", "26.0", ["iPhone", "iPad"])], sdks
            )
        with self.assertRaises(RuntimeError):
            simulator_ci.matrix_for_runtimes(
                matrix, [runtime("iOS", "17.0", ["iPhone"]),
                         runtime("iOS", "26.0", ["iPhone", "iPad"]),
                         runtime("tvOS", "26.0", ["Apple TV"])], sdks
            )

    def test_gap_report_is_written_to_job_summary(self):
        summary = mock.mock_open()
        stderr = io.StringIO()
        with mock.patch.dict(simulator_ci.os.environ, {"GITHUB_STEP_SUMMARY": "summary"}), \
                mock.patch("builtins.open", summary), contextlib.redirect_stderr(stderr):
            simulator_ci.report_gaps(["missing runtime"])
        self.assertIn("::warning::missing runtime", stderr.getvalue())
        self.assertIn("missing runtime", "".join(
            call.args[0] for call in summary().write.call_args_list
        ))

    def test_selected_minimum_disappearing_fails_instead_of_skipping(self):
        with mock.patch.object(simulator_ci.sys, "argv", ["simulator_ci.py", "select", "iPhone", "minimum"]), \
                mock.patch.object(simulator_ci, "available_runtimes", return_value=[]), \
                mock.patch.object(simulator_ci, "sdk_version", return_value="26.0"):
            with self.assertRaisesRegex(RuntimeError, "disappeared before testing"):
                simulator_ci.main()


if __name__ == "__main__":
    unittest.main()
