import json
import pathlib
import re
import shlex
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[3]
GUIDE = ROOT / "docs/guides/designing-a-theme.md"
EXAMPLES = "test/fixtures/theme_design"
FENCE = re.compile(r"^```(\w+)(?:[ \t]+title=\"([^\"]+)\")?\n(.*?)^```$",
                   re.MULTILINE | re.DOTALL)

STEPS = {
    "identity.json": ("merge", "dusk"),
    "accent.tokens.json": ("copy", "dusk/tokens/accent.tokens.json"),
    "accent.json": ("merge", "dusk"),
    "layout.json": ("merge", "dusk"),
    "play.svg": ("copy", "dusk/icons/play.svg"),
    "accent-amber.tokens.json":
        ("copy", "dusk/tokens/accent-amber.tokens.json"),
    "option.json": ("merge", "dusk"),
    "fill.json": ("merge", "dusk"),
    "faint-time.tokens.json":
        ("copy", "dusk-faint/tokens/faint-time.tokens.json"),
    "faint.json": ("merge", "dusk-faint"),
}
REJECTED = {"dusk-faint": "theme.contrast.error"}
CMAKE_DEFINITIONS = {"LUX_BUILD_TESTS", "LUX_THEMES"}
SDK_SAMPLES = ("c", "js", "kotlin", "swift")
tool = None


def blocks():
    return FENCE.findall(GUIDE.read_text(encoding="utf-8"))


def merge(target, changes):
    for key, value in changes.items():
        if isinstance(value, dict) and isinstance(target.get(key), dict):
            merge(target[key], value)
        else:
            target[key] = value


def preset_names(kind):
    presets = json.loads(
        (ROOT / "CMakePresets.json").read_text(encoding="utf-8"))
    return {preset["name"] for preset in presets[kind]
            if not preset.get("hidden")}


def merge_manifest(folder, changes):
    path = folder / "theme.json"
    manifest = json.loads(path.read_text(encoding="utf-8"))
    merge(manifest, changes)
    path.write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")


class ThemeDesignGuideTest(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.work = pathlib.Path(directory.name)
        shutil.copytree(ROOT / "themes/classic", self.work / "themes/classic")

    def lux_theme(self, *arguments):
        return subprocess.run([tool, *arguments], cwd=self.work,
                              capture_output=True, text=True, check=False)

    def run_command(self, command):
        words = shlex.split(command)
        if words[:2] == ["cp", "-R"]:
            shutil.copytree(self.work / words[2], self.work / words[3])
            return
        if words[0] == "cmake":
            self.run_cmake(words[1:])
            return
        self.assertEqual(words[0], "lux-theme", command)
        result = self.lux_theme(*words[1:])
        rule = REJECTED.get(words[-1])
        if rule:
            self.assertEqual(result.returncode, 1, result.stderr)
            self.assertIn(f"error [{rule}]", result.stderr)
            return
        self.assertEqual(result.returncode, 0, f"{command}\n{result.stderr}")
        self.assertNotIn("error [", result.stderr)
        if "--json" in words:
            self.assertTrue(json.loads(result.stdout)["ok"])
        if words[1] == "pack":
            self.assertRegex(result.stdout, r"sha256:[0-9a-f]{64}")
        if words[1] == "compile":
            self.assertTrue(
                (self.work / words[words.index("-o") + 1]).is_file())

    def run_cmake(self, words):
        if words[0] == "--build":
            self.assertEqual(words[1], "--preset")
            self.assertIn(words[2], preset_names("buildPresets"))
            return
        self.assertEqual(words[0], "--preset")
        self.assertIn(words[1], preset_names("configurePresets"))
        definitions = dict(word.removeprefix("-D").split("=", 1)
                           for word in words[2:])
        self.assertLessEqual(set(definitions), CMAKE_DEFINITIONS)
        self.embed(definitions["LUX_THEMES"].split(";"))

    def embed(self, folders):
        identifiers = []
        for position, folder in enumerate(folders):
            official = ROOT / f"{folder}.luxc"
            if folder.startswith("themes/"):
                self.assertTrue(official.is_file(), folder)
                manifest = ROOT / folder / "theme.json"
            else:
                result = self.lux_theme(
                    "compile", "-o", f"embedded-{position}.luxc", folder)
                self.assertEqual(result.returncode, 0, result.stderr)
                manifest = self.work / folder / "theme.json"
            identifiers.append(
                json.loads(manifest.read_text(encoding="utf-8"))["id"])
        self.assertEqual(len(set(identifiers)), len(identifiers))
        self.assertEqual(identifiers[0], "com.example.theme.dusk")
        self.embedded = identifiers

    def apply(self, name):
        action, place = STEPS[name]
        source = ROOT / EXAMPLES / name
        if action == "copy":
            shutil.copyfile(source, self.work / place)
        else:
            merge_manifest(self.work / place,
                           json.loads(source.read_text(encoding="utf-8")))

    def follow_guide(self):
        applied = []
        commands = 0
        for language, title, body in blocks():
            if language in SDK_SAMPLES:
                continue
            if title:
                path = pathlib.PurePosixPath(title)
                self.assertEqual(str(path.parent), EXAMPLES)
                self.apply(path.name)
                applied.append(path.name)
            else:
                self.assertEqual(language, "sh")
                for command in body.splitlines():
                    self.run_command(command)
                    commands += 1
        return applied, commands

    def test_every_command_and_snippet_works_in_order(self):
        applied, commands = self.follow_guide()
        self.assertEqual(sorted(applied), sorted(STEPS))
        self.assertEqual(
            sorted(path.name for path in (ROOT / EXAMPLES).iterdir()),
            sorted(STEPS))
        self.assertGreater(commands, 0)
        self.assertEqual(self.embedded,
                         ["com.example.theme.dusk", "cat.lux.theme.classic"])
        bundle = (self.work / "dusk.lux").read_text(encoding="utf-8")
        for expected in ("com.example.theme.dusk", "one_row",
                         "tokens/accent-amber.tokens.json"):
            self.assertIn(expected, bundle)

    def test_only_compiling_checks_every_option_value_for_contrast(self):
        self.follow_guide()
        theme = self.work / "dusk"
        shutil.copyfile(ROOT / EXAMPLES / "faint-time.tokens.json",
                        theme / "tokens/accent-amber.tokens.json")
        self.assertEqual(self.lux_theme("check", "dusk").returncode, 0)
        result = self.lux_theme("compile", "-o", "faint.luxc", "dusk")
        self.assertEqual(result.returncode, 1)
        self.assertIn("error [theme.contrast.error]", result.stderr)
        self.assertIn("options [accent=amber]", result.stderr)
        self.assertFalse((self.work / "faint.luxc").exists())


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit("usage: theme_design_guide_test.py <lux-theme>")
    tool = str(pathlib.Path(sys.argv.pop()).resolve())
    unittest.main()
