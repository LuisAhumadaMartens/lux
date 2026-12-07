import unittest
from unittest import mock

import swift_coverage
from swift_coverage import EVENT_TYPES, PLAYER_BINDINGS, report


class SwiftCoverageTest(unittest.TestCase):
    def test_report_lists_each_player_declaration(self):
        output = report()
        for declaration in PLAYER_BINDINGS:
            self.assertIn(f"`Player::{declaration}`", output)

    def test_report_lists_every_cpp_event(self):
        output = report()
        for event in EVENT_TYPES:
            self.assertIn(f"`{event}`", output)

    def test_report_records_settings_and_registration_status(self):
        output = report()
        self.assertIn("lux_settings_get", output)
        self.assertIn("Penumbra registration is excluded", output)

    def test_declarations_include_pointer_and_reference_return_types(self):
        header = mock.Mock()
        header.read_text.return_value = """
 public:
    const std::string& source() const;
    TextTrackList& tracks();
    const Widget * item() const;
    [[nodiscard]] std::vector<Widget*> widgets() const;
    const char* data() const;
    Widget** slots() const;
    Widget&& movable();
 private:
    Widget& hidden();
"""
        with mock.patch.object(swift_coverage, "PLAYER_HEADER", header):
            self.assertEqual(swift_coverage.declarations(header),
                             {"source", "tracks", "item", "widgets",
                              "data", "slots", "movable"})

    def test_report_rejects_stale_player_classifications(self):
        declarations = swift_coverage.declarations(swift_coverage.PLAYER_HEADER)
        with mock.patch.object(swift_coverage, "declarations",
                               return_value=declarations - {"Pause"}):
            with self.assertRaisesRegex(RuntimeError, "Stale Player.*Pause"):
                report()


if __name__ == "__main__":
    unittest.main()
