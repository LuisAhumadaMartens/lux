from pathlib import Path
import re
import tempfile
import unittest

import generate

HEADER = (generate.ROOT / generate.HEADER).read_text()
EVENTS = (generate.ROOT / generate.EVENTS).read_text()
DEVIATION_SOURCE = """version = 1
[[row]]
name = "ended"
kind = "attribute"
cpp = ["ended"]
status = "implemented"
since = "M1"
stability = "stable"
tests = ["WptExample.Ended"]
deviations = ["WptExample.DISABLED_Loop: example deviation (#123)"]
"""


def write(directory, text):
    path = Path(directory) / "rows.toml"
    path.write_text(text)
    return path


class GeneratorTest(unittest.TestCase):
    def setUp(self):
        self.source = (generate.ROOT / generate.SOURCE).read_text()
        self.tests = generate.known_tests(generate.ROOT / generate.TEST_ROOT)

    def rows(self, text):
        with tempfile.TemporaryDirectory() as directory:
            return generate.load(write(directory, text))

    def test_committed_table_is_consistent_and_current(self):
        rows = self.rows(self.source)
        self.assertEqual(
            generate.verify(rows, HEADER, self.tests, EVENTS), [])
        page = (generate.ROOT / generate.OUTPUT).read_text()
        self.assertEqual(page, generate.render(rows))

    def test_every_public_member_has_a_row(self):
        rows = self.rows(self.source)
        trimmed = [row for row in rows if "Play" not in row.get("cpp", [])]
        errors = generate.verify(trimmed, HEADER, self.tests)
        self.assertEqual(errors, ["public member Play has no conformance row"])

    def test_an_event_type_without_a_row_fails(self):
        rows = self.rows(self.source)
        events = EVENTS + '  static constexpr std::string_view kName = "fresh";'
        errors = generate.verify(rows, HEADER, self.tests, events)
        self.assertEqual(errors, ["event fresh has no conformance row"])

    def test_every_html_event_is_implemented_and_tested(self):
        rows = self.rows(self.source)
        events = [row for row in rows if row["kind"] == "event"]
        self.assertEqual(len(events), 26)
        for row in events:
            self.assertEqual(row["status"], "implemented", row["name"])
            self.assertTrue(row["tests"], row["name"])

    def test_a_member_without_a_row_fails(self):
        rows = self.rows(self.source)
        header = HEADER.replace(
            "  void Pause();", "  void Pause();\n  void Rewind();")
        errors = generate.verify(rows, header, self.tests)
        self.assertEqual(errors, ["public member Rewind has no conformance row"])

    def test_a_row_for_a_missing_member_fails(self):
        rows = self.rows(self.source.replace('cpp = ["Pause"]',
                                             'cpp = ["Stop"]'))
        errors = generate.verify(rows, HEADER, self.tests)
        self.assertIn("public member Pause has no conformance row", errors)
        self.assertIn("row names Stop, which is not a public member", errors)

    def test_an_implemented_row_needs_an_existing_test(self):
        rows = self.rows(self.source.replace(
            "PlayerTest.PauseAbortsAPendingPlay", "PlayerTest.Missing", 1))
        errors = generate.verify(rows, HEADER, self.tests)
        self.assertTrue(any("PlayerTest.Missing" in error for error in errors))

    def test_an_implemented_row_without_tests_is_rejected(self):
        text = re.sub(r"(?s)(name = \"src\".*?)tests = \[.*?\]\n",
                      r"\1tests = []\n", self.source, count=1)
        with self.assertRaises(ValueError):
            self.rows(text)

    def test_a_deviation_must_name_an_existing_test_and_an_issue(self):
        rows = self.rows(DEVIATION_SOURCE)
        header = "class Player { public: bool ended() const; };"
        tests = {"WptExample.Ended"}
        self.assertEqual(generate.verify(rows, header, tests), [
            "ended: deviation test WptExample.DISABLED_Loop does not exist"])
        tests.add("WptExample.DISABLED_Loop")
        self.assertEqual(generate.verify(rows, header, tests), [])
        for invalid in (DEVIATION_SOURCE.replace("(#123)", ""),
                        DEVIATION_SOURCE.replace("(#123)", "(123)")):
            with self.assertRaises(ValueError):
                self.rows(invalid)

    def test_an_absent_row_has_no_deviation(self):
        text = self.source.replace(
            'name = "currentSrc"\nkind = "attribute"\nstatus = "absent"',
            'name = "currentSrc"\nkind = "attribute"\nstatus = "absent"\n'
            'deviations = ["A.B: x (#1)"]', 1)
        with self.assertRaises(ValueError):
            self.rows(text)

    def test_the_page_states_coverage_and_links_deviations(self):
        page = generate.render(self.rows(DEVIATION_SOURCE))
        self.assertIn("## Conformance coverage", page)
        self.assertIn("Known deviation:", page)
        self.assertIn("/issues/123)", page)

    def test_every_implemented_member_has_a_conformance_test_but_known_gaps(
            self):
        figures = generate.coverage(self.rows(self.source))
        for covered, total, _ in figures.values():
            self.assertGreaterEqual(covered, total - 2)

    def test_cpp_names_must_map_to_the_html_name(self):
        rows = self.rows(self.source.replace('cpp = ["network_state"]',
                                             'cpp = ["networkstate"]'))
        errors = generate.verify(rows, HEADER.replace(
            "network_state()", "networkstate()"), self.tests)
        self.assertTrue(any("do not map" in error for error in errors))

    def test_rejects_invalid_sources(self):
        for invalid in (
            self.source.replace('stability = "stable"', 'stability = "x"', 1),
            self.source.replace('status = "implemented"', 'status = "todo"', 1),
            self.source.replace('kind = "attribute"', 'kind = "field"', 1),
            self.source + "\n[[row]]\nname = \"src\"\nkind = \"attribute\"\n"
            "status = \"absent\"\n",
            self.source + "\n[[row]]\nname = \"x\"\nkind = \"method\"\n"
            "status = \"absent\"\ncpp = [\"Load\"]\n",
            self.source + "\n[[row]]\nunknown = 1\n",
            self.source.replace("version = 1", "version = 2", 1),
        ):
            with self.subTest(invalid=invalid[:80]):
                with self.assertRaises(ValueError):
                    self.rows(invalid)

    def test_binding_names_follow_the_mechanical_rule(self):
        self.assertEqual(generate.binding_name("Play"), "play")
        self.assertEqual(generate.binding_name("current_time"), "currentTime")
        self.assertEqual(generate.binding_name("set_current_time"),
                         "currentTime")
        self.assertEqual(generate.binding_name("FastSeek"), "fastSeek")


if __name__ == "__main__":
    unittest.main()
