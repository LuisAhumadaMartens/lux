import json
import pathlib
import subprocess
import unittest
from unittest import mock

import dependency_vcpkg_plan
import yaml


class VcpkgPlanTest(unittest.TestCase):
    @mock.patch("dependency_vcpkg_plan.subprocess.run")
    @mock.patch("pathlib.Path.exists", return_value=False)
    @mock.patch("pathlib.Path.unlink")
    @mock.patch("builtins.print")
    def test_failed_plan_reports_vcpkg_diagnostics(self, output, unlink, exists, run):
        run.side_effect = subprocess.CalledProcessError(
            1, ["vcpkg"], output="install failed", stderr="lock is busy")
        args = ["plan", "--vcpkg", "vcpkg", "--triplet", "x64-linux",
                "--host-triplet", "x64-linux", "--installed", "unused", "--output", "plan.json"]
        with mock.patch("sys.argv", args):
            self.assertEqual(dependency_vcpkg_plan.main(), 2)
        self.assertIn("lock is busy", [call.args[0] for call in output.call_args_list])

    def test_parse_host_target_features_and_overlay(self):
        packages = dependency_vcpkg_plan.parse_plan(
            "Detecting compiler\nThe following packages will be built and installed:\n"
            "    curl[core,http2,ssl]:x64-linux@8.23.0 -- /path/to/port\n"
            "  * vcpkg-cmake:x64-linux@2025-08-07#1\n"
            "Additional packages (*) will be modified to complete this operation.\n"
        )
        self.assertEqual(packages[0]["features"], ["core", "http2", "ssl"])
        self.assertEqual(packages[1]["version"], "2025-08-07#1")

    def test_rejects_unrecognized_incomplete_or_duplicate_plan(self):
        for text in ("", "The following packages will be built and installed:\n",
                     "The following packages will be built and installed:\n    unknown output\n",
                     "The following packages will be built and installed:\n"
                     "    a:x64-linux@1\n    a:x64-linux@1\n"):
            with self.subTest(text=text), self.assertRaises(ValueError):
                dependency_vcpkg_plan.parse_plan(text)

    @mock.patch("dependency_vcpkg_plan.dependency_inventory.installed_inventory")
    def test_compares_both_host_and_target_and_versions(self, inventory):
        plan = [{"triplet": "arm64-ios-lux", "name": "a", "version": "1", "features": ["core", "extra"]},
                {"triplet": "arm64-osx", "name": "tool", "version": "2#1", "features": ["core"]}]
        installed = pathlib.Path("installed")
        inventory.return_value = list(plan)
        dependency_vcpkg_plan.verify_installed(plan, installed)
        inventory.return_value = plan[:1]
        with self.assertRaisesRegex(ValueError, "plan/install mismatch"):
            dependency_vcpkg_plan.verify_installed(plan, installed)
        inventory.return_value = [plan[0], dict(plan[1], version="2")]
        with self.assertRaisesRegex(ValueError, "plan/install mismatch"):
            dependency_vcpkg_plan.verify_installed(plan, installed)
        inventory.return_value = [dict(plan[0], features=["core"]), plan[1]]
        with self.assertRaisesRegex(ValueError, "feature mismatch"):
            dependency_vcpkg_plan.verify_installed(plan, installed)
        inventory.return_value = [dict(plan[0], features=["core", "extra", "unexpected"]), plan[1]]
        with self.assertRaisesRegex(ValueError, "feature mismatch"):
            dependency_vcpkg_plan.verify_installed(plan, installed)

    def test_feature_stanzas_are_compared_with_plan(self):
        installed = pathlib.Path("installed")
        status = ("Package: a\nVersion: 1\nArchitecture: x64-linux\n"
                  "Status: install ok installed\n\n")
        feature = ("Package: a\nFeature: tls\nArchitecture: x64-linux\n"
                   "Status: install ok installed\n\n")
        spdx = installed / "x64-linux/share/a/vcpkg.spdx.json"
        plan = [{"triplet": "x64-linux", "name": "a", "version": "1",
                 "features": ["core", "tls"]}]
        with mock.patch.object(pathlib.Path, "read_text", return_value=status + feature) as read, \
             mock.patch.object(pathlib.Path, "glob", return_value=[spdx]), \
             mock.patch.object(dependency_vcpkg_plan.third_party, "package_expression",
                               return_value=({"versionInfo": "1", "licenseConcluded": "MIT"}, None)):
            dependency_vcpkg_plan.verify_installed(plan, installed)
            read.return_value = status
            with self.assertRaisesRegex(ValueError, "feature mismatch"):
                dependency_vcpkg_plan.verify_installed(plan, installed)
            read.return_value = status + feature + feature.replace("tls", "extra")
            with self.assertRaisesRegex(ValueError, "feature mismatch"):
                dependency_vcpkg_plan.verify_installed(plan, installed)

    def test_workflows_check_out_the_pinned_vcpkg_baseline_literally(self):
        root = pathlib.Path(__file__).resolve().parents[2]
        baseline = json.loads((root / "vcpkg.json").read_text(encoding="utf-8"))["builtin-baseline"]
        checkouts = 0
        for path in sorted((root / ".github/workflows").glob("*.yml")):
            workflow = yaml.load(path.read_text(encoding="utf-8"), Loader=yaml.BaseLoader)
            for job in workflow["jobs"].values():
                for step in job.get("steps", []):
                    if step.get("with", {}).get("repository") == "microsoft/vcpkg":
                        checkouts += 1
                        self.assertEqual(step["with"]["ref"], baseline, path.name)
        self.assertGreater(checkouts, 0)

    def test_workflow_scans_closures_only_on_labeled_pull_requests(self):
        path = pathlib.Path(__file__).resolve().parents[2] / ".github/workflows/dependency-scan.yml"
        workflow = yaml.load(path.read_text(encoding="utf-8"), Loader=yaml.BaseLoader)
        pull = workflow["on"]["pull_request"]
        self.assertIn("labeled", pull["types"])
        self.assertIn("synchronize", pull["types"])
        self.assertIn("vcpkg.json", pull["paths"])
        gate = "github.event_name != 'pull_request' || contains(github.event.pull_request.labels.*.name, 'full-ci')"
        self.assertEqual(workflow["permissions"], {"contents": "read"})
        for job_name, job in workflow["jobs"].items():
            self.assertEqual(job["if"], "github.event_name != 'pull_request'"
                             if job_name == "ghsa-audit" else gate)
            for step in job.get("steps", []):
                self.assertNotIn("secrets.", str(step))
                self.assertNotIn("actions/cache", step.get("uses", ""))
                if step.get("uses", "").startswith("actions/checkout@"):
                    self.assertEqual(step["with"]["persist-credentials"], "false")
                if "GITHUB_TOKEN" in step.get("env", {}):
                    self.assertEqual(step["env"]["GITHUB_TOKEN"],
                                     "${{ github.event_name != 'pull_request' && github.token || '' }}")
                if "GH_TOKEN" in step.get("env", {}):
                    self.assertEqual(job_name, "ghsa-audit")
                self.assertNotIn("EMSDK_VERSION", step.get("env", {}))
        job = workflow["jobs"]["cross-triplet"]
        self.assertIn("fromJSON(needs.scan-matrix.outputs.unix)", job["strategy"]["matrix"])
        names = {step.get("name"): step for step in job["steps"]}
        self.assertIn("dependency_native_scan.py", names["Verify installed upstream provenance"]["run"])
        self.assertIn("dependency_scan.py", names["Scan resolved upstream commits"]["run"])
        self.assertEqual(names["Upload plan, inventory, provenance and findings"]["if"], "always()")
        for job_name in ("cross-triplet", "windows-dependencies"):
            steps = {step.get("name"): step for step in workflow["jobs"][job_name]["steps"]}
            self.assertIn("dependency_vcpkg_plan.py", steps["Record resolved install plan"]["run"])
            self.assertIn("--verify", steps["Compare installed closure with plan"]["run"])
            self.assertIn("dependency_native_scan.py", steps["Verify installed upstream provenance"]["run"])
            self.assertIn("dependency_scan.py", steps["Scan resolved upstream commits"]["run"])
        for job_name in ("native", "cross-triplet", "windows-dependencies"):
            steps = {step.get("name"): step for step in workflow["jobs"][job_name]["steps"]}
            scan = steps["Scan resolved upstream commits"]["run"]
            for flag in ("--native-inventory", "--native-provenance", "--native-exemptions"):
                self.assertIn(flag, scan)
            self.assertNotIn("--no-git-exemptions", scan)
        self.assertEqual(job["strategy"]["max-parallel"], "3")
        self.assertEqual(workflow["jobs"]["windows-dependencies"]["strategy"]["max-parallel"], "1")
        schedule = [item["cron"] for item in workflow["on"]["schedule"]]
        self.assertIn("31 5 * * *", schedule)
        self.assertIn("31 6 * * 1", schedule)
        selector = workflow["jobs"]["scan-matrix"]["steps"][-1]["run"]
        self.assertIn('"$EVENT_NAME" != schedule', selector)
        self.assertIn('"$EVENT_SCHEDULE" = \'31 6 * * 1\'', selector)
        license_steps = {step.get("name"): step for step in workflow["jobs"]["lockfiles"]["steps"]}
        self.assertIn("dependency_lock_licenses.py", license_steps["Inventory registry-backed licences"]["run"])
        self.assertIn("--sbom-output", license_steps["Inventory registry-backed licences"]["run"])
        self.assertIn("always()", license_steps["Upload scan results"]["if"])
        ghsa_steps = {step.get("name"): step for step in workflow["jobs"]["ghsa-audit"]["steps"]}
        self.assertIn("dependency_ghsa_matches.py", ghsa_steps["Match GitHub advisories"]["run"])
        self.assertEqual(ghsa_steps["Upload GitHub advisory audit"]["if"], "always()")


if __name__ == "__main__":
    unittest.main()
