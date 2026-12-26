import argparse
import contextlib
import io
import json
import pathlib
import shutil
import sys
import tempfile
import unittest
from unittest import mock

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))

import conformance

ROOT = conformance.ROOT
STREAMS = [
    {"id": "one-hls", "url": "https://example.test/one.m3u8", "tags": ["h264"]},
    {"id": "two-dash", "url": "https://example.test/two.mpd", "tags": ["aac"]},
]
RUN = {"id": "7", "attempt": "1",
       "url": "https://github.com/LuisAhumadaMartens/Lux/actions/runs/7/attempts/1"}


def passed():
    return ("Passed", "")


def failed(message="did not start"):
    return ("Failed", message)


def results_of(one, two):
    return {"testStream_one_hls": one, "testStream_two_dash": two}


def judge(results, known=(), available=True):
    return conformance.judge(STREAMS, results, list(known), "iPhone 17", "26.5",
                             available=lambda url: available)


def known(stream="one-hls", device="iPhone", system="26", issue=12, intermittent=False):
    return {"stream": stream, "issue": issue, "device": device, "os": system,
            "intermittent": intermittent}


class CheckTest(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.root = pathlib.Path(temporary.name)
        tests = self.root / conformance.TESTS
        tests.parent.mkdir(parents=True)
        shutil.copy2(ROOT / conformance.TESTS, tests)
        self.tests = tests
        catalogue = conformance.sample_app.catalogue(ROOT)
        patch = mock.patch.object(conformance.sample_app, "catalogue", lambda root: catalogue)
        patch.start()
        self.addCleanup(patch.stop)

    def edit(self, old, new):
        text = self.tests.read_text(encoding="utf-8")
        self.assertIn(old, text)
        self.tests.write_text(text.replace(old, new, 1), encoding="utf-8")

    def problems(self):
        return "\n".join(conformance.check(self.root))

    def test_the_committed_tests_match_the_manifest(self):
        self.assertEqual(self.problems(), "")

    def test_a_stream_without_a_test_fails(self):
        self.edit('play("akamai-bbb-30fps-dash")', "")
        self.assertIn("no test for the manifest stream akamai-bbb-30fps-dash", self.problems())

    def test_a_test_for_a_stream_outside_the_set_fails(self):
        self.edit('play("akamai-bbb-30fps-dash")', 'play("removed-stream")')
        self.assertIn("tests removed-stream, which is not in the Apple", self.problems())

    def test_a_video_stream_checked_as_audio_only_fails(self):
        self.edit('play("akamai-bbb-30fps-dash")', 'play("akamai-bbb-30fps-dash", .audioOnly)')
        self.assertIn('play("akamai-bbb-30fps-dash")', self.problems())

    def test_a_test_named_after_another_stream_fails(self):
        self.edit("func testStream_akamai_bbb_30fps_dash()", "func testStream_other()")
        self.assertIn("testStream_akamai_bbb_30fps_dash", self.problems())


class KnownFailureTest(unittest.TestCase):
    def load(self, entries):
        with tempfile.TemporaryDirectory() as directory:
            path = pathlib.Path(directory) / "known.json"
            path.write_text(json.dumps({"failures": entries}), encoding="utf-8")
            return conformance.known_failures(path, {"one-hls"})

    def test_the_committed_list_is_valid(self):
        streams = {entry["id"] for entry in conformance.sample_app.catalogue(ROOT)}
        conformance.known_failures(ROOT / conformance.KNOWN, streams)

    def test_an_entry_needs_every_field_with_its_type(self):
        self.assertEqual(self.load([known()]), [known()])
        missing = known()
        del missing["os"]
        for entry in (missing, known(stream="nothing"), known(issue=0), known(issue="12"),
                      known(device=""), known(device=17), known(system=26), known(system="26.4"),
                      known(intermittent="yes")):
            with self.subTest(entry=entry), self.assertRaises(ValueError):
                self.load([entry])

    def test_an_entry_covers_only_its_device_family_and_major_version(self):
        entries = [known()]
        self.assertEqual(
            conformance.known_failure(entries, "one-hls", "iPhone 17", "26.5"), known())
        for stream, device, system in (("two-dash", "iPhone 17", "26.5"),
                                       ("one-hls", "iPad (A16)", "26.5"),
                                       ("one-hls", "iPhone 17", "27.0")):
            self.assertIsNone(conformance.known_failure(entries, stream, device, system))


class JudgeTest(unittest.TestCase):
    def statuses(self, cases):
        return [case["status"] for case in cases]

    def test_passing_streams_pass(self):
        cases, problems = judge(results_of(passed(), passed()))
        self.assertEqual(self.statuses(cases), ["passed", "passed"])
        self.assertEqual(problems, [])
        self.assertEqual(cases[0]["id"], "conformance.apple_playback.one-hls")

    def test_a_failure_fails_the_run_with_its_message(self):
        cases, problems = judge(results_of(failed(), passed()))
        self.assertEqual(self.statuses(cases), ["failed", "passed"])
        self.assertEqual(problems, ["one-hls failed: did not start"])

    def test_a_stream_the_host_cannot_fetch_is_unavailable(self):
        cases, problems = judge(results_of(failed(), passed()), available=False)
        self.assertEqual(self.statuses(cases), ["unavailable", "passed"])
        self.assertEqual(problems, [])

    def test_a_known_failure_is_reported_and_does_not_fail_the_run(self):
        cases, problems = judge(results_of(failed(), passed()), [known()])
        self.assertEqual(self.statuses(cases), ["failed", "passed"])
        self.assertEqual(cases[0]["reason"], "known failure #12: did not start")
        self.assertEqual(problems, [])

    def test_a_known_failure_that_passes_fails_the_run(self):
        _, problems = judge(results_of(passed(), passed()), [known()])
        self.assertEqual(problems, ["one-hls passes now: remove its known failure (#12)"])

    def test_an_intermittent_known_failure_may_pass(self):
        cases, problems = judge(results_of(passed(), passed()), [known(intermittent=True)])
        self.assertEqual(self.statuses(cases), ["passed", "passed"])
        self.assertEqual(problems, [])

    def test_a_stream_without_a_result_fails_the_run(self):
        cases, problems = judge({"testStream_two_dash": passed()})
        self.assertEqual(self.statuses(cases), ["skipped", "passed"])
        self.assertEqual(problems, ["one-hls did not run"])

    def test_a_run_in_which_nothing_passes_fails(self):
        _, problems = judge(results_of(failed(), failed()), available=False)
        self.assertEqual(problems, ["no stream passed"])


class ReportTest(unittest.TestCase):
    def tree(self):
        catalogue = conformance.sample_app.catalogue(ROOT)
        nodes = [{"nodeType": "Test Case", "name": conformance.test_name(entry["id"]) + "()",
                  "result": "Passed"} for entry in catalogue]
        nodes[0]["result"] = "Failed"
        nodes[0]["children"] = [{"nodeType": "Failure Message", "name": "did | not\nstart"}]
        return {"devices": [{"modelName": "iPhone 17", "osVersion": "26.5"}],
                "testNodes": [{"nodeType": "Test Suite", "name": "ConformanceTests",
                               "children": nodes}]}

    def test_outcomes_read_the_result_and_the_first_failure_message(self):
        found = conformance.outcomes(self.tree())
        first = conformance.sample_app.catalogue(ROOT)[0]["id"]
        self.assertEqual(found[conformance.test_name(first)], ("Failed", "did | not start"))

    def test_a_reason_drops_the_xctest_prefix_and_source_location(self):
        self.assertEqual(
            conformance.plain("failed - x did not start: state failed (/a/B.swift:7)"),
            "x did not start: state failed")

    def test_the_document_follows_the_shared_result_schema(self):
        cases, _ = judge(results_of(passed(), passed()))
        streams = [{"id": "apple-bipbop-advanced-hls"}, {"id": "akamai-bbb-30fps-dash"}]
        result = conformance.document(
            cases, streams=streams, device="iPhone 17", system="26.5", commit="a" * 40,
            created="2026-12-23T10:00:00Z", run=RUN, toolchain="Xcode 26.6")
        self.assertEqual(result["platform"], "iOS, iPadOS, tvOS")
        self.assertEqual(result["suite"], "stream")
        self.assertEqual({case["evidence"] for case in result["cases"]}, {RUN["url"]})
        self.assertEqual({case["feature"] for case in result["cases"]},
                         {"DASH", "HLS (TS, fMP4/CMAF)"})

    def test_a_report_writes_the_results_and_links_the_bundle(self):
        with tempfile.TemporaryDirectory() as directory:
            output = pathlib.Path(directory) / "results/conformance.json"
            args = argparse.Namespace(
                xcresult=pathlib.Path("Conformance.xcresult"), output=output,
                commit="b" * 40, run_id="7", run_attempt="1", toolchain="Xcode 26.6",
                artefact="apple-results-iPhone")
            stdout, stderr = io.StringIO(), io.StringIO()
            with mock.patch.object(conformance, "read_report", lambda bundle: self.tree()), \
                    mock.patch.object(conformance, "known_failures", lambda path, streams: []), \
                    mock.patch.object(conformance, "reachable", lambda url: True), \
                    mock.patch.object(conformance, "judge", wraps=self.judge_reachable), \
                    mock.patch.dict("os.environ", {"GITHUB_STEP_SUMMARY": ""}), \
                    contextlib.redirect_stdout(stdout), contextlib.redirect_stderr(stderr):
                status = conformance.report(args)
            self.assertEqual(status, 1)
            self.assertIn("::error::", stderr.getvalue())
            self.assertIn("apple-results-iPhone", stdout.getvalue())
            self.assertIn("did \\| not start", stdout.getvalue())
            written = json.loads(output.read_text(encoding="utf-8"))
            self.assertEqual(
                sum(case["status"] == "failed" for case in written["cases"]), 1)

    JUDGE = staticmethod(conformance.judge)

    def judge_reachable(self, streams, results, entries, device, system):
        return self.JUDGE(streams, results, entries, device, system, available=lambda url: True)


class ReachableTest(unittest.TestCase):
    def test_a_fetch_error_makes_a_stream_unreachable(self):
        error = conformance.urllib.error.URLError("no route")
        with mock.patch.object(conformance.urllib.request, "urlopen", side_effect=error):
            self.assertFalse(conformance.reachable("https://example.test/a.m3u8"))

    def test_a_response_makes_a_stream_reachable(self):
        response = mock.MagicMock()
        with mock.patch.object(conformance.urllib.request, "urlopen", return_value=response):
            self.assertTrue(conformance.reachable("https://example.test/a.m3u8"))


if __name__ == "__main__":
    unittest.main()
