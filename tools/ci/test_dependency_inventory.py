import json
import pathlib
import tempfile
import unittest

import dependency_inventory


class DependencyInventoryTest(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory(dir=".")
        self.addCleanup(self.directory.cleanup)
        self.root = pathlib.Path(self.directory.name)
        self.workflows = self.root / "workflows"
        self.workflows.mkdir()
        self.workflow = self.workflows / "ci.yml"
        self.workflow.write_text(
            "jobs:\n  build:\n    env:\n      TOOL_VERSION: '1.2.3'\n"
            "    steps:\n      - uses: example/action/sub@" + "a" * 40 + "\n",
            encoding="utf-8"
        )
        self.emsdk = self.root / "emsdk-version.txt"
        self.emsdk.write_text("6.0.13\n", encoding="utf-8")
        self.swift = self.root / "swift.json"
        self.swift.write_text('{"dependencies": []}', encoding="utf-8")

    def test_inventory_exposes_unscanned_scope(self):
        inventory = dependency_inventory.make_inventory(self.workflows, self.emsdk, self.swift, None)
        self.assertIn("vcpkg dependency closures and advisory matching for every host and target triplet",
                      inventory["unscanned"])
        self.assertEqual(inventory["actions"][0]["source"],
                         "https://github.com/example/action/tree/" + "a" * 40 + "/sub")
        self.assertEqual(inventory["tools"][0]["version"], "1.2.3")
        self.assertEqual(inventory["swift_dependencies"], [])
        self.swift.write_text('{"dependencies": [{"sourceControl": {}}]}', encoding="utf-8")
        inventory = dependency_inventory.make_inventory(self.workflows, self.emsdk, self.swift, None)
        self.assertIn("Swift external dependencies and advisory matching", inventory["unscanned"])

    def test_unpinned_actions_are_rejected(self):
        self.workflow.write_text("jobs:\n  build:\n    steps:\n      - uses: example/action@main\n",
                                 encoding="utf-8")
        with self.assertRaises(ValueError):
            dependency_inventory.workflow_inventory(self.workflows)

    def test_pinned_tool_files_require_literal_versions(self):
        doxygen = self.root / "tools/cpp-reference/doxygen.py"
        node = self.root / "tools/site/.nvmrc"
        doxygen.parent.mkdir(parents=True)
        node.parent.mkdir(parents=True)
        doxygen.write_text('VERSION = "1.18.0"\n', encoding="utf-8")
        node.write_text("26.13.0\n", encoding="utf-8")
        tools = dependency_inventory.pinned_tool_inventory(self.root)
        self.assertEqual([(t["name"], t["version"]) for t in tools],
                         [("doxygen", "1.18.0"), ("nodejs", "26.13.0")])
        doxygen.write_text("VERSION = get_version()\n", encoding="utf-8")
        with self.assertRaises(ValueError):
            dependency_inventory.pinned_tool_inventory(self.root)
        doxygen.write_text('VERSION = "1.18.0"\n', encoding="utf-8")
        node.write_text("latest\n", encoding="utf-8")
        with self.assertRaises(ValueError):
            dependency_inventory.pinned_tool_inventory(self.root)

    def test_setup_action_versions_are_inventoried(self):
        self.workflow.write_text(
            "jobs:\n  build:\n    steps:\n"
            "      - uses: actions/setup-node@" + "a" * 40 + "\n"
            "        with:\n          node-version: 24.22.2\n"
            "      - uses: actions/setup-java@" + "b" * 40 + "\n"
            "        with:\n          java-version: 21.0.13+9\n"
            "      - env:\n          EMSDK_MANAGER_COMMIT: " + "c" * 40 + "\n",
            encoding="utf-8"
        )
        _, tools = dependency_inventory.workflow_inventory(self.workflows)
        self.assertEqual([(t["name"], t["version"]) for t in tools],
                         [("node-version", "24.22.2"), ("java-version", "21.0.13+9"),
                          ("EMSDK_MANAGER_COMMIT", "c" * 40)])

    def test_custom_scan_uses_exact_versions_and_deduplicates_actions(self):
        inventory = {
            "actions": [
                {"name": "actions/cache/save", "version": "a" * 40},
                {"name": "actions/cache/restore", "version": "a" * 40}
            ],
            "tools": [
                {"name": "TYPOS_VERSION", "version": "1.0.0"},
                {"name": "LYCHEE_VERSION", "version": "2.0.0"},
                {"name": "VALE_VERSION", "version": "3.0.0"},
                {"name": "EMSDK_MANAGER_COMMIT", "version": "b" * 40}
            ]
        }
        entries = dependency_inventory.custom_scan_input(inventory)["results"][0]["packages"]
        self.assertEqual(len(entries), 5)
        self.assertIn({"package": {"name": "github.com/actions/cache", "commit": "a" * 40}}, entries)
        self.assertIn({"package": {"name": "github.com/emscripten-core/emsdk",
                                   "commit": "b" * 40}}, entries)
        self.assertIn({"package": {"name": "github.com/errata-ai/vale",
                                   "ecosystem": "Go", "version": "v3.0.0"}}, entries)
        inventory["tools"] = [t for t in inventory["tools"] if t["name"] != "VALE_VERSION"]
        with self.assertRaises(ValueError):
            dependency_inventory.custom_scan_input(inventory)

    def test_installed_ports_include_host_target_and_spdx_licences(self):
        installed = self.root / "installed"
        status = installed / "vcpkg" / "status"
        status.parent.mkdir(parents=True)
        status.write_text(
            "Package: example\nVersion: 1.0\nArchitecture: x64-linux\nStatus: install ok installed\n\n"
            "Package: example\nFeature: feature\nArchitecture: x64-linux\nStatus: install ok installed\n\n"
            "Package: other\nVersion: 2.0\nPort-Version: 1\nArchitecture: arm64-ios-lux\n"
            "Status: install ok installed\n", encoding="utf-8"
        )
        for triplet, name, version in (
                ("x64-linux", "example", "1.0"), ("arm64-ios-lux", "other", "2.0#1")):
            path = installed / triplet / "share" / name / "vcpkg.spdx.json"
            path.parent.mkdir(parents=True)
            path.write_text(json.dumps({
                "spdxVersion": "SPDX-2.3",
                "packages": [{"name": name, "SPDXID": "SPDXRef-port",
                              "versionInfo": version, "licenseConcluded": "MIT",
                              "homepage": "https://example.org"}]
            }), encoding="utf-8")
        ports = dependency_inventory.installed_inventory(installed)
        self.assertEqual({p["triplet"] for p in ports}, {"x64-linux", "arm64-ios-lux"})
        self.assertTrue(all(p["license"] == "MIT" for p in ports))
        self.assertEqual(next(p for p in ports if p["name"] == "example")["features"],
                         ["core", "feature"])
        path.unlink()
        with self.assertRaises((ValueError, dependency_inventory.third_party.InventoryError)):
            dependency_inventory.installed_inventory(installed)

    def test_missing_and_invalid_swift_dump_fails(self):
        self.swift.write_text('{"dependencies": null}', encoding="utf-8")
        with self.assertRaises(ValueError):
            dependency_inventory.make_inventory(self.workflows, self.emsdk, self.swift, None)


if __name__ == "__main__":
    unittest.main()
