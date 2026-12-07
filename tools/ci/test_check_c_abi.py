import contextlib
import io
import json
import pathlib
import shutil
import subprocess
import tempfile
import unittest
from unittest import mock

import check_c_abi


ROOT = pathlib.Path(__file__).resolve().parents[2]


class DeclarationTests(unittest.TestCase):
    def test_whitespace_comments_and_parameter_names(self):
        one = check_c_abi.declarations(
            "/* comment */ const char * lux_name(const char * value, unsigned long count);"
        )
        two = check_c_abi.declarations(
            "const char* lux_name( const char* renamed, unsigned long n );"
        )
        self.assertEqual(one, two)
        self.assertNotEqual(one, check_c_abi.declarations(
            "const char * lux_name(char * value, unsigned long count);"
        ))

    def test_unnamed_parameters_and_typedefs(self):
        self.assertEqual(check_c_abi.declarations(
            "typedef unsigned long lux_handle; "
            "typedef struct { void (*callback)(void* data); } lux_config; "
            "lux_handle lux_get(const lux_handle, struct thing *, unsigned long);"
        ), {"lux_get": "lux_handle (const lux_handle, struct thing *, unsigned long)"})

    def test_typedef_collection_and_unsupported_typedefs(self):
        signatures, aliases = check_c_abi.parse_header(
            "typedef unsigned long base; typedef base alias; "
            "typedef struct { int field; } record; "
            "alias lux_get(const alias value, record *item);"
        )
        self.assertEqual(aliases, {"alias": "base", "base": "unsigned long"})
        self.assertEqual(check_c_abi.signature_typedefs(signatures["lux_get"], aliases), aliases)
        for definition in (
            "typedef int array[4];",
            "typedef int (*callback)(int);",
            "typedef int function(int);",
            "typedef int a, b;",
            "typedef unsigned float invalid;",
            "typedef int static;",
            "typedef enum status status;",
            "typedef b a; typedef a b;",
        ):
            with self.subTest(definition=definition), self.assertRaises(check_c_abi.CheckError):
                check_c_abi.parse_header(definition + " int lux_get(void);")

    def test_unsupported_syntax_fails(self):
        for header in (
            "int lux_f();",
            "int lux_f(int x[4]);",
            "int lux_f(void (*callback)(void));",
            "int lux_f(int x, ...);",
            "int lux_f(void) __attribute__((used));",
            "int lux_f(void); int lux_f(void);",
            "int (*lux_f)(void);",
            "int lux_variable;",
            "#if FEATURE\nint lux_f(void);\n#endif\n",
            "#ifndef FEATURE\nint lux_f(void);\n#endif\n",
            "#ifdef __cplusplus\nint lux_f(void);\n#endif\n",
            "int lux_f(void); /* unclosed",
            "int lux_f(void)",
        ):
            with self.subTest(header=header), self.assertRaises(check_c_abi.CheckError):
                check_c_abi.declarations(header)

    def test_platform_nm_formats_and_errors(self):
        for platform, output in (
            ("darwin", "a.o:\n00000000 T _lux_one\n         U _lux_two\n"),
            ("linux", "a.o:\n00000000 T lux_one\n         U lux_two\n"),
        ):
            with self.subTest(platform=platform), \
                    mock.patch.object(check_c_abi.sys, "platform", platform), \
                    mock.patch.object(check_c_abi.subprocess, "run") as run:
                run.return_value.stdout = output
                self.assertEqual(check_c_abi.exported_symbols(pathlib.Path(__file__)), {"lux_one"})
        with mock.patch.object(check_c_abi.subprocess, "run", side_effect=FileNotFoundError("nm")):
            with self.assertRaisesRegex(check_c_abi.CheckError, "nm failed"):
                check_c_abi.exported_symbols(pathlib.Path(__file__))
        with mock.patch.object(check_c_abi.sys, "platform", "win32"):
            with self.assertRaisesRegex(check_c_abi.CheckError, "unsupported platform"):
                check_c_abi.exported_symbols(pathlib.Path(__file__))


class ArchiveTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        if not all(shutil.which(tool) for tool in ("cc", "ar", "nm")):
            raise unittest.SkipTest("cc, ar, and nm are required for archive tests")
        cls.temp = tempfile.TemporaryDirectory(dir=ROOT, prefix="c-abi-test-")
        cls.root = pathlib.Path(cls.temp.name)

    @classmethod
    def tearDownClass(cls):
        cls.temp.cleanup()

    def setUp(self):
        self.header = self.root / "fixture.h"
        self.source = self.root / "fixture.c"
        self.object = self.root / "fixture.o"
        self.library = self.root / "fixture.a"
        self.baseline = self.root / "baseline.json"
        self.baseline.unlink(missing_ok=True)

    def build(self, header, source):
        self.header.write_text(header, encoding="utf-8")
        self.source.write_text(source, encoding="utf-8")
        subprocess.run(["cc", "-c", str(self.source), "-o", str(self.object)], check=True)
        self.library.unlink(missing_ok=True)
        subprocess.run(["ar", "rcs", str(self.library), str(self.object)], check=True)

    def check(self, version="0.9.0", update=False, extra=()):
        args = [
            "--library", str(self.library), "--header", str(self.header),
            "--baseline", str(self.baseline), "--version", version,
        ]
        if update:
            args.append("--update")
        args.extend(extra)
        output, error = io.StringIO(), io.StringIO()
        with contextlib.redirect_stdout(output), contextlib.redirect_stderr(error):
            result = check_c_abi.main(args)
        return result, output.getvalue(), error.getvalue()

    def test_add_remove_change_and_version_enforcement(self):
        self.build(
            "int lux_a(int value); int lux_removed(void);",
            "int lux_a(int x) { return x; } int lux_removed(void) { return 0; }",
        )
        self.assertEqual(self.check(update=True)[0], 0)
        self.build(
            "long lux_a(int renamed); int lux_added(void);",
            "long lux_a(int x) { return x; } int lux_added(void) { return 0; }",
        )
        result, output, error = self.check()
        self.assertEqual(result, 0, error)
        for entry in ("added: lux_added", "removed: lux_removed", "changed: lux_a"):
            self.assertIn(entry, output)
        self.assertEqual(self.check(version="1.0.0")[0], 1)
        self.assertEqual(self.check(version="2.0")[0], 1)
        self.assertEqual(self.check(update=True)[0], 0)
        self.assertEqual(self.check(version="1.0.0")[0], 0)

    def test_addition_and_rename_are_allowed_after_one(self):
        self.build("int lux_a(int x);", "int lux_a(int x) { return x; }")
        self.assertEqual(self.check(update=True)[0], 0)
        self.build(
            "int lux_a(int renamed); int lux_new(void);",
            "int lux_a(int x) { return x; } int lux_new(void) { return 0; }",
        )
        result, output, error = self.check(version="1.0.0")
        self.assertEqual(result, 0, error)
        self.assertIn("added: lux_new", output)
        self.assertNotIn("changed:", output)

    def test_typedef_chain_changes_are_reported_and_enforced(self):
        source = '#include "fixture.h"\nalias lux_a(alias x) { return x; }'
        original = (
            "typedef unsigned int base; typedef base alias; typedef int unused; "
            "alias lux_a(alias value);"
        )
        self.build(original, source)
        self.assertEqual(self.check(update=True)[0], 0)
        self.build(
            "typedef unsigned int base; typedef base alias; typedef long unused; "
            "alias lux_a(alias renamed);",
            source,
        )
        result, output, error = self.check(version="1.0.0")
        self.assertEqual(result, 0, error)
        self.assertNotIn("changed:", output)
        self.build(
            "typedef unsigned long base; typedef base alias; typedef long unused; "
            "alias lux_a(alias renamed);",
            source,
        )
        result, output, error = self.check(version="0.9.0")
        self.assertEqual(result, 0, error)
        self.assertIn("changed: lux_a:", output)
        self.assertIn("typedef base: unsigned int -> unsigned long", output)
        self.assertEqual(self.check(version="1.0.0")[0], 1)

    def test_struct_alias_layout_is_not_expanded(self):
        source = '#include "fixture.h"\nint lux_a(record *x) { return x != 0; }'
        self.build("typedef struct { int x; } record; int lux_a(record *p);", source)
        self.assertEqual(self.check(update=True)[0], 0)
        self.build("typedef struct { long x; } record; int lux_a(record *renamed);", source)
        self.assertEqual(self.check(version="1.0.0")[0], 0)

    def test_only_functions_using_changed_typedef_are_reported(self):
        source = (
            '#include "fixture.h"\n'
            "int lux_arg(alias x) { return x != 0; } "
            "alias lux_return(void) { return 0; } "
            "int lux_other(void) { return 0; }"
        )
        declarations = (
            "int lux_arg(alias value); alias lux_return(void); int lux_other(void);"
        )
        self.build("typedef int *alias; " + declarations, source)
        self.assertEqual(self.check(update=True)[0], 0)
        self.build("typedef long *alias; " + declarations, source)
        result, output, error = self.check(version="1.0.0")
        self.assertEqual(result, 1, error)
        self.assertIn("changed: lux_arg:", output)
        self.assertIn("changed: lux_return:", output)
        self.assertNotIn("changed: lux_other:", output)

    def test_header_binary_mismatch_fails_even_on_update(self):
        self.build(
            "int lux_present(void); int lux_missing(void);",
            "int lux_present(void) { return 0; } int lux_extra(void) { return 0; }",
        )
        for update in (False, True):
            result, _, error = self.check(update=update)
            self.assertEqual(result, 1)
            self.assertIn("header declaration missing from binary: lux_missing", error)
            self.assertIn("binary export missing from header: lux_extra", error)
        self.assertFalse(self.baseline.exists())

    def test_undefined_and_local_symbols_are_not_exports(self):
        self.build(
            "int lux_present(void); int lux_missing(void);",
            "extern int lux_missing(void); static int lux_local(void) { return 1; } "
            "int lux_present(void) { return lux_missing() + lux_local(); }",
        )
        result, _, error = self.check(update=True)
        self.assertEqual(result, 1)
        self.assertIn("header declaration missing from binary: lux_missing", error)
        self.assertNotIn("lux_local", error)

    def test_bad_inputs_fail(self):
        self.build("int lux_a(void);", "int lux_a(void) { return 0; }")
        self.assertEqual(self.check(version="1.0-rc1", update=True)[0], 1)
        self.assertEqual(self.check()[0], 1)
        for content in (
            "not json", "{}", '{"version": "bad", "symbols": {}}',
            '{"version":"1.0", "version":"1.0", "symbols":{"lux_a":"int (void)"}}',
            '{"version":"1.0", "symbols":{"lux_a":"not a signature"}}',
            '{"version":"1.0", "symbols":{"lux_a":"int (void)"}, "typedefs":{"a":"b", "b":"a"}}',
            '{"version":"1.0", "symbols":{"lux_a":"int (void)"}, "typedefs":{"a":"int [ 4 ]"}}',
        ):
            self.baseline.write_text(content, encoding="utf-8")
            self.assertEqual(self.check()[0], 1)
        self.assertEqual(self.check(update=True)[0], 0)
        self.library.unlink()
        self.assertEqual(self.check()[0], 1)
        self.library.write_text("invalid archive", encoding="utf-8")
        self.assertEqual(self.check()[0], 1)
        self.header.unlink()
        self.assertEqual(self.check()[0], 1)

    def test_baseline_is_sorted_and_reproducible(self):
        self.build(
            "int lux_z(void); int lux_a(void);",
            "int lux_z(void) { return 0; } int lux_a(void) { return 0; }",
        )
        self.assertEqual(self.check(update=True)[0], 0)
        first = self.baseline.read_text(encoding="utf-8")
        self.assertEqual(list(json.loads(first)["symbols"]), ["lux_a", "lux_z"])
        self.assertEqual(self.check(update=True)[0], 0)
        self.assertEqual(first, self.baseline.read_text(encoding="utf-8"))


if __name__ == "__main__":
    unittest.main()
