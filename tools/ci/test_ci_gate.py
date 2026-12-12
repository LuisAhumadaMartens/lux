import unittest

from require_ci_jobs import validation_error


ALWAYS = {"changes", "actionlint", "settings", "conformance", "compatibility"}
CHEAP = {"format", "tokens", "tokens_swift", "tokens_validate", "prose", "site"}
HEAVY = {"tidy", "build", "sanitizers", "fuzz", "windows", "av_sync", "wasm",
         "cpp-reference", "licence", "conformance-remote"}
FLAGS = ("cxx", "av_sync", "wasm", "cpp_reference", "tokens", "site")


def needs_for(required, full, paths):
    needs = {name: {"result": "success" if name in required else "skipped"}
             for name in ALWAYS | CHEAP | HEAVY}
    needs["changes"]["outputs"] = {flag: paths for flag in FLAGS}
    needs["changes"]["outputs"]["full_ci"] = full
    return needs


class RequiredJobsTest(unittest.TestCase):
    def test_gate_requires_exact_results_for_each_policy(self):
        for full, paths, required in (
                ("false", "true", ALWAYS | CHEAP),
                ("true", "true", ALWAYS | CHEAP | HEAVY),
                ("false", "false", ALWAYS),
                ("true", "false", ALWAYS | {"licence", "conformance-remote"})):
            needs = needs_for(required, full, paths)
            self.assertEqual(validation_error(needs), "")
            for name, job in needs.items():
                expected = job["result"]
                for result in ("success", "skipped", "failure", "cancelled", ""):
                    if result == expected:
                        continue
                    with self.subTest(full=full, paths=paths, job=name, result=result):
                        job["result"] = result
                        self.assertIn(name, validation_error(needs))
                job["result"] = expected

    def test_full_ci_documentation_change_runs_only_matching_jobs(self):
        needs = needs_for(ALWAYS | {"prose", "site", "licence", "conformance-remote"},
                          "true", "false")
        needs["changes"]["outputs"]["site"] = "true"
        self.assertEqual(validation_error(needs), "")

    def test_pull_request_requires_wasm_reports_even_for_unrelated_paths(self):
        needs = needs_for(ALWAYS | {"wasm"}, "false", "false")
        self.assertEqual(validation_error(needs, "pull_request"), "")
        for result in ("failure", "skipped", "cancelled"):
            with self.subTest(result=result):
                needs["wasm"]["result"] = result
                self.assertIn("wasm", validation_error(needs, "pull_request"))

    def test_invalid_policy_or_classification_fails_closed(self):
        for flag in ("full_ci", *FLAGS):
            for invalid in ("", "yes", None):
                with self.subTest(flag=flag, invalid=invalid):
                    needs = needs_for(ALWAYS | CHEAP, "false", "true")
                    needs["changes"]["outputs"][flag] = invalid
                    self.assertIn(flag, validation_error(needs))

    def test_missing_job_result_fails_closed(self):
        for job in ("format", "build"):
            with self.subTest(job=job):
                needs = needs_for(ALWAYS | CHEAP, "false", "true")
                del needs[job]
                self.assertIn(job, validation_error(needs))

    def test_job_without_a_policy_fails_closed(self):
        needs = needs_for(ALWAYS | CHEAP, "false", "true")
        needs["new-job"] = {"result": "failure"}
        self.assertIn("new-job", validation_error(needs))

    def test_only_main_push_tolerates_windows_failure(self):
        needs = needs_for(ALWAYS | CHEAP | HEAVY, "true", "true")
        needs["windows"]["result"] = "failure"
        self.assertEqual(validation_error(needs, "push", "refs/heads/main"), "")
        for event, ref in (("pull_request", "refs/heads/main"),
                           ("push", "refs/heads/other"),
                           ("schedule", "refs/heads/main")):
            self.assertIn("windows", validation_error(needs, event, ref))
        for result in ("skipped", "cancelled", ""):
            needs["windows"]["result"] = result
            self.assertIn("windows",
                          validation_error(needs, "push", "refs/heads/main"))


if __name__ == "__main__":
    unittest.main()
