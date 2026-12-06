from pathlib import Path
import shutil
import tempfile
import unittest
from unittest import mock

import generate


class GeneratorTest(unittest.TestCase):
    def test_accepts_category_floor(self):
        source = (generate.ROOT / "errors/catalogue.toml").read_text()
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "floor.toml"
            path.write_text(source.replace("code = 1001", "code = 1000", 1))
            self.assertEqual(generate.load(path)[0]["code"], 1000)

    def test_outputs_cover_same_codes(self):
        records = generate.load(generate.ROOT / "errors/catalogue.toml")
        outputs = generate.render(records)
        self.assertEqual(len(outputs), 8)
        for content in outputs.values():
            for record in records:
                self.assertIn(str(record["code"]), content)
        self.assertEqual(outputs, generate.render(list(records)))

    def test_c_catalogue_matches_other_surfaces(self):
        records = generate.load(generate.ROOT / "errors/catalogue.toml")
        outputs = generate.render(records)
        header = outputs["umbra/c_api/include/umbra/c_api/error_codes.h"]
        self.assertIn("#define LUX_ERROR_NETWORK_TIMEOUT 1001u", header)
        self.assertIn("#define LUX_ERROR_PLAYER_INTERNAL 8003u", header)
        docs = outputs["docs/api/cpp/lux/error_codes.md"]
        self.assertIn("\\def LUX_ERROR_NETWORK_TIMEOUT", docs)

    def test_check_rejects_modified_c_catalogue(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / "errors").mkdir()
            shutil.copy(generate.ROOT / "errors/catalogue.toml",
                        root / "errors/catalogue.toml")
            with mock.patch.object(generate, "ROOT", root):
                with mock.patch("sys.argv", ["generate.py"]):
                    self.assertEqual(generate.main(), 0)
                header = root / "umbra/c_api/include/umbra/c_api/error_codes.h"
                header.write_text(header.read_text().replace("1001u", "1002u"))
                with mock.patch("sys.argv", ["generate.py", "--check"]):
                    self.assertEqual(generate.main(), 1)

    def test_capability_changed_code(self):
        records = generate.load(generate.ROOT / "errors/catalogue.toml")
        record = next(r for r in records if r["name"] == "CapabilityChanged")
        self.assertEqual(record["code"], 4004)
        self.assertEqual(record["category"], "decode")
        self.assertEqual(record["severity"], "degraded")
        self.assertTrue(record["retryable"])
        self.assertEqual(record["media_error"], 3)
        self.assertEqual(record["canonical"], "Unavailable")

    def test_rejects_invalid_catalogue(self):
        source = (generate.ROOT / "errors/catalogue.toml").read_text()
        for invalid in (
            source.replace("code = 1001", "code = 2009", 1),
            source.replace("code = 1002", "code = 1001", 1),
            source.replace('severity = "fatal"', 'severity = "warning"', 1),
            source.replace("retryable = true", "retryable = 1", 1),
            source.replace("media_error = 2", "media_error = 5", 1),
            source.replace('canonical = "Unavailable"', 'canonical = "OK"', 1),
            source.replace('name = "NetworkTimeout"', 'name = "bad_name"', 1),
            source.replace('description = "Network request timed out"',
                           'description = "https://secret"', 1),
            source + "\nunknown = true\n",
        ):
            with self.subTest(invalid=invalid[:100]):
                with tempfile.TemporaryDirectory() as directory:
                    path = Path(directory) / "invalid.toml"
                    path.write_text(invalid)
                    with self.assertRaises(ValueError):
                        generate.load(path)


if __name__ == "__main__":
    unittest.main()
