import json
import pathlib
import re
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
GUIDE = ROOT / "docs/guides/designing-a-theme.md"
CONTRACT = ROOT / "design/contract/contract.json"
SDK_SAMPLES = [
    ("c", "test/c_api/theme_guide_sample.c"),
    ("js", "web/samples/theme_guide_sample.mjs"),
    ("swift", "tools/apple/swiftpm-consumer/Tests/LuxConsumerTests/"
              "ThemeGuideSample.swift"),
    ("kotlin", "antumbra/android/core/src/test/kotlin/com/example/themes/"
               "ThemeGuideSample.kt"),
]


def names(text):
    return re.findall(r"`([^`]+)`", text)


def section(text, heading):
    match = re.search(rf"^##+ {re.escape(heading)}\n(.*?)(?=^##+ |\Z)", text,
                      re.MULTILINE | re.DOTALL)
    return match[1]


def rows(text):
    table = [line for line in text.splitlines() if line.startswith("|")]
    return [[cell.strip() for cell in line.strip("|").split("|")]
            for line in table[2:]]


def number(value):
    return f"{value:g}"


class ThemeDesignGuideTest(unittest.TestCase):
    def setUp(self):
        self.guide = GUIDE.read_text(encoding="utf-8")
        self.contract = json.loads(CONTRACT.read_text(encoding="utf-8"))

    def test_sdk_samples_are_the_files_the_test_suites_build(self):
        quoted = re.findall(
            r'^```(c|js|kotlin|swift)(?: title="([^"]+)")?\n(.*?)^```$',
            self.guide, re.MULTILINE | re.DOTALL)
        self.assertEqual([(language, path) for language, path, _ in quoted],
                         SDK_SAMPLES)
        for _, path, body in quoted:
            with self.subTest(path=path):
                self.assertEqual(
                    body, (ROOT / path).read_text(encoding="utf-8"))

    def test_layout_table_lists_the_contract_vocabulary(self):
        table = {row[0]: names(row[1]) for row in
                 rows(section(self.guide, "Change the layout"))}
        layout = self.contract["layout"]
        self.assertEqual(table, {
            "Classes": layout["classes"],
            "Regions": layout["regions"],
            "Items": layout["items"],
            "Slots": layout["slots"],
            "Controls a slot can list":
                self.contract["controls"]["placeable"],
        })

    def test_layout_limits_match_the_contract(self):
        limits = self.contract["layout"]["limits"]
        text = " ".join(section(self.guide, "Change the layout").split())
        self.assertIn(
            f"at most {limits['rows']} rows per region and "
            f"{limits['itemsPerRow']} items per row, and a theme has at most "
            f"{limits['layouts']} layouts", text)

    def test_icon_list_is_the_replaceable_set(self):
        listed = re.search(r"You can replace these:\n\n(.*?)\n\n", self.guide,
                           re.DOTALL)[1]
        self.assertEqual(sorted(names(listed)),
                         sorted(self.contract["icons"]["replaceable"]))

    def test_filter_table_lists_every_operation_and_range(self):
        documented = {}
        for operations, parameters in rows(section(self.guide, "Filters")):
            for operation in names(operations):
                documented[operation] = parameters
        contract = self.contract["filters"]["operations"]
        self.assertEqual(set(documented), set(contract))
        for operation, rule in contract.items():
            for name, bounds in rule["parameters"].items():
                with self.subTest(operation=operation, parameter=name):
                    self.assertIn(f"`{name}`", documented[operation])
                    if "minimum" in bounds:
                        self.assertIn(
                            f"{number(bounds['minimum'])} to "
                            f"{number(bounds['maximum'])}",
                            documented[operation])


if __name__ == "__main__":
    unittest.main()
