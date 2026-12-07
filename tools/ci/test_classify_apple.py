import unittest

from classify_apple import is_apple_input, touches_apple


class ClassifyAppleTest(unittest.TestCase):
    def test_apple_specific_paths_select_the_macos_jobs(self):
        for path in (".github/workflows/apple.yml", "tools/apple/simulator_ci.py",
                     "penumbra/apple/Sources/Player.swift",
                     "antumbra/generated/apple/icon_tokens.json",
                     "antumbra/generated/Strings.swift", "docs/api/swift/bindings.md",
                     "docs/architecture/apple-packaging.md"):
            with self.subTest(path=path):
                self.assertTrue(is_apple_input(path))

    def test_shared_engine_paths_do_not_select_the_macos_jobs(self):
        for path in ("umbra/pipeline/adaptive_source.cc", "cmake/toolchains/x.cmake",
                     "penumbra/interface/include/player.h", "CMakeLists.txt",
                     "CMakePresets.json", "vcpkg.json", "docs/process.md",
                     "antumbra/generated/web/strings.mjs",
                     "antumbra/generated/nested/Strings.swift",
                     ".github/workflows/ci.yml", "tools/applesauce/run.py"):
            with self.subTest(path=path):
                self.assertFalse(is_apple_input(path))

    def test_mixed_changes_and_unknown_diffs(self):
        self.assertTrue(touches_apple(["umbra/a.cc", "tools/apple/x.py"]))
        self.assertFalse(touches_apple(["umbra/a.cc", "cmake/b.cmake"]))
        self.assertTrue(touches_apple(None))
        self.assertTrue(touches_apple([]))


if __name__ == "__main__":
    unittest.main()
