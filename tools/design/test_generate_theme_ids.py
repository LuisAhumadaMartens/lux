import contextlib
import io
import json
import re
import shutil
import tempfile
import unittest
from pathlib import Path

import generate_theme_ids as ids


class ThemeIdentifierTest(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.root = Path(directory.name)
        (self.root / "design/contract").mkdir(parents=True)
        shutil.copy(ids.ROOT / ids.CONTRACT, self.root / ids.CONTRACT)
        self.contract = json.loads((ids.ROOT / ids.CONTRACT).read_text(encoding="utf-8"))

    def run_main(self, *arguments):
        errors = io.StringIO()
        with contextlib.redirect_stderr(errors):
            status = ids.main(["--root", str(self.root), *arguments])
        return status, errors.getvalue()

    def test_committed_outputs_match_the_contract(self):
        status, message = self.run_main("--root", str(ids.ROOT), "--check")
        self.assertEqual((status, message), (0, ""))

    def test_every_contract_name_is_an_identifier_in_every_language(self):
        outputs = ids.render(ids.ROOT)
        names = (
            list(self.contract["tokens"]["semantic"]) + list(self.contract["tokens"]["component"])
            + self.contract["icons"]["replaceable"] + self.contract["icons"]["route"]
            + self.contract["controls"]["placeable"] + self.contract["controls"]["unplaceable"])
        self.assertEqual(len(names), 75 + 20 + 10)
        for path in (ids.TS_PATH, ids.SWIFT_PATH, ids.KOTLIN_PATH, ids.CPP_PATH):
            for name in names:
                with self.subTest(path=path, name=name):
                    self.assertIn(f'"{name}"', outputs[path])

    def test_outputs_carry_names_and_types_and_no_values(self):
        outputs = ids.render(ids.ROOT)
        for path, text in outputs.items():
            with self.subTest(path=path):
                self.assertNotRegex(text, r"#[0-9a-fA-F]{3,8}\b")
                self.assertNotRegex(text, r"\b(?:oklch|rgba?|srgb|display-p3)\(")
                self.assertNotRegex(text, r"\d+(?:\.\d+)?\s*(?:px|rem|ms)\b")
                self.assertNotRegex(text, r"\bcolorSpace\b|\bcomponents\b")
        for path in (ids.TS_PATH, ids.SWIFT_PATH, ids.KOTLIN_PATH, ids.CPP_PATH):
            literals = re.findall(r'"([^"]*)"', outputs[path])
            for literal in literals:
                self.assertRegex(literal, r"^[a-z][A-Za-z0-9_.]*$", path)

    def test_the_reference_leaves_the_namespace_to_the_token_reference(self):
        reference = ids.render(ids.ROOT)[ids.REFERENCE_PATH]
        self.assertNotIn("\\namespace", reference)

    def test_underscores_inside_a_segment_keep_names_distinct(self):
        self.assertEqual(ids.pascal("player.ad.band.background"), "PlayerAdBandBackground")
        self.assertEqual(ids.pascal("player.ad_band.background"), "PlayerAd_bandBackground")
        self.assertEqual(ids.camel("layer.video_surface"), "layerVideo_surface")

    def test_a_name_collision_fails_the_generator(self):
        self.contract["tokens"]["component"]["player.ad.band.background"] = "color"
        self.contract["tokens"]["component"]["player.adBand.background"] = "color"
        self.contract["tokenMetadata"]["player.adBand.background"] = {"description": "x"}
        (self.root / ids.CONTRACT).write_text(json.dumps(self.contract), encoding="utf-8")
        with self.assertRaisesRegex(ValueError, "map to the same name"):
            ids.render(self.root)

    def test_a_token_type_without_an_identifier_type_fails(self):
        self.contract["tokens"]["semantic"]["color.accent.played"] = "gradient"
        (self.root / ids.CONTRACT).write_text(json.dumps(self.contract), encoding="utf-8")
        with self.assertRaisesRegex(ValueError, "gradient"):
            ids.render(self.root)

    def test_check_detects_missing_stale_and_edited_outputs(self):
        self.assertEqual(self.run_main()[0], 0)
        self.assertEqual(self.run_main("--check"), (0, ""))
        edited = self.root / ids.TS_PATH
        edited.write_text(edited.read_text(encoding="utf-8") + "\n", encoding="utf-8")
        (self.root / ids.KOTLIN_PATH).unlink()
        status, message = self.run_main("--check")
        self.assertEqual(status, 1)
        self.assertIn(ids.TS_PATH, message)
        self.assertIn(ids.KOTLIN_PATH, message)
        self.assertIn(ids.COMMAND, message)


if __name__ == "__main__":
    unittest.main()
