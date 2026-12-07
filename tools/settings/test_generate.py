import json
import pathlib
import shutil
import subprocess
import tempfile
import unittest
from unittest import mock

import emitters
import generate
import model

FIXTURES = pathlib.Path(__file__).parent / "fixtures"
ROOT = pathlib.Path(__file__).resolve().parents[2]

RECORD = """schema_version = 1
release = "0.1.0"

[[settings]]
key = "{key}"
type = "{type}"
default = {default}
unit = ""
platforms = ["linux"]
audience = "integrator"
stability = "stable"
apply = "live"
since = "0.1.0"
description = "Test record."
{extra}
"""


def write_schema(directory, files):
    for name, records in files.items():
        (directory / f"{name}.toml").write_text(
            "".join(RECORD.format(**record) for record in records[:1]),
            encoding="utf-8")


class FakeEmitter(emitters.Emitter):
    name = "fake"

    def render(self, model):
        return {self.options["path"]: ",".join(s.key for s in model.settings)}


class GeneratorTest(unittest.TestCase):
    def test_committed_outputs_are_current(self):
        self.assertEqual(generate.main(["--check"]), 0)

    def test_output_is_deterministic(self):
        self.assertEqual(generate.render(), generate.render())

    def test_outputs_have_no_comments_and_fit_the_column_limit(self):
        for path, content in generate.render(["umbra"]).items():
            with self.subTest(path=path):
                self.assertNotIn("//", content.replace("://", ""))
                self.assertNotIn("/*", content)
                for line in content.splitlines():
                    self.assertTrue(len(line) <= 80 or line.lstrip().startswith(
                        ('"', ".")), line)

    def test_settings_are_sorted_for_binary_search(self):
        built = model.build(generate.ROOT / "settings/schema")
        keys = [setting.key for setting in built.settings]
        self.assertEqual(keys, sorted(keys))
        self.assertEqual([alias for alias, _ in built.aliases],
                         sorted(alias for alias, _ in built.aliases))

    def test_cpp_emits_typed_keys_for_every_type(self):
        outputs = generate.render(["test_all_types"])
        header = next(content for path, content in outputs.items()
                      if path.endswith("_keys.h"))
        for declaration in (
                "Key<bool> kTestEnabled", "Key<std::int64_t> kTestCount",
                "Key<double> kTestRatioPercent", "Key<TestMode> kTestMode",
                "Key<std::string> kTestLabel",
                "Key<std::vector<std::string>> kTestTags",
                "Key<absl::Duration> kTestTimeoutMs",
                "Key<std::uint64_t> kTestCapacityBytes"):
            self.assertIn(declaration, header)

    def test_alias_and_deprecation_reach_the_registry(self):
        source = next(content for path, content in
                      generate.render(["test_all_types"]).items()
                      if path.endswith(".cc"))
        self.assertIn('.name = "test.old_timeout_ms"', source)
        self.assertIn(".deprecated = true", source)

    def render_web(self, root=None):
        emitter = emitters.EMITTERS["typescript"](
            {"directory": "out", "platform": "web"})
        return emitter.render(model.build(root or ROOT / "settings/schema"))

    def test_typescript_output_covers_exactly_the_web_settings(self):
        outputs = self.render_web()
        schema = model.build(ROOT / "settings/schema")
        web = schema.platforms.index("web")
        expected = {s.key: s for s in schema.settings if web in s.platforms}
        declarations = outputs["out/settings.d.mts"]
        runtime = outputs["out/settings.mjs"]
        for key, setting in expected.items():
            self.assertIn(f'  "{key}": ', declarations)
            self.assertIn(f'  "{key}": "{setting.type}"', runtime)
        interface = declarations.split("}")[0]
        self.assertEqual(interface.count('": '), len(expected))
        for setting in schema.settings:
            if setting.key not in expected:
                self.assertNotIn(f'"{setting.key}"', declarations)

    def test_typescript_types_follow_the_setting_types(self):
        declarations = self.render_web()["out/settings.d.mts"]
        self.assertIn('"abr.enabled": boolean;', declarations)
        self.assertIn('"abr.max_height": number;', declarations)
        self.assertIn('"network.cmcd.mode": "header" | "query";',
                      declarations)
        self.assertIn('"tracks.audio.preferred_languages": '
                      "readonly string[];", declarations)

    def test_typescript_output_is_deterministic_and_comment_free(self):
        first = self.render_web()
        self.assertEqual(first, self.render_web())
        for content in first.values():
            self.assertNotIn("//", content)
            self.assertNotIn("/*", content)

    def test_typescript_rejects_an_unknown_platform(self):
        emitter = emitters.EMITTERS["typescript"](
            {"directory": "out", "platform": "nowhere"})
        with self.assertRaisesRegex(emitters.EmitError, "unknown platform"):
            emitter.render(model.build(ROOT / "settings/schema"))

    def render_panel_fixture(self):
        emitter = emitters.EMITTERS["typescript"](
            {"directory": "out", "platform": "web"})
        return emitter.render(model.build(FIXTURES / "panel"))

    def panel_descriptors(self, outputs):
        text = outputs["out/settings_panel.mjs"]
        prefix = "export const settingsPanelDescriptors = "
        self.assertTrue(text.startswith(prefix))
        return {entry["key"]: entry
                for entry in json.loads(text[len(prefix):].rstrip().rstrip(";"))}

    def test_panel_contains_a_fixture_key_with_the_right_control_and_range(self):
        descriptors = self.panel_descriptors(self.render_panel_fixture())
        controls = {key: entry["control"] for key, entry in descriptors.items()}
        self.assertEqual(controls, {
            "panel.fixture_enabled": "switch",
            "panel.fixture_level": "slider",
            "panel.fixture_timeout_ms": "number",
            "panel.fixture_mode": "select",
            "panel.fixture_tint": "colour",
            "panel.fixture_names": "list",
            "panel.fixture_ratio": "slider"})
        level = descriptors["panel.fixture_level"]
        self.assertEqual((level["minimum"], level["maximum"]), (1, 9))
        self.assertEqual(level["rangeMessage"],
                         "panel.fixture_level must be between 1 and 9.")
        timeout = descriptors["panel.fixture_timeout_ms"]
        self.assertEqual((timeout["minimum"], timeout["maximum"], timeout["unit"]),
                         (10, 60000, "ms"))
        self.assertEqual(timeout["rangeMessage"],
                         "panel.fixture_timeout_ms must be between 10 and 60000 ms.")
        self.assertEqual(descriptors["panel.fixture_mode"]["values"], [
            {"value": "fast", "description": "Fast mode."},
            {"value": "slow", "description": "Slow mode."}])
        self.assertEqual(descriptors["panel.fixture_ratio"]["rangeMessage"],
                         "panel.fixture_ratio must be between 0.0 and 1.0.")

    def test_panel_carries_defaults_and_apply_modes_from_the_schema(self):
        descriptors = self.panel_descriptors(self.render_panel_fixture())
        self.assertEqual(descriptors["panel.fixture_enabled"]["default"], True)
        self.assertEqual(descriptors["panel.fixture_tint"]["default"], "#102030")
        self.assertEqual(descriptors["panel.fixture_names"]["default"], ["a"])
        self.assertEqual(
            {key: entry["apply"] for key, entry in descriptors.items()},
            {"panel.fixture_enabled": "live",
             "panel.fixture_level": "live",
             "panel.fixture_timeout_ms": "next_load",
             "panel.fixture_mode": "restart",
             "panel.fixture_tint": "live",
             "panel.fixture_names": "live",
             "panel.fixture_ratio": "live"})
        self.assertTrue(all(entry["group"] == "panel"
                            for entry in descriptors.values()))

    def test_panel_omits_keys_that_are_not_available_on_web(self):
        outputs = self.render_panel_fixture()
        self.assertNotIn("panel.fixture_native_ms",
                         outputs["out/settings_panel.mjs"])
        self.assertNotIn("panel.fixture_native_ms",
                         outputs["out/settings_panel.d.mts"])

    def test_panel_clamps_unsafe_integer_bounds_but_keeps_the_message(self):
        descriptors = self.panel_descriptors(self.render_web())
        entry = descriptors["abr.rendition_exclusion_ms"]
        self.assertEqual(entry["maximum"], 9007199254740991)
        self.assertIn("9223372036854775807", entry["rangeMessage"])
        self.assertEqual(entry["control"], "number")

    def test_panel_output_is_deterministic_and_comment_free(self):
        first = self.render_web()
        self.assertEqual(first, self.render_web())
        for path in ("out/settings_panel.mjs", "out/settings_panel.d.mts"):
            self.assertNotIn("//", first[path])
            self.assertNotIn("/*", first[path])

    def test_panel_is_a_new_output_of_the_web_profile(self):
        outputs = generate.render(["web"])
        self.assertIn("web/generated/settings_panel.mjs", outputs)
        self.assertIn("web/generated/settings_panel.d.mts", outputs)

    @unittest.skipUnless(shutil.which("node"), "node is not installed")
    def test_fixture_key_is_validated_by_the_generated_panel_in_node(self):
        outputs = self.render_panel_fixture()
        with tempfile.TemporaryDirectory() as directory:
            root = pathlib.Path(directory)
            (root / "generated").mkdir()
            (root / "generated" / "settings_panel.mjs").write_text(
                outputs["out/settings_panel.mjs"], encoding="utf-8")
            shutil.copy(ROOT / "web/settings_panel.mjs",
                        root / "settings_panel.mjs")
            script = (
                "import { SettingsModel } from './settings_panel.mjs';"
                "const model = new SettingsModel();"
                "const bad = await model.set('panel.fixture_level', 10);"
                "const good = await model.set('panel.fixture_level', 9);"
                "console.log(JSON.stringify([model.descriptors.length, bad, good,"
                " model.get('panel.fixture_level')]));")
            result = subprocess.run(
                ["node", "--input-type=module", "-e", script],
                cwd=root, capture_output=True, text=True, check=False)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(json.loads(result.stdout), [
            7,
            {"ok": False,
             "message": "panel.fixture_level must be between 1 and 9."},
            {"ok": True, "value": 9},
            9])

    def render_reference_fixture(self):
        emitter = emitters.EMITTERS["markdown"](
            {"directory": "out", "index_name": "index.json",
             "route": "reference/settings"})
        return emitter.render(model.build(FIXTURES / "reference"))

    def test_reference_matches_golden_output(self):
        golden = FIXTURES / "reference_golden"
        outputs = self.render_reference_fixture()
        self.assertEqual(
            sorted(path.removeprefix("out/") + ".golden" for path in outputs),
            sorted(path.name for path in golden.iterdir()))
        for path, content in outputs.items():
            name = path.removeprefix("out/")
            with self.subTest(path=name):
                self.assertEqual(
                    (golden / (name + ".golden")).read_text(encoding="utf-8"),
                    content)

    def test_reference_lists_every_key_once_and_keeps_alias_anchors(self):
        outputs = self.render_reference_fixture()
        pages = "".join(content for path, content in outputs.items()
                        if path.endswith(".md"))
        for key in ("gadget.timeout_ms", "gadget.mode", "gadget.limit",
                    "gadget.legacy_limit", "widget.enabled"):
            self.assertEqual(pages.count(f'<a id="{key}"></a>'), 1)
        self.assertIn('<a id="gadget.request_timeout_ms"></a>', pages)
        self.assertIn("](gadget.md#gadget.limit) instead.", pages)
        index = json.loads(outputs["out/index.json"])
        self.assertEqual(index["aliases"]["gadget.request_timeout_ms"]["url"],
                         index["settings"]["gadget.timeout_ms"]["url"])

    def test_reference_output_is_visibly_marked_generated(self):
        for path, content in self.render_reference_fixture().items():
            if path.endswith(".md"):
                self.assertNotIn("<!--", content)
                self.assertIn("Generated file. Do not edit.", content)

    def test_emitters_are_pluggable(self):
        profiles = {"fake": {"schema": "tools/settings/fixtures/valid",
                             "emitter": "fake",
                             "options": {"path": "out/fake.txt"}}}
        with mock.patch.dict(emitters.EMITTERS, {"fake": FakeEmitter}), \
                mock.patch.dict(generate.PROFILES, profiles):
            outputs = generate.render(["fake"])
        self.assertEqual(list(outputs), ["out/fake.txt"])
        self.assertIn("test.count", outputs["out/fake.txt"])

    def test_colliding_output_paths_are_rejected(self):
        profiles = {"one": {"schema": "tools/settings/fixtures/valid",
                            "emitter": "fake", "options": {"path": "same"}},
                    "two": {"schema": "tools/settings/fixtures/valid",
                            "emitter": "fake", "options": {"path": "same"}}}
        with mock.patch.dict(emitters.EMITTERS, {"fake": FakeEmitter}), \
                mock.patch.dict(generate.PROFILES, profiles):
            with self.assertRaises(emitters.EmitError):
                generate.render(["one", "two"])

    def build_cpp(self, files):
        with tempfile.TemporaryDirectory() as directory:
            root = pathlib.Path(directory)
            write_schema(root, files)
            emitter = emitters.EMITTERS["cpp"](
                generate.PROFILES["umbra"]["options"])
            return emitter.render(model.build(root))

    def test_identifier_collisions_are_rejected(self):
        files = {
            "a": [dict(key="a.b_c", type="boolean", default="true", extra="")],
            "a_b": [dict(key="a_b.c", type="boolean", default="true",
                         extra="")],
        }
        with self.assertRaisesRegex(emitters.EmitError, "map to kABC"):
            self.build_cpp(files)

    def enum_record(self, values):
        entries = ", ".join(f'{{ value = "{value}", description = "Doc." }}'
                            for value in values)
        return dict(key="a.mode", type="enum", default=f'"{values[0]}"',
                    extra=f"values = [{entries}]")

    def test_enum_value_collisions_and_bad_identifiers_are_rejected(self):
        with self.assertRaisesRegex(emitters.EmitError, "map to kAB"):
            self.build_cpp({"a": [self.enum_record(["a-b", "a_b"])]})
        with self.assertRaisesRegex(emitters.EmitError, "identifier"):
            self.build_cpp({"a": [self.enum_record(["a b"])]})
        outputs = self.build_cpp({"a": [self.enum_record(["fast-path", "x"])]})
        self.assertIn("kFastPath,", "".join(outputs.values()))

    def test_invalid_schema_is_reported_not_emitted(self):
        with tempfile.TemporaryDirectory() as directory:
            (pathlib.Path(directory) / "a.toml").write_text("not toml [")
            with self.assertRaises(Exception):
                model.build(directory)


if __name__ == "__main__":
    unittest.main()
