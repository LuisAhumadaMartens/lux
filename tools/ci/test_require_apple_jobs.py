import unittest

from require_apple_jobs import validation_error


def needs_for(run, results):
    needs = {name: {"result": result} for name, result in results.items()}
    needs["gate"]["outputs"] = {"run": run}
    return needs


RAN = {"gate": "success", "simulator-matrix": "success",
       "apple-xcframework": "success", "simulator": "success"}
SKIPPED = {"gate": "success", "simulator-matrix": "success",
           "apple-xcframework": "skipped", "simulator": "skipped"}


class RequireAppleJobsTest(unittest.TestCase):
    def test_gate_requires_exact_results_for_each_decision(self):
        for run, expected in (("true", RAN), ("false", SKIPPED)):
            needs = needs_for(run, expected)
            self.assertEqual(validation_error(needs), "")
            for name, result in expected.items():
                for other in ("success", "skipped", "failure", "cancelled", ""):
                    if other == result:
                        continue
                    with self.subTest(run=run, job=name, result=other):
                        broken = needs_for(run, {**expected, name: other})
                        self.assertIn(name, validation_error(broken))

    def test_skipped_macos_jobs_pass_only_when_the_gate_skipped_them(self):
        self.assertEqual(validation_error(needs_for("false", SKIPPED)), "")
        self.assertIn("apple-xcframework", validation_error(needs_for("true", SKIPPED)))

    def test_failed_or_cancelled_macos_jobs_fail_the_summary(self):
        for result in ("failure", "cancelled"):
            with self.subTest(result=result):
                results = {**RAN, "simulator": result}
                self.assertIn("simulator", validation_error(needs_for("true", results)))

    def test_invalid_decision_and_unknown_jobs_fail_closed(self):
        self.assertIn("gate decision", validation_error(needs_for("", RAN)))
        needs = needs_for("true", RAN)
        needs["extra"] = {"result": "success"}
        self.assertIn("extra", validation_error(needs))


if __name__ == "__main__":
    unittest.main()
