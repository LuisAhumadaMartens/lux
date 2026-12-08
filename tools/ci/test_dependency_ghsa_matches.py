import json
import pathlib
import sys
import tempfile
import unittest
from unittest import mock

import dependency_ghsa_matches as ghsa


class DependencyGhsaMatchesTest(unittest.TestCase):
    def test_semver_ranges_match_inclusive_and_exclusive_bounds(self):
        self.assertTrue(ghsa.version_matches_range("4.1.2", ">= 4.0.0, < 4.1.3"))
        self.assertFalse(ghsa.version_matches_range("4.1.3", ">= 4.0.0, < 4.1.3"))
        self.assertFalse(ghsa.version_matches_range("8.0.2", ">= 4.0.0, < 4.1.3"))
        self.assertTrue(ghsa.version_matches_range("3.28.3", ">= 3.26.11, <= 3.28.3"))
        self.assertFalse(ghsa.version_matches_range("3.28.4", ">= 3.26.11, <= 3.28.3"))
        self.assertTrue(ghsa.version_matches_range("1.2.3-rc.1", "< 1.2.3"))
        self.assertFalse(ghsa.version_matches_range("1.2.3", "< 1.2.3"))

    def test_unsupported_version_ranges_are_inconclusive(self):
        result = ghsa.match_vulnerabilities(
            {"version": "1.2.3"},
            [{
                "vulnerableVersionRange": ">= 1.0.0 || < 0.1.0",
                "advisory": {"ghsaId": "GHSA-example"},
                "severity": "HIGH",
            }],
        )
        self.assertEqual(result["status"], "inconclusive")
        self.assertEqual(result["unresolved_ranges"][0]["ghsa"], "GHSA-example")

    def test_action_sha_maps_only_to_a_unique_full_release_tag(self):
        version, tags = ghsa.action_release_version(
            ["v8", "v8.0.2", "v8.0.2-rc.1"])
        self.assertEqual(version, "8.0.2")
        self.assertEqual(tags, ["v8.0.2"])
        version, _ = ghsa.action_release_version(["v8", "v8.0.2", "v8.0.3"])
        self.assertIsNone(version)
        version, _ = ghsa.action_release_version(["v8"])
        self.assertIsNone(version)

    def test_exact_action_release_is_matched_against_github_ranges(self):
        inventory = {
            "actions": [{
                "name": "actions/download-artifact",
                "version": "a" * 40,
            }],
            "tools": [],
        }
        action = ghsa.pinned_actions(
            inventory,
            lambda repo, commit: ["v8", "v8.0.2"] if repo == "actions/download-artifact" else [],
        )[0]
        self.assertEqual(action["version"], "8.0.2")
        self.assertTrue(action["tag_ref_target_sha_verified"])
        self.assertEqual(action["version_mapping"], "unique-current-stable-tag")
        self.assertEqual(action["tag_refs_at_pinned_commit"], ["v8", "v8.0.2"])
        advisory = {
            "vulnerableVersionRange": ">= 4.0.0, < 4.1.3",
            "firstPatchedVersion": {"identifier": "4.1.3"},
            "severity": "HIGH",
            "advisory": {
                "ghsaId": "GHSA-cxww-7g56-2vh6",
                "summary": "Old artifact action",
                "permalink": "https://github.com/advisories/GHSA-cxww-7g56-2vh6",
            },
        }

        result = ghsa.match_vulnerabilities(action, [advisory])

        self.assertEqual(result["status"], "no-match")
        self.assertEqual(result["advisories"], [])
        action["version"] = "4.1.2"
        result = ghsa.match_vulnerabilities(action, [advisory])
        self.assertEqual(result["status"], "matched")
        self.assertEqual(result["advisories"][0]["severity"], "HIGH")
        self.assertEqual(result["advisories"][0]["first_patched_version"], "4.1.3")

    def test_action_sha_with_multiple_release_tags_is_not_given_a_version(self):
        inventory = {
            "actions": [{
                "name": "actions/checkout",
                "version": "a" * 40,
            }],
            "tools": [],
        }
        calls = []

        def query_runner(query):
            calls.append(query)
            return {}

        report = ghsa.scan_inventory(
            inventory,
            tag_fetcher=lambda repo, commit: ["v5.0.0", "v5.1.0"],
            query_runner=query_runner,
            doxygen_script=pathlib.Path("missing-doxygen.py"),
        )
        action = report["actions"][0]

        self.assertEqual(action["status"], "version-unmapped")
        self.assertEqual(action["version"], None)
        self.assertTrue(action["tag_ref_target_sha_verified"])
        self.assertEqual(action["version_mapping"], "unresolved-current-tags")
        self.assertEqual(action["tag_refs_at_pinned_commit"], ["v5.0.0", "v5.1.0"])
        self.assertEqual(action["assessment_basis"], "not-assessed")
        self.assertIsNone(action["advisories"])
        self.assertIn("not commit SHAs", action["assessment_gap"])
        self.assertEqual(calls, [])
        self.assertIn("authenticated GitHub CLI credentials", report["authentication"])
        self.assertEqual(report["actions_without_version_assessment"], 1)
        self.assertIn("Tags can move", report["action_version_matching"])

    def test_failed_tag_lookup_removes_stale_report_and_fails(self):
        with tempfile.TemporaryDirectory(dir=".") as directory:
            root = pathlib.Path(directory)
            inventory_path = root / "inventory.json"
            output_path = root / "report.json"
            inventory_path.write_text(json.dumps({
                "actions": [{
                    "name": "actions/checkout",
                    "version": "a" * 40,
                }],
                "tools": [],
            }), encoding="utf-8")
            output_path.write_text('{"status":"old-report"}\n', encoding="utf-8")
            failed = mock.Mock(returncode=1, stdout="", stderr="authentication required")

            with mock.patch.object(
                    sys, "argv", [
                        "dependency_ghsa_matches.py",
                        "--inventory", str(inventory_path),
                        "--output", str(output_path),
                        "--no-emsdk",
                    ]), mock.patch.object(ghsa.subprocess, "run", return_value=failed):
                result = ghsa.main()

            self.assertEqual(result, 2)
            self.assertFalse(output_path.exists())

    def test_tool_mapping_uses_supported_ecosystems_and_marks_emsdk_unsupported(self):
        inventory = {"tools": [
            {"name": "TYPOS_VERSION", "version": "1.51.1"},
            {"name": "LYCHEE_VERSION", "version": "0.24.2"},
            {"name": "VALE_VERSION", "version": "3.25.1"},
            {"name": "PNPM_VERSION", "version": "12.16.1"},
            {"name": "EMSDK", "version": "6.0.13"},
            {"name": "EMSDK_MANAGER_COMMIT", "version": "a" * 40},
        ]}

        targets, unsupported = ghsa.inventory_tool_targets(inventory)

        self.assertEqual(
            {(item["ecosystem"], item["name"], item["version"]) for item in targets},
            {
                ("RUST", "typos-cli", "1.51.1"),
                ("RUST", "lychee", "0.24.2"),
                ("GO", "github.com/errata-ai/vale", "v3.25.1"),
                ("NPM", "pnpm", "12.16.1"),
            },
        )
        self.assertEqual(unsupported[0]["version"], "6.0.13")
        self.assertEqual(unsupported[0]["status"], "unsupported-ecosystem")
        self.assertEqual(unsupported[0]["name"], "Emscripten SDK/toolchain")

    def test_a_tool_pinned_in_three_workflows_lists_each_source_once(self):
        inventory = {"tools": [
            {"name": "PNPM_VERSION", "version": "12.16.1", "source": "ci.yml"},
            {"name": "PNPM_VERSION", "version": "12.16.1", "source": "pages.yml"},
            {"name": "PNPM_VERSION", "version": "12.16.1", "source": "pages.yml"},
            {"name": "PNPM_VERSION", "version": "12.16.1", "source": "release.yml"},
        ]}

        targets, _ = ghsa.inventory_tool_targets(inventory)

        self.assertEqual(len(targets), 1)
        self.assertEqual(targets[0]["source"], ["ci.yml", "pages.yml", "release.yml"])

    def test_ghsa_query_aliases_exact_supported_package_coordinates(self):
        query = ghsa.graphql_query([
            {"ecosystem": "ACTIONS", "name": "actions/checkout", "version": "7.0.1"},
            {"ecosystem": "RUST", "name": "typos-cli", "version": "1.51.1"},
        ])
        self.assertIn("ecosystem: ACTIONS, package: \"actions/checkout\"", query)
        self.assertIn("ecosystem: RUST, package: \"typos-cli\"", query)
        self.assertIn("p0:", query)
        self.assertIn("p1:", query)

    def test_github_advisory_results_are_paginated(self):
        target = {"ecosystem": "RUST", "name": "typos-cli", "version": "1.0.0"}
        first = {
            "p0": {
                "totalCount": 2,
                "nodes": [{"vulnerableVersionRange": "< 0.9.0"}],
                "pageInfo": {"hasNextPage": True, "endCursor": "cursor-1"},
            }
        }
        second = {
            "p0": {
                "totalCount": 2,
                "nodes": [{"vulnerableVersionRange": "< 0.8.0"}],
                "pageInfo": {"hasNextPage": False, "endCursor": None},
            }
        }
        calls = []

        def query_runner(query):
            calls.append(query)
            return first if len(calls) == 1 else second

        result = ghsa.vulnerabilities_for([target], query_runner)

        self.assertEqual(len(result[("RUST", "typos-cli")]), 2)
        self.assertIn('after: "cursor-1"', calls[1])

    def test_graphql_authentication_failure_aborts_instead_of_reporting_no_findings(self):
        failed = mock.Mock(returncode=1, stdout="", stderr="authentication required")
        with mock.patch.object(ghsa.subprocess, "run", return_value=failed):
            with self.assertRaisesRegex(ghsa.AuditError, "authentication required"):
                ghsa.run_graphql("query { viewer { login } }")

    def test_emsdk_provenance_includes_manager_release_and_component_commits(self):
        with tempfile.TemporaryDirectory(dir=".") as directory:
            root = pathlib.Path(directory)
            workflow = root / "ci.yml"
            version_file = root / "emsdk-version.txt"
            manager = "a" * 40
            release = "b" * 40
            workflow.write_text(
                "jobs:\n  wasm:\n    steps:\n      - env:\n"
                f"          EMSDK_MANAGER_COMMIT: {manager}\n"
                f"          EMSDK_MANAGER_SHA256: {'c' * 64}\n",
                encoding="utf-8",
            )
            version_file.write_text("6.0.13\n", encoding="utf-8")
            component_revisions = {
                "binaryen": "1" * 40,
                "emscripten": "2" * 40,
                "llvm_project": "3" * 40,
                "llvm-test-suite": "4" * 40,
            }
            deps = (
                "'binaryen_url': 'https://chromium.googlesource.com/binaryen',\n"
                f"'binaryen_revision': '{component_revisions['binaryen']}',\n"
                "'emscripten_url': 'https://chromium.googlesource.com/emscripten',\n"
                f"'emscripten_revision': '{component_revisions['emscripten']}',\n"
                "'llvm_project_url': 'https://chromium.googlesource.com/llvm-project',\n"
                f"'llvm_project_revision': '{component_revisions['llvm_project']}',\n"
                "'llvm-test-suite_url': 'https://chromium.googlesource.com/llvm-test-suite',\n"
                f"'llvm-test-suite_revision': '{component_revisions['llvm-test-suite']}',\n"
            )
            urls = {
                f"https://raw.githubusercontent.com/emscripten-core/emsdk/{manager}/emscripten-releases-tags.json":
                    json.dumps({"releases": {"6.0.13": release}}),
                f"https://raw.githubusercontent.com/emscripten-core/emsdk/{manager}/emsdk_manifest.json":
                    json.dumps({"sdks": [{
                        "version": "releases-%releases-tag%",
                        "deps": ["node-24.19.0-64bit", "python-3.13.3-64bit"],
                        "deps_linux": ["node-24.19.0-64bit"],
                    }]}),
                f"https://chromium.googlesource.com/emscripten-releases/+/{release}/DEPS?format=TEXT":
                    deps,
            }

            def fetcher(url, base64_content=False):
                return urls[url]

            provenance = ghsa.emsdk_provenance(version_file, workflow, fetcher)

        self.assertEqual(provenance["manager"]["commit"], manager)
        self.assertEqual(provenance["release"]["commit"], release)
        self.assertEqual(
            provenance["release"]["components"]["emscripten"]["commit"],
            component_revisions["emscripten"],
        )
        self.assertEqual(provenance["bundled_tools"]["linux"], {"node": "24.19.0"})
        self.assertEqual(
            provenance["bundled_tools"]["all_platforms"],
            {"node": "24.19.0", "python": "3.13.3"},
        )


if __name__ == "__main__":
    unittest.main()
