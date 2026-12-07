import contextlib
import io
import pathlib
import struct
import subprocess
import sys
import unittest
import uuid
import warnings
import zipfile


sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import check_elf_alignment as checker


def elf(bits=64, endian="<", segments=None):
    if segments is None:
        segments = [(1, 0, 0, 0, 0, 16384)]
    is_32 = bits == 32
    header_format = endian + ("HHIIIIIHHHHHH" if is_32 else "HHIQQQIHHHHHH")
    program_format = endian + ("IIIIIIII" if is_32 else "IIQQQQQQ")
    header_size = 16 + struct.calcsize(header_format)
    program_size = struct.calcsize(program_format)
    ident = b"\x7fELF" + bytes((1 if is_32 else 2, 1 if endian == "<" else 2, 1))
    ident += bytes(16 - len(ident))
    header = struct.pack(
        header_format, 3, 0, 1, 0, header_size, 0, 0,
        header_size, program_size, len(segments), 0, 0, 0
    )
    programs = []
    for kind, offset, address, filesz, memsz, alignment in segments:
        if is_32:
            values = kind, offset, address, 0, filesz, memsz, 0, alignment
        else:
            values = kind, 0, offset, address, 0, filesz, memsz, alignment
        programs.append(struct.pack(program_format, *values))
    return ident + header + b"".join(programs)


def aar(entries):
    data = io.BytesIO()
    with warnings.catch_warnings():
        warnings.simplefilter("ignore", UserWarning)
        with zipfile.ZipFile(data, "w") as archive:
            for name, content in entries:
                archive.writestr(name, content)
    data.seek(0)
    return data


class ElfTest(unittest.TestCase):
    def test_aligned_both_classes_and_byte_orders(self):
        for bits in (32, 64):
            for endian in ("<", ">"):
                with self.subTest(bits=bits, endian=endian):
                    self.assertEqual(checker.check_elf(elf(bits, endian)), [])

    def test_checks_every_load_segment_and_congruence(self):
        data = elf(segments=[
            (1, 0, 0, 0, 0, 16384),
            (4, 0, 0, 0, 0, 4096),
            (1, 0, 0x1001, 0, 0, 4096),
            (1, 0, 0x4000, 0, 0, 32768),
            (1, 0, 0, 0, 0, 24576),
        ])
        errors = checker.check_elf(data)
        self.assertEqual(len(errors), 4)
        self.assertIn("PT_LOAD 2 alignment", errors[0])
        self.assertIn("PT_LOAD 2 offset", errors[1])
        self.assertIn("PT_LOAD 3 offset", errors[2])
        self.assertIn("PT_LOAD 4 alignment", errors[3])

    def test_malformed_headers_and_segments(self):
        original = elf()
        bad_version = bytearray(original)
        struct.pack_into("<I", bad_version, 20, 0)
        bad_type = bytearray(original)
        struct.pack_into("<H", bad_type, 16, 2)
        bad_header_size = bytearray(original)
        struct.pack_into("<H", bad_header_size, 52, 1)
        oversized_header = bytearray(original)
        struct.pack_into("<H", oversized_header, 52, 65)
        struct.pack_into("<Q", oversized_header, 32, 65)
        oversized_header.insert(64, 0)
        bad_program_offset = bytearray(original)
        struct.pack_into("<Q", bad_program_offset, 32, 1)
        bad_program_size = bytearray(original)
        struct.pack_into("<H", bad_program_size, 54, 1)
        oversized_program = bytearray(original)
        struct.pack_into("<H", oversized_program, 54, 57)
        oversized_program.append(0)
        cases = [
            (b"", "truncated ELF identification"),
            (b"not an elf" + bytes(20), "not an ELF"),
            (original[:20], "truncated ELF header"),
            (original[:4] + b"\x03" + original[5:], "unsupported ELF class"),
            (original[:5] + b"\x00" + original[6:], "unsupported ELF byte order"),
            (original[:6] + b"\x00" + original[7:], "identification version"),
            (bad_type, "not an ELF shared object"),
            (bad_version, "invalid ELF version"),
            (bad_header_size, "invalid ELF header size"),
            (oversized_header, "invalid ELF header size"),
            (bad_program_offset, "invalid program header table"),
            (bad_program_size, "invalid program header table"),
            (oversized_program, "invalid program header table"),
            (original[:-1], "truncated program header table"),
            (elf(segments=[]), "no PT_LOAD"),
            (elf(segments=[(1, 0, 0, 2, 1, 16384)]), "invalid file or memory size"),
            (elf(segments=[(1, 1000, 0, 1, 1, 16384)]), "invalid file or memory size"),
        ]
        for data, message in cases:
            with self.subTest(message=message):
                with self.assertRaisesRegex(checker.ElfError, message):
                    checker.check_elf(data)

    def test_extended_program_header_count(self):
        for bits in (32, 64):
            with self.subTest(bits=bits):
                data = bytearray(elf(bits))
                is_32 = bits == 32
                shoff = len(data)
                struct.pack_into("<I" if is_32 else "<Q", data, 32 if is_32 else 40, shoff)
                struct.pack_into("<H", data, 44 if is_32 else 56, checker.PN_XNUM)
                struct.pack_into("<H", data, 46 if is_32 else 58, 40 if is_32 else 64)
                data.extend(bytes(40 if is_32 else 64))
                struct.pack_into("<I", data, shoff + (28 if is_32 else 44), 1)
                self.assertEqual(checker.check_elf(data), [])
                with self.assertRaisesRegex(checker.ElfError, "extended program header"):
                    checker.check_elf(data[:-1])


class AarTest(unittest.TestCase):
    def check(self, entries):
        out, err = io.StringIO(), io.StringIO()
        result = checker.check_aar(aar(entries), out, err)
        return result, out.getvalue(), err.getvalue()

    def test_all_entries_checked_including_duplicate_names(self):
        result, out, err = self.check([
            ("jni/arm64-v8a/libgood.so", elf()),
            ("jni/armeabi-v7a/libbad.so", elf(32, segments=[(1, 0, 0, 0, 0, 4096)])),
            ("jni/arm64-v8a/libgood.so", b"not an elf" + bytes(20)),
            ("other/libalso.so", elf()),
            ("classes.jar", b"ignored"),
        ])
        self.assertFalse(result)
        self.assertIn("jni/arm64-v8a/libgood.so: OK", out)
        self.assertIn("other/libalso.so: OK", out)
        self.assertIn("jni/armeabi-v7a/libbad.so: PT_LOAD 0", err)
        self.assertIn("jni/arm64-v8a/libgood.so: not an ELF", err)

    def test_no_libraries_and_invalid_archive(self):
        result, _, err = self.check([("classes.jar", b"ignored")])
        self.assertFalse(result)
        self.assertIn("no .so libraries found", err)
        err = io.StringIO()
        self.assertFalse(checker.check_aar(io.BytesIO(b"bad zip"), io.StringIO(), err))
        self.assertIn("cannot read AAR", err.getvalue())

    def test_bad_library_crc_does_not_skip_other_libraries(self):
        data = bytearray(aar([
            ("broken.so", elf()),
            ("good.so", elf()),
        ]).getvalue())
        data[30 + len("broken.so")] ^= 1
        out, err = io.StringIO(), io.StringIO()
        self.assertFalse(checker.check_aar(io.BytesIO(data), out, err))
        self.assertIn("broken.so:", err.getvalue())
        self.assertIn("good.so: OK", out.getvalue())

    def test_cli_exit_status_and_diagnostics(self):
        script = pathlib.Path(checker.__file__).resolve()
        path = pathlib.Path.cwd() / ("alignment-test-" + uuid.uuid4().hex + ".aar")
        try:
            for data, expected, message in (
                (elf(), 0, "jni/test/libexample.so: OK"),
                (elf(segments=[(1, 0, 0, 0, 0, 4096)]), 1, "jni/test/libexample.so: PT_LOAD"),
            ):
                path.write_bytes(aar([("jni/test/libexample.so", data)]).getvalue())
                result = subprocess.run(
                    [sys.executable, str(script), str(path)],
                    capture_output=True, text=True, check=False
                )
                self.assertEqual(result.returncode, expected)
                self.assertIn(message, result.stdout + result.stderr)
            path.unlink()
            result = subprocess.run(
                [sys.executable, str(script), str(path)],
                capture_output=True, text=True, check=False
            )
            self.assertEqual(result.returncode, 1)
            self.assertIn("cannot read AAR", result.stderr)
            result = subprocess.run(
                [sys.executable, str(script)], capture_output=True, text=True, check=False
            )
            self.assertEqual(result.returncode, 2)
        finally:
            with contextlib.suppress(FileNotFoundError):
                path.unlink()


if __name__ == "__main__":
    unittest.main()
