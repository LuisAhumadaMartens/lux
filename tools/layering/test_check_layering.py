import pathlib
import unittest
from types import SimpleNamespace
from unittest.mock import patch

import check_layering


class LinkLayeringTests(unittest.TestCase):
    def check_graph(self, names, links):
        arguments = SimpleNamespace(
            allowlist=check_layering.DEFAULT_ALLOWLIST,
            graph=pathlib.Path("unused"),
        )
        with patch.object(
                check_layering, "read_graph",
                return_value=(names, links, {}, {})):
            return check_layering.check_links(arguments)

    def test_posix_thread_linker_flags_are_system_links(self):
        violations, _ = self.check_graph(
            {"engine": "umbra::engine", "helper": "umbra::helper"},
            {"engine": ["helper"], "helper": ["-lpthread", "-lpthreads"]},
        )

        self.assertEqual(violations, [])

    def test_known_apple_frameworks_are_system_links(self):
        violations, _ = self.check_graph(
            {"engine": "umbra::engine"},
            {
                "engine": [
                    "-framework Foundation", "-Wl,-framework,Foundation",
                    "-framework CoreFoundation", "-Wl,-framework,CoreFoundation",
                    "-framework CoreGraphics", "-Wl,-framework,CoreGraphics",
                    "-framework MediaAccessibility",
                    "-Wl,-framework,MediaAccessibility",
                    "-framework Security", "-Wl,-framework,Security",
                ],
            },
        )

        self.assertEqual(violations, [])

    def test_explicit_system_target_is_terminal(self):
        violations, _ = self.check_graph(
            {"engine": "umbra::engine", "threads": "Threads::Threads"},
            {"engine": ["threads"], "threads": ["-pthread"]},
        )

        self.assertEqual(violations, [])

    def test_vendor_framework_is_not_a_system_link(self):
        for item in ("-framework VendorSDK", "-Wl,-framework,VendorSDK"):
            with self.subTest(item=item):
                violations, _ = self.check_graph(
                    {"engine": "umbra::engine"},
                    {"engine": [item]},
                )

                self.assertTrue(any(item in violation for violation in violations))

    def test_target_named_system_library_is_not_skipped(self):
        violations, _ = self.check_graph(
            {
                "engine": "umbra::engine",
                "m_target": "m",
                "uuid_target": "uuid",
                "pthread_target": "pthread",
            },
            {
                "engine": ["m_target", "uuid_target", "pthread_target"],
                "m_target": ["SDL3::SDL3"],
                "uuid_target": ["SDL3::SDL3"],
                "pthread_target": ["SDL3::SDL3"],
            },
        )

        for name in ("m", "uuid", "pthread"):
            self.assertTrue(any(f"-> {name} is not allowed" in violation
                                for violation in violations))

    def test_system_named_target_does_not_hide_port_dependency(self):
        violations, _ = self.check_graph(
            {
                "desktop": "penumbra::desktop",
                "uuid_target": "uuid",
                "web": "penumbra::web",
            },
            {"desktop": ["uuid_target"], "uuid_target": ["web"]},
        )

        self.assertTrue(any(
            "links port penumbra::web from port penumbra::desktop" in violation
            for violation in violations))


if __name__ == "__main__":
    unittest.main()
