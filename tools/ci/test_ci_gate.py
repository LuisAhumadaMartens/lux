import unittest

from require_ci_jobs import validation_error


ALWAYS = {"changes", "actionlint", "attribution", "settings", "conformance",
          "compatibility"}
CHEAP = {"format", "tokens", "tokens_swift", "tokens_validate", "themes_official", "prose",
         "site", "shaders", "parser-instructions"}
HEAVY = {"tidy", "build", "sanitizers", "fuzz", "windows", "av_sync", "wasm",
         "cpp-reference", "licence", "conformance-remote"}
REDUCED = {"gcc-pull-request"}
FLAGS = ("cxx", "av_sync", "wasm", "cpp_reference", "tokens", "site", "shaders",
         "parser_perf", "gcc")


def needs_for(required, full, paths):
    needs = {name: {"result": "success" if name in required else "skipped"}
             for name in ALWAYS | CHEAP | HEAVY | REDUCED}
    needs["changes"]["outputs"] = {flag: paths for flag in FLAGS}
    needs["changes"]["outputs"]["full_ci"] = full
    needs["changes"]["outputs"]["desktop_pressure"] = "false"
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

    def test_pull_request_without_full_ci_requires_the_gcc_build_for_native_sources(self):
        needs = needs_for(ALWAYS | CHEAP | REDUCED | {"wasm"}, "false", "true")
        self.assertEqual(validation_error(needs, "pull_request"), "")
        for result in ("failure", "skipped", "cancelled", ""):
            with self.subTest(result=result):
                needs["gcc-pull-request"]["result"] = result
                self.assertIn("gcc-pull-request", validation_error(needs, "pull_request"))

    def test_gcc_pull_request_build_is_skipped_when_the_matrix_covers_it(self):
        for event, full, required in (
                ("pull_request", "true", ALWAYS | CHEAP | HEAVY),
                ("push", "true", ALWAYS | CHEAP | HEAVY),
                ("pull_request", "false", ALWAYS | {"wasm"})):
            with self.subTest(event=event, full=full):
                needs = needs_for(required, full, "true" if full == "true" else "false")
                self.assertEqual(validation_error(needs, event), "")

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
        for flag in ("full_ci", "desktop_pressure", *FLAGS):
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

    def test_windows_failure_fails_every_event(self):
        needs = needs_for(ALWAYS | CHEAP | HEAVY, "true", "true")
        for event in ("push", "pull_request", "schedule", ""):
            for result in ("failure", "skipped", "cancelled", ""):
                with self.subTest(event=event, result=result):
                    needs["windows"]["result"] = result
                    self.assertIn("windows", validation_error(needs, event))

    def test_pressure_reader_requires_windows_on_a_reduced_pull_request(self):
        needs = needs_for(ALWAYS | CHEAP | REDUCED | {"wasm", "windows"}, "false", "true")
        needs["changes"]["outputs"]["desktop_pressure"] = "true"
        self.assertEqual(validation_error(needs, "pull_request"), "")
        for result in ("failure", "skipped", "cancelled"):
            with self.subTest(result=result):
                needs["windows"]["result"] = result
                self.assertIn("windows", validation_error(needs, "pull_request"))


if __name__ == "__main__":
    unittest.main()
