import contextlib
import io
from pathlib import Path
import re
import tempfile
import textwrap
import unittest

import kotlin_reference as reference

ABI_SCHEMA = """
[[enums]]
name = "LuxStatus"
c_prefix = "LUX_STATUS_"
values = [{ name = "Ok", c_name = "OK", value = 0 }]

[event_struct]
fields = [{ kotlin_name = "sequence", summary = "The order of the event." }]

[[events]]
name = "Play"
summary = "Playback was asked for."
"""
SETTINGS = """
[[settings]]
key = "audio.mode"
description = "How audio is mixed [see ADR-1]."
"""
ERRORS = """
[[error]]
code = 1001
name = "NetworkTimeout"
description = "Network request timed out"
"""
ABI_SOURCE = """package cat.lux

public enum class LuxStatus(public val value: Int) {
  Ok(0),
}
"""
SETTINGS_SOURCE = """package cat.lux.settings

public enum class AudioMode(override val value: String) : LuxSettingValue {
  Stereo("stereo"),
}

public object LuxSettings {
  @JvmField
  public val AUDIO_MODE: LuxSettingKey<AudioMode> = enumSetting("audio.mode", AudioMode.entries)
}
"""
ERROR_SOURCE = """package cat.lux

public enum class ErrorCode(public val code: Int) {
  NetworkTimeout(1001),
}
"""
PLAYER_SOURCE = """package cat.lux.core

public class Player {
    public fun play() {}
}
"""
SIDECAR = """# Title

## `core.Player`

A player.

## `core.Player.play`

Starts playback.
"""


def keys(source, package="cat.lux.core"):
    return [item.key for item in reference.declarations(f"package {package}\n\n{textwrap.dedent(source)}")]


class DeclarationTest(unittest.TestCase):
    def test_members_are_public_unless_they_say_otherwise(self):
        self.assertEqual(keys("""
            public class Player internal constructor(private val handle: Long) : AutoCloseable {
                public var volume: Double
                    get() = 1.0
                    set(value) {}
                internal var ui: Int = 0
                private val queue = mutableListOf<Int>()
                override fun close() {}
                private companion object {
                    private const val LIMIT = 1
                }
            }
            internal class Hidden {
                fun visible() {}
            }
        """), ["core.Player", "core.Player.volume", "core.Player.close"])

    def test_constructor_properties_are_declarations(self):
        self.assertEqual(keys("""
            public data class Cue(
                val start: Double,
                val classes: Map<String, Int> = emptyMap(),
                private val secret: Int = 0,
                plain: Int = 0,
            )
            public data class Contexts
                @JvmOverloads
                constructor(
                    val scheme: Int = 0,
                )
        """), ["core.Cue", "core.Cue.start", "core.Cue.classes", "core.Contexts", "core.Contexts.scheme"])

    def test_a_supertype_call_is_not_a_constructor(self):
        self.assertEqual(keys("""
            public class Failure internal constructor(public val code: Int) :
                RuntimeException("failed with ${describe(code, "x")}") {
                private companion object {
                    fun describe(code: Int, name: String): String = name
                }
            }
        """), ["core.Failure", "core.Failure.code"])

    def test_enum_entries_and_their_members(self):
        self.assertEqual(keys("""
            public enum class Kind(internal val wireName: String) {
                Button("button"),
                @Deprecated("old") Slider("slider");

                public fun label(): String = wireName
            }
            public enum class Plain { First, Second }
        """), ["core.Kind", "core.Kind.Button", "core.Kind.Slider", "core.Kind.label",
               "core.Plain", "core.Plain.First", "core.Plain.Second"])

    def test_interfaces_nesting_and_receivers(self):
        self.assertEqual(keys("""
            public fun interface Listener {
                public fun onEntry(entry: Entry)
            }
            public sealed interface Entry {
                public data class Event(val detail: String) : Entry
            }
            public fun <T : Any> Entry.describe(value: T): String = "}"
            public val String.size2: Int get() = length
        """), ["core.Listener", "core.Listener.onEntry", "core.Entry", "core.Entry.Event",
               "core.Entry.Event.detail", "core.describe", "core.size2"])

    def test_bodies_declare_nothing(self):
        self.assertEqual(keys("""
            public class Player {
                private val runnable = object : Runnable {
                    override fun run() {}
                }
                public fun load(): Int {
                    val local = 1
                    fun nested() = local
                    return nested()
                }
                public fun refresh(): Unit =
                    update {
                        val other = "{"
                    }
                public val last: Char = '}'
            }
        """), ["core.Player", "core.Player.load", "core.Player.refresh", "core.Player.last"])

    def test_packages_are_relative_to_the_root_package(self):
        self.assertEqual(keys("public object Lux", "cat.lux"), ["Lux"])
        with self.assertRaises(ValueError):
            keys("public object Other", "org.example")


class SidecarTest(unittest.TestCase):
    def errors(self, text):
        return reference.read_sidecar(text)[1]

    def test_entries_are_read_by_heading(self):
        entries, errors = reference.read_sidecar(SIDECAR)
        self.assertEqual(errors, [])
        self.assertEqual(entries["core.Player.play"], "Starts playback.")

    def test_bad_entries_are_reported(self):
        cases = {
            "## `a`\n\nx\n\n## `a`\n\ny\n": "more than once",
            "## `a`\n\n": "has no description",
            "## `a`\n\nends */ here\n": "comment delimiter",
            "## `a`\n\nsee [b]\n": "brackets",
            "## `a`\n\n@param b\n": "start with '@'",
            "## Plain heading\n": "code formatting",
        }
        for text, message in cases.items():
            with self.subTest(message=message):
                self.assertTrue(any(message in error for error in self.errors(text)), self.errors(text))

    def test_brackets_in_code_and_links_are_allowed(self):
        self.assertEqual(self.errors("## `a`\n\nUse `x[0]` and [the guide](guide.md).\n"), [])


class TreeTest(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name).resolve()
        package = f"{reference.MAIN_SOURCES}/cat/lux/core"
        for name, text in {
            reference.ABI: ABI_SCHEMA,
            reference.C_REFERENCE: "\\file c_api.h\n\n\\def LUX_STATUS_OK\nThe call succeeded.\n",
            f"{reference.SETTINGS}/audio.toml": SETTINGS,
            reference.ERRORS: ERRORS,
            reference.GENERATED_SOURCES[0]: ABI_SOURCE,
            reference.GENERATED_SOURCES[1]: ERROR_SOURCE,
            reference.GENERATED_SOURCES[2]: SETTINGS_SOURCE,
            f"{package}/Player.kt": PLAYER_SOURCE,
            reference.SIDECAR: SIDECAR,
        }.items():
            self.write(name, text)

    def write(self, name, text):
        path = self.root / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text)

    def run_tool(self, *arguments):
        errors = io.StringIO()
        with contextlib.redirect_stderr(errors):
            status = reference.main(["--root", str(self.root), *arguments])
        return status, errors.getvalue()

    def test_a_complete_sidecar_passes(self):
        self.assertEqual(self.run_tool("--check"), (0, ""))

    def test_generated_declarations_take_the_text_of_their_sources(self):
        described = reference.analyse(self.root)[2]
        self.assertEqual(described["LuxStatus.Ok"], "The call succeeded.")
        self.assertEqual(described["ErrorCode.NetworkTimeout"], "LUX-1001: Network request timed out.")
        self.assertEqual(described["settings.LuxSettings.AUDIO_MODE"],
                         "`audio.mode`. How audio is mixed \\[see ADR-1\\].")
        self.assertEqual(described["settings.AudioMode.Stereo"], "A value of `audio.mode`.")

    def test_a_declaration_without_an_entry_fails(self):
        self.write(f"{reference.MAIN_SOURCES}/cat/lux/core/Extra.kt",
                   "package cat.lux.core\n\npublic object Extra\n")
        status, errors = self.run_tool("--check")
        self.assertEqual(status, 1)
        self.assertIn("core.Extra: has no entry", errors)

    def test_stale_and_repeated_generated_entries_fail(self):
        self.write(reference.SIDECAR, SIDECAR + "\n## `core.Gone`\n\nx\n\n## `LuxStatus.Ok`\n\ny\n")
        status, errors = self.run_tool("--check")
        self.assertEqual(status, 1)
        self.assertIn("core.Gone: documents no public declaration", errors)
        self.assertIn("LuxStatus.Ok: is already described", errors)

    def test_the_copy_holds_the_descriptions_and_leaves_the_sources(self):
        output = self.root / "antumbra/android/core/build/generated/lux/reference"
        self.assertEqual(self.run_tool("--output", str(output)), (0, ""))
        self.assertEqual(self.run_tool("--output", str(output)), (0, ""))
        player = f"{reference.MAIN_SOURCES}/cat/lux/core/Player.kt"
        documented = (output / player).read_text()
        self.assertIn("/**\n * A player.\n */\npublic class Player", documented)
        self.assertIn("/**\n * Starts playback.\n */\npublic fun play()", documented)
        self.assertEqual(re.sub(r"/\*\*.*?\*/\n", "", documented, flags=re.DOTALL), PLAYER_SOURCE)
        self.assertEqual((self.root / player).read_text(), PLAYER_SOURCE)
        settings = (output / reference.GENERATED_SOURCES[2]).read_text()
        self.assertIn(" */\n@JvmField\n  public val AUDIO_MODE", settings)

    def test_an_existing_directory_outside_the_build_is_not_replaced(self):
        for output in (self.root, self.root / "docs"):
            with self.subTest(output=output):
                status, errors = self.run_tool("--output", str(output))
                self.assertEqual(status, 1)
                self.assertIn("refusing", errors)
                self.assertTrue((self.root / reference.SIDECAR).exists())


class RepositoryTest(unittest.TestCase):
    def test_every_declaration_is_described(self):
        self.assertEqual(reference.analyse(reference.ROOT)[3], [])

    def test_every_compiled_member_is_found_in_the_sources(self):
        found = {declaration.key for declaration in reference.analyse(reference.ROOT)[1]}
        inherited = {f"core.LuxLifecycleObserver.on{name}"
                     for name in ("Create", "Start", "Resume", "Pause")}
        generated = {"<init>", "equals", "hashCode", "toString", "valueOf", "values", "getEntries",
                     "copy"}
        owner = None
        missing = []
        baseline = reference.ROOT / "antumbra/android/core/api/lux-core.api"
        for line in baseline.read_text().splitlines():
            declared = re.match(r"public .*?(?:class|interface) cat/lux/(\S+)", line)
            if declared:
                owner = declared.group(1).replace("/", ".").replace("$", ".")
                if owner.endswith(".DefaultImpls"):
                    owner = None
                elif owner not in found:
                    missing.append(owner)
                continue
            member = re.match(r"\s+public (?!.*\bsynthetic\b).*?\b(?:fun|field) ([^ ]+)", line)
            if owner is None or not member:
                continue
            name = member.group(1).split("-")[0]
            if name in generated or re.match(r"component\d+$|INSTANCE$|Companion$", name):
                continue
            if name == "getErrorCode" and owner.endswith("Event"):
                continue
            names = {name}
            accessor = re.match(r"(?:get|set)([A-Z].*)", name)
            if accessor:
                names.add(accessor.group(1)[0].lower() + accessor.group(1)[1:])
            keys_of_member = {f"{owner}.{candidate}" for candidate in names}
            if not keys_of_member & (found | inherited):
                missing.append(f"{owner}.{name}")
        self.assertEqual(missing, [])


if __name__ == "__main__":
    unittest.main()
