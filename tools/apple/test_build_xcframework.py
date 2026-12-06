import pathlib
import tempfile
import unittest
from unittest import mock

import build_xcframework


class FrameworkHeadersTest(unittest.TestCase):
    def test_framework_contains_c_api_header_dependencies(self):
        source = pathlib.Path(__file__).resolve().parents[2]
        with tempfile.TemporaryDirectory() as directory:
            root = pathlib.Path(directory)
            archive = root / "preset" / "library.a"
            archive.parent.mkdir()
            archive.touch()
            with mock.patch.object(build_xcframework, "run"):
                framework = build_xcframework.create_framework(
                    source, root, "slice", "preset", "sdk", "ios", "arm64"
                )
            for name in ("abi.h", "c_api.h", "error_codes.h"):
                self.assertEqual(
                    (framework / "Headers" / name).read_bytes(),
                    (source / "umbra/c_api/include/umbra/c_api" / name).read_bytes(),
                )


if __name__ == "__main__":
    unittest.main()
