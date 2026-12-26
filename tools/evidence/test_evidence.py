import fractions
import io
import json
import pathlib
import sys
import tempfile
import unittest

import check
import evidence
import rules_integrity

TESTDATA = pathlib.Path(__file__).with_name("testdata")
GOLDEN = TESTDATA / "golden_log.jsonl"
EXPECTATION = TESTDATA / "expectation.json"
HEADER = '{"schema":1,"kind":"header","producer":"umbra"}'
ATTACHED = '{"t":1,"kind":"port_attached","ticket":1,"port_api":16}'
PRESENTED = ('{"t":2,"kind":"video_presented","ticket":1,"track":1,'
             '"pts_us":0,"stream":0,"frame":0}')


def log_text(*lines):
    return "\n".join((HEADER,) + lines) + "\n"


def expectation(**fields):
    value = {"schema": 1, "require": ["C0"]}
    value.update(fields)
    return evidence.read_expectation(json.dumps(value))


class ReadLogTest(unittest.TestCase):
    def test_golden_log_reads_and_holds_every_kind(self):
        log = evidence.read_log(GOLDEN.read_text(encoding="utf-8"))
        self.assertEqual(log.header["producer"], "umbra")
        self.assertEqual({record.kind for record in log.records}, evidence.KINDS)
        self.assertEqual(log.records[0].line, 2)
        self.assertEqual(log.records[0].ticket, 1)
        self.assertEqual(log.records[1].ticket, 0)

    def test_golden_log_uses_only_fields_the_reader_types(self):
        log = evidence.read_log(GOLDEN.read_text(encoding="utf-8"))
        known = evidence.INTEGER_FIELDS | evidence.TEXT_FIELDS | {"kind"}
        for record in log.records:
            self.assertLessEqual(set(record.fields), known, record.line)

    def test_records_keep_their_order_and_fields(self):
        log = evidence.read_log(log_text(ATTACHED, PRESENTED))
        self.assertEqual([record.kind for record in log.records],
                         ["port_attached", "video_presented"])
        self.assertEqual(log.records[1].get("frame"), 0)
        self.assertEqual(log.records[1].time, 2)
        self.assertEqual(log.of_kind("video_presented"), (log.records[1],))

    def test_a_log_without_a_final_newline_reads(self):
        log = evidence.read_log(log_text(ATTACHED).rstrip("\n"))
        self.assertEqual(len(log.records), 1)

    def test_unknown_kinds_and_fields_are_kept_and_not_refused(self):
        log = evidence.read_log(log_text(
            '{"kind":"future_kind","anything":[1,2]}',
            '{"t":3,"kind":"clock","future_field":"x"}'))
        self.assertEqual(log.records[0].kind, "future_kind")
        self.assertEqual(log.records[1].get("future_field"), "x")

    def test_unreadable_logs_are_refused(self):
        cases = {
            "": "empty",
            "\n": "not JSON",
            "[1]\n": "not an object",
            '{"schema":1}\n': "no kind",
            ATTACHED + "\n": "not a header",
            '{"schema":"1","kind":"header","producer":"umbra"}\n': "schema number",
            '{"schema":true,"kind":"header","producer":"umbra"}\n': "schema number",
            '{"schema":2,"kind":"header","producer":"umbra"}\n': "not known",
            '{"schema":1,"kind":"header"}\n': "producer",
            log_text(HEADER): "second header",
            log_text('{"t":1,"kind":"clock"'): "not JSON",
            log_text("", ATTACHED): "not JSON",
            log_text('{"t":1.5,"kind":"clock"}'): "t is not an integer",
            log_text('{"t":1,"kind":"clock","ticket":"2"}'): "ticket is not an integer",
            log_text('{"t":1,"kind":"lost","count":true}'): "count is not an integer",
            log_text('{"t":1,"kind":"player_state","state":3}'): "state is not text",
            log_text('{"kind":"video_presented","track":1}'): "no time",
            log_text('{"t":-1,"kind":"clock"}'): "negative",
            log_text('{"t":1,"kind":"clock","ticket":-1}'): "negative",
        }
        for text, message in cases.items():
            with self.subTest(text=text):
                with self.assertRaises(evidence.EvidenceError) as raised:
                    evidence.read_log(text)
                self.assertIn(message, str(raised.exception))

    def test_an_error_names_the_line(self):
        with self.assertRaises(evidence.EvidenceError) as raised:
            evidence.read_log(log_text(ATTACHED, "{"))
        self.assertTrue(str(raised.exception).startswith("line 3:"))


class ReadExpectationTest(unittest.TestCase):
    def test_the_example_reads_with_every_field(self):
        found = evidence.read_expectation(EXPECTATION.read_text(encoding="utf-8"))
        self.assertEqual(found.require,
                         ("C0", "C1", "C2", "C5", "C7", "C10", "C11", "C12"))
        self.assertTrue(found.ends)
        self.assertEqual(found.video.frame_rate, fractions.Fraction(30000, 1001))
        self.assertEqual(found.video.frame_duration_us,
                         fractions.Fraction(1001000, 30))
        self.assertEqual(found.video.frames, 300)
        self.assertEqual(found.video.track, 1)
        self.assertEqual(found.video.key_frame_interval, 30)
        self.assertEqual(found.video.streams[1], evidence.Stream(0, 1))
        self.assertEqual(found.audio.track, 2)
        self.assertEqual(found.allow.lateness_us, 33367)
        self.assertEqual(found.allow.replaced_seeks, 4)
        self.assertEqual(found.allow.old_frames_after_seeked, 1)
        self.assertEqual(found.allow.av_offset_us, (-60000, 40000))
        self.assertTrue(found.needs_port())

    def test_defaults_allow_nothing_and_require_the_integrity_rule(self):
        found = expectation(require=["C12"])
        self.assertEqual(found.require, ("C0", "C12"))
        self.assertTrue(found.ends)
        self.assertIsNone(found.video)
        self.assertIsNone(found.audio)
        self.assertIsNone(found.clock_rate_millionths)
        self.assertEqual(found.allow, evidence.Allow())
        self.assertEqual(found.allow.dropped_frames, 0)
        self.assertEqual(found.allow.waiting_events, 0)
        self.assertEqual(found.allow.silent_frames, 0)
        self.assertEqual(found.allow.skipped_audio_frames, 0)
        self.assertIsNone(found.allow.lateness_us)
        self.assertIsNone(found.allow.replaced_seeks)
        self.assertEqual(found.allow.old_frames_after_seeked, 0)
        self.assertEqual(found.allow.clock_rate_ppm, 2000)
        self.assertFalse(found.needs_port())

    def test_a_fixed_clock_rate_must_be_positive_integer_millionths(self):
        for value in (0, -1, 0.5, True):
            with self.subTest(value=value), self.assertRaises(evidence.EvidenceError):
                expectation(clock_rate_millionths=value)

    def test_required_rules_are_listed_in_rule_order(self):
        self.assertEqual(expectation(require=["C9", "C1"]).require,
                         ("C0", "C1", "C9"))

    def test_a_stream_defaults_to_no_offset_and_no_rendition(self):
        found = expectation(video={
            "frame_rate": [25, 1], "frames": 10, "streams": {"63": {}}})
        self.assertEqual(found.video.streams, {63: evidence.Stream(0, None)})
        self.assertIsNone(found.video.track)
        self.assertIsNone(found.video.key_frame_interval)

    def test_a_stream_offset_can_be_negative(self):
        found = expectation(video={
            "frame_rate": [25, 1], "frames": 10,
            "streams": {"0": {"first_pts_us": -40000}}})
        self.assertEqual(found.video.streams[0].first_pts_us, -40000)

    def test_invalid_expectations_are_refused(self):
        video = {"frame_rate": [30, 1], "frames": 30}
        cases = [
            ("{", "not JSON"),
            ("[]", "not an object"),
            (json.dumps({"require": ["C0"]}), "schema"),
            (json.dumps({"schema": 2, "require": ["C0"]}), "schema"),
            (json.dumps({"schema": True, "require": ["C0"]}), "schema"),
            (json.dumps({"schema": 1}), "requires no rule"),
            (json.dumps({"schema": 1, "require": []}), "not a list"),
            (json.dumps({"schema": 1, "require": "C0"}), "not a list"),
            (json.dumps({"schema": 1, "require": ["C17"]}), "unknown rule"),
            (json.dumps({"schema": 1, "require": ["C1", "C1"]}), "twice"),
            (json.dumps({"schema": 1, "require": ["C0"], "extra": 1}),
             "unknown fields: extra"),
            (json.dumps({"schema": 1, "require": ["C0"], "ends": 1}), "ends"),
            (json.dumps({"schema": 1, "require": ["C0"], "video": {}}),
             "frame_rate and frames"),
            (json.dumps({"schema": 1, "require": ["C0"],
                         "video": {**video, "frame_rate": [30]}}), "pair"),
            (json.dumps({"schema": 1, "require": ["C0"],
                         "video": {**video, "frame_rate": [0, 1]}}), "positive"),
            (json.dumps({"schema": 1, "require": ["C0"],
                         "video": {**video, "frame_rate": [30.0, 1]}}), "pair"),
            (json.dumps({"schema": 1, "require": ["C0"],
                         "video": {**video, "frames": 0}}), "at least 1"),
            (json.dumps({"schema": 1, "require": ["C0"],
                         "video": {**video, "key_frame_interval": 0}}),
             "at least 1"),
            (json.dumps({"schema": 1, "require": ["C0"],
                         "video": {**video, "fps": 30}}), "unknown fields: fps"),
            (json.dumps({"schema": 1, "require": ["C0"],
                         "video": {**video, "streams": {"64": {}}}}),
             "not a stream number"),
            (json.dumps({"schema": 1, "require": ["C0"],
                         "video": {**video, "streams": {"a": {}}}}),
             "not a stream number"),
            (json.dumps({"schema": 1, "require": ["C0"],
                         "video": {**video, "streams": {"0": {"x": 1}}}}),
             "unknown fields: x"),
            (json.dumps({"schema": 1, "require": ["C0"],
                         "video": {**video,
                                   "streams": {"0": {"first_pts_us": "0"}}}}),
             "first_pts_us"),
            (json.dumps({"schema": 1, "require": ["C0"],
                         "audio": {"sample_rate": 48000}}),
             "unknown fields: sample_rate"),
            (json.dumps({"schema": 1, "require": ["C15"],
                         "video_switch": {"rendition": 1}}), "max_latency_us"),
            (json.dumps({"schema": 1, "require": ["C15"],
                         "video_switch": {"position_us": 3000000, "rendition": 1,
                                          "max_latency_us": 0}}),
             "video_switch.max_latency_us"),
            (json.dumps({"schema": 1, "require": ["C0"],
                         "allow": {"dropped_frames": -1}}), "at least 0"),
            (json.dumps({"schema": 1, "require": ["C0"],
                         "allow": {"dropped": 1}}), "unknown fields: dropped"),
            (json.dumps({"schema": 1, "require": ["C0"],
                         "allow": {"av_offset_us": [5, -5]}}), "not ordered"),
            (json.dumps({"schema": 1, "require": ["C0"],
                         "allow": {"av_offset_us": 5}}), "pair"),
        ]
        for text, message in cases:
            with self.subTest(text=text):
                with self.assertRaises(evidence.EvidenceError) as raised:
                    evidence.read_expectation(text)
                self.assertIn(message, str(raised.exception))


class IntegrityRuleTest(unittest.TestCase):
    def check(self, text, expected):
        return rules_integrity.complete(evidence.read_log(text), expected)

    def test_a_log_without_loss_passes(self):
        outcome = self.check(log_text(ATTACHED, PRESENTED), expectation())
        self.assertEqual(outcome.status, evidence.PASSED)

    def test_a_lost_record_fails_and_names_its_lines(self):
        outcome = self.check(
            log_text(ATTACHED, '{"t":5,"kind":"lost","count":3}', PRESENTED,
                     '{"t":9,"kind":"lost","count":4}'),
            expectation())
        self.assertEqual(outcome.status, evidence.FAILED)
        self.assertIn("7 records", outcome.message)
        self.assertEqual(outcome.lines, (3, 5))

    def test_the_golden_log_fails_because_it_reports_a_loss(self):
        outcome = self.check(GOLDEN.read_text(encoding="utf-8"), expectation())
        self.assertEqual(outcome.status, evidence.FAILED)

    def test_port_rules_need_a_port_that_recorded(self):
        text = log_text('{"t":1,"kind":"media_event","event":"ended"}')
        self.assertEqual(
            self.check(text, expectation(require=["C1"])).status, evidence.FAILED)
        self.assertEqual(
            self.check(text, expectation(require=["C12"])).status, evidence.PASSED)

    def test_a_browser_log_needs_no_port_attached_record(self):
        text = "\n".join([
            '{"schema":1,"kind":"header","producer":"web"}', PRESENTED, ""])
        self.assertEqual(
            self.check(text, expectation(require=["C1"])).status, evidence.PASSED)
        text = "\n".join([
            '{"schema":1,"kind":"header","producer":"other"}', PRESENTED, ""])
        self.assertEqual(
            self.check(text, expectation(require=["C1"])).status, evidence.FAILED)

    def test_every_rule_about_port_records_is_marked(self):
        element_only = {info.identifier for info in evidence.RULES if not info.port}
        self.assertEqual(element_only, {"C0", "C11", "C12"})


class EvaluateTest(unittest.TestCase):
    def setUp(self):
        self.log = evidence.read_log(log_text(ATTACHED, PRESENTED))

    def results(self, expected, checks):
        return evidence.evaluate(self.log, expected, checks)

    def statuses(self, results):
        return {info.identifier: outcome.status for info, outcome in results}

    def test_every_rule_is_reported_in_order(self):
        results = self.results(expectation(), rules_integrity.CHECKS)
        self.assertEqual([info.identifier for info, _ in results],
                         list(evidence.RULE_IDS))
        self.assertEqual(evidence.RULE_IDS,
                         tuple(f"C{number}" for number in range(17)))

    def test_a_rule_without_a_check_is_not_evaluated(self):
        statuses = self.statuses(self.results(expectation(), rules_integrity.CHECKS))
        self.assertEqual(statuses["C0"], evidence.PASSED)
        self.assertEqual(statuses["C1"], evidence.NOT_EVALUATED)

    def test_a_required_rule_that_was_not_evaluated_fails_the_run(self):
        expected = expectation(require=["C1"])
        results = self.results(expected, rules_integrity.CHECKS)
        self.assertEqual(evidence.verdict(results, expected), evidence.FAILED)

    def test_a_required_rule_that_failed_fails_the_run(self):
        expected = expectation(require=["C1"])
        checks = dict(rules_integrity.CHECKS)
        checks["C1"] = lambda log, expected: evidence.failed("frame 3 twice", [4])
        results = self.results(expected, checks)
        self.assertEqual(evidence.verdict(results, expected), evidence.FAILED)

    def test_only_required_rules_decide_the_result(self):
        expected = expectation(require=["C1"])
        checks = dict(rules_integrity.CHECKS)
        checks["C1"] = lambda log, expected: evidence.passed()
        checks["C2"] = lambda log, expected: evidence.failed("short")
        results = self.results(expected, checks)
        self.assertEqual(self.statuses(results)["C2"], evidence.FAILED)
        self.assertEqual(evidence.verdict(results, expected), evidence.PASSED)

    def test_the_integrity_rule_always_decides(self):
        expected = expectation(require=["C12"])
        checks = {"C0": lambda log, expected: evidence.failed("lost"),
                  "C12": lambda log, expected: evidence.passed()}
        results = self.results(expected, checks)
        self.assertEqual(evidence.verdict(results, expected), evidence.FAILED)

    def test_an_unreadable_log_fails_integrity_and_evaluates_nothing(self):
        results = evidence.unreadable("line 2: not JSON")
        statuses = self.statuses(results)
        self.assertEqual(statuses.pop("C0"), evidence.FAILED)
        self.assertEqual(set(statuses.values()), {evidence.NOT_EVALUATED})
        self.assertEqual(evidence.verdict(results, expectation()), evidence.FAILED)

    def test_the_report_lists_each_rule_with_its_outcome(self):
        expected = expectation(require=["C1"])
        checks = dict(rules_integrity.CHECKS)
        checks["C1"] = lambda log, expected: evidence.failed("frame 3 twice", [4])
        found = evidence.report(self.results(expected, checks), expected)
        self.assertEqual(found["schema"], 1)
        self.assertEqual(found["result"], evidence.FAILED)
        self.assertEqual(len(found["rules"]), len(evidence.RULE_IDS))
        self.assertEqual(found["rules"][1], {
            "id": "C1", "title": "every frame once and in order",
            "required": True, "status": "failed", "message": "frame 3 twice",
            "lines": [4]})
        self.assertFalse(found["rules"][2]["required"])


class CheckToolTest(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.directory = pathlib.Path(directory.name)

    def write(self, name, text):
        path = self.directory / name
        path.write_text(text, encoding="utf-8")
        return path

    def run_tool(self, log, expected, *extra):
        output = io.StringIO()
        errors = io.StringIO()
        status = check.main(
            ["--log", str(log), "--expect", str(expected), *extra], output, errors)
        return status, output.getvalue(), errors.getvalue()

    def test_a_complete_log_passes_when_only_integrity_is_required(self):
        log = self.write("log.jsonl", log_text(ATTACHED, PRESENTED))
        expected = self.write("expect.json", '{"schema":1,"require":["C0"]}')
        status, output, errors = self.run_tool(log, expected)
        self.assertEqual(status, check.EXIT_PASSED)
        self.assertEqual(errors, "")
        lines = output.splitlines()
        self.assertEqual(lines[0], "C0 passed (required): the log is complete")
        self.assertEqual(
            lines[1], "C1 passed (optional): every frame once and in order")
        self.assertTrue(lines[7].startswith("C7 not_evaluated (optional): "))
        self.assertEqual(lines[-1], "evidence: passed")
        self.assertEqual(len(lines), len(evidence.RULE_IDS) + 1)

    def test_a_log_with_a_loss_fails_and_writes_a_report(self):
        expected = self.write("expect.json", '{"schema":1,"require":["C0"]}')
        report = self.directory / "report.json"
        status, output, _ = self.run_tool(GOLDEN, expected, "--report", str(report))
        self.assertEqual(status, check.EXIT_FAILED)
        self.assertIn("C0 failed (required): the log is complete: "
                      "the log refused 3 records [lines 31]", output)
        self.assertEqual(output.splitlines()[-1], "evidence: failed")
        found = json.loads(report.read_text(encoding="utf-8"))
        self.assertEqual(found["result"], "failed")
        self.assertEqual(found["rules"][0]["lines"], [31])

    def test_a_required_rule_without_a_check_fails(self):
        log = self.write("log.jsonl", log_text(ATTACHED, PRESENTED))
        status, output, _ = self.run_tool(log, EXPECTATION)
        self.assertEqual(status, check.EXIT_FAILED)
        self.assertIn("C7 not_evaluated (required)", output)

    def test_a_truncated_log_is_a_failed_check_not_a_usage_error(self):
        log = self.write("log.jsonl", log_text(ATTACHED) + '{"t":2,"kind":"vid')
        expected = self.write("expect.json", '{"schema":1,"require":["C0"]}')
        status, output, _ = self.run_tool(log, expected)
        self.assertEqual(status, check.EXIT_FAILED)
        self.assertIn("C0 failed (required): the log is complete: line 3: not JSON",
                      output)

    def test_a_missing_log_is_a_failed_check(self):
        expected = self.write("expect.json", '{"schema":1,"require":["C0"]}')
        status, output, _ = self.run_tool(self.directory / "absent.jsonl", expected)
        self.assertEqual(status, check.EXIT_FAILED)
        self.assertIn("the log cannot be read", output)

    def test_an_invalid_expectation_is_a_usage_error(self):
        log = self.write("log.jsonl", log_text(ATTACHED))
        expected = self.write("expect.json", '{"schema":1,"require":["C99"]}')
        status, output, errors = self.run_tool(log, expected)
        self.assertEqual(status, check.EXIT_USAGE)
        self.assertEqual(output, "")
        self.assertIn("unknown rule: C99", errors)

    def test_a_missing_expectation_or_argument_is_a_usage_error(self):
        log = self.write("log.jsonl", log_text(ATTACHED))
        status, _, errors = self.run_tool(log, self.directory / "absent.json")
        self.assertEqual(status, check.EXIT_USAGE)
        self.assertNotEqual(errors, "")
        stderr = sys.stderr
        sys.stderr = io.StringIO()
        try:
            self.assertEqual(check.main(["--log", str(log)]), check.EXIT_USAGE)
        finally:
            sys.stderr = stderr

    def test_rule_modules_are_found_by_name(self):
        self.assertEqual(
            set(check.load_checks()),
            set(evidence.RULE_IDS))

    def test_a_rule_module_cannot_check_an_unknown_rule(self):
        self.write("rules_zz_unknown_for_test.py", "CHECKS = {'C99': None}\n")
        sys.path.insert(0, str(self.directory))
        try:
            with self.assertRaises(evidence.EvidenceError) as raised:
                check.load_checks(self.directory)
        finally:
            sys.path.remove(str(self.directory))
            sys.modules.pop("rules_zz_unknown_for_test", None)
        self.assertIn("unknown rule: C99", str(raised.exception))

    def test_two_rule_modules_cannot_check_the_same_rule(self):
        self.write("rules_zz_first_for_test.py", "CHECKS = {'C1': None}\n")
        self.write("rules_zz_second_for_test.py", "CHECKS = {'C1': None}\n")
        sys.path.insert(0, str(self.directory))
        try:
            with self.assertRaises(evidence.EvidenceError) as raised:
                check.load_checks(self.directory)
        finally:
            sys.path.remove(str(self.directory))
            sys.modules.pop("rules_zz_first_for_test", None)
            sys.modules.pop("rules_zz_second_for_test", None)
        self.assertIn("a second time", str(raised.exception))


if __name__ == "__main__":
    unittest.main()
