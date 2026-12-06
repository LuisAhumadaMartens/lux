import json
import pathlib
import tempfile
import unittest
from unittest import mock

import icon_bundle


class IconBundleTest(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.root = pathlib.Path(self.temporary.name)
        (self.root / "design/icons").mkdir(parents=True)
        (self.root / "design/icons/icons.json").write_text(json.dumps({
            "icons": [{"name": "play", "aliases": ["start"]}],
        }))
        self.bundle = self.root / "LuxIcons.bundle"
        self.bundle.mkdir()
        (self.bundle / "icon_tokens.json").write_text(json.dumps({
            "icon.play": "icon_play", "icon.start": "icon_play",
        }))

    def verify_with_renditions(self, renditions):
        with mock.patch.object(
            icon_bundle.subprocess, "check_output",
            return_value=json.dumps(renditions).encode(),
        ):
            icon_bundle.verify_icon_bundle(self.root, self.bundle)

    def test_aliases_resolve_to_compiled_image(self):
        self.verify_with_renditions([{"AssetType": "Image", "Name": "icon_play"}])

    def test_missing_compiled_image_is_rejected(self):
        with self.assertRaisesRegex(ValueError, "icon.play"):
            self.verify_with_renditions([])

    def test_stale_token_map_is_rejected(self):
        (self.bundle / "icon_tokens.json").write_text('{"icon.play": "icon_play"}')
        with self.assertRaisesRegex(ValueError, "Token map"):
            self.verify_with_renditions([{"AssetType": "Image", "Name": "icon_play"}])


if __name__ == "__main__":
    unittest.main()
