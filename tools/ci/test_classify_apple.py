import unittest

from classify_apple import is_apple_input, touches_apple


class ClassifyAppleTest(unittest.TestCase):
    def test_apple_specific_paths_select_the_macos_jobs(self):
        for path in (".github/workflows/apple.yml", "tools/apple/simulator_ci.py",
                     "tools/ci/classify_apple.py", "tools/ci/require_apple_jobs.py",
                     "penumbra/apple/Sources/Player.swift",
                     "antumbra/generated/apple/icon_tokens.json",
                     "antumbra/generated/Strings.swift", "docs/api/swift/bindings.md",
                     "docs/architecture/apple-packaging.md",
                     "perf/budgets.yaml", "tools/perf/budgets.py",
                     "tools/settings/emitters/swift_settings.py",
                     "test/api_conformance/ad_timelines/client-side.timeline",
                     "test/api_conformance/traces/reload.trace",
                     "test/conformance_driver/driver.cc",
                      "antumbra/apps/apple-sample/Sources/PlayerScreen.swift",
                      "test/fixtures/apple_sample/master.m3u8",
                      "test/fixtures/apple_theme/square.mp4",
                      "test/umbra/player_ui/caption_golden/webvtt_default.json"):
            with self.subTest(path=path):
                self.assertTrue(is_apple_input(path))

    def test_shared_engine_paths_do_not_select_the_macos_jobs(self):
        for path in ("umbra/pipeline/adaptive_source.cc", "cmake/toolchains/x.cmake",
                     "penumbra/interface/include/player.h", "CMakeLists.txt",
                     "CMakePresets.json", "vcpkg.json", "docs/process.md",
                     "antumbra/generated/web/strings.mjs",
                     "antumbra/generated/nested/Strings.swift",
                     ".github/workflows/ci.yml", "tools/applesauce/run.py",
                     "test/api_conformance/ad_timeline_fixture.cc",
                     "test/api_conformance/event_trace.cc",
                     "test/conformance_drivers/driver.cc"):
            with self.subTest(path=path):
                self.assertFalse(is_apple_input(path))

    def test_mixed_changes_and_unknown_diffs(self):
        self.assertTrue(touches_apple(["umbra/a.cc", "tools/apple/x.py"]))
        self.assertFalse(touches_apple(["umbra/a.cc", "cmake/b.cmake"]))
        self.assertTrue(touches_apple(None))
        self.assertTrue(touches_apple([]))


if __name__ == "__main__":
    unittest.main()
