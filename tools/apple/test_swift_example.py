import pathlib
import unittest


ROOT = pathlib.Path(__file__).resolve().parents[2]
DOCUMENT = ROOT / "docs/architecture/apple-packaging.md"
SOURCE = ROOT / "tools/apple/swiftpm-consumer/Tests/LuxConsumerTests/PlaybackExample.swift"


class SwiftExampleTest(unittest.TestCase):
    def test_documented_example_matches_compiled_source(self):
        document = DOCUMENT.read_text(encoding="utf-8")
        section = document.split("## Swift playback example\n", 1)[1]
        example = section.split("```swift\n", 1)[1].split("```\n", 1)[0]
        self.assertEqual(example, SOURCE.read_text(encoding="utf-8"))


if __name__ == "__main__":
    unittest.main()
