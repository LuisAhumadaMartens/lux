import base64
import hashlib
import io
import json
import pathlib
import sys
import tarfile
import tempfile
import unittest
import urllib.error
from unittest import mock

import dependency_lock_licenses as licenses


class DependencyLockLicensesTest(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory(dir=".")
        self.addCleanup(self.directory.cleanup)
        self.root = pathlib.Path(self.directory.name)

    def write(self, name, content):
        path = self.root / name
        path.write_text(content, encoding="utf-8")
        return path

    def test_reads_npm_lock_versions_sources_and_license_fallback(self):
        path = self.write("package-lock.json", json.dumps({
            "lockfileVersion": 3,
            "packages": {
                "": {"name": "fixture", "license": "Apache-2.0"},
                "node_modules/example": {
                    "version": "1.2.3",
                    "resolved": "https://registry.npmjs.org/example/-/example-1.2.3.tgz",
                    "integrity": "sha512-exact",
                    "license": "MIT",
                },
                "node_modules/@scope/nested": {
                    "version": "4.5.6",
                    "resolved": "https://registry.npmjs.org/@scope/nested/-/nested-4.5.6.tgz",
                    "integrity": "sha512-scope",
                },
            },
        }))

        packages = licenses.npm_lock_packages(path)

        self.assertEqual(len(packages), 2)
        example = packages[("npm", "example", "1.2.3")]
        self.assertEqual(example["lock_entries"][0]["source"],
                         "https://registry.npmjs.org/example/-/example-1.2.3.tgz")
        self.assertEqual(example["lock_licenses"], ["MIT"])
        self.assertEqual(packages[("npm", "@scope/nested", "4.5.6")]["purl"],
                         "pkg:npm/%40scope/nested@4.5.6")

    def test_reads_all_pnpm_documents_and_peer_qualified_keys(self):
        path = self.write(
            "pnpm-lock.yaml",
            "---\n"
            "lockfileVersion: '9.0'\n"
            "packages:\n"
            "  pnpm@12.16.1:\n"
            "    resolution: {integrity: sha512-manager}\n"
            "---\n"
            "lockfileVersion: '9.0'\n"
            "packages:\n"
            "  '@scope/pkg@2.0.0(peer@3.0.0)':\n"
            "    resolution: {integrity: sha512-scope}\n"
            "  pkg@1.0.0:\n"
            "    resolution: {tarball: https://registry.npmjs.org/pkg.tgz, integrity: sha512-pkg}\n"
            "snapshots: {}\n",
        )

        packages = licenses.pnpm_lock_packages(path)

        self.assertEqual(set(packages), {
            ("npm", "pnpm", "12.16.1"),
            ("npm", "@scope/pkg", "2.0.0"),
            ("npm", "pkg", "1.0.0"),
        })
        self.assertEqual(packages[("npm", "@scope/pkg", "2.0.0")]["lock_entries"][0]["integrity"],
                         "sha512-scope")

    def test_rejects_non_exact_python_requirements(self):
        path = self.write("requirements.txt", "PyYAML>=6.0\n")
        with self.assertRaises(licenses.InventoryError):
            licenses.requirements_packages(path)

    def test_fetches_exact_registry_metadata_and_keeps_distribution_sources(self):
        npm = {
            "name": "example",
            "version": "1.2.3",
            "license": "MIT",
            "dist": {
                "tarball": "https://registry.npmjs.org/example/-/example-1.2.3.tgz",
                "integrity": "sha512-exact",
            },
            "repository": {"type": "git", "url": "https://github.com/example/example"},
        }
        pypi = {
            "info": {
                "name": "PyYAML",
                "version": "6.0.3",
                "license": "MIT",
                "project_urls": {"Source Code": "https://github.com/yaml/pyyaml"},
            },
            "urls": [{
                "filename": "pyyaml-6.0.3.tar.gz",
                "url": "https://files.pythonhosted.org/packages/pyyaml-6.0.3.tar.gz",
                "digests": {"sha256": "abc123"},
            }],
        }

        def fetcher(url):
            return npm if "registry.npmjs.org/example/" in url else pypi

        npm_package = {
            "name": "example", "version": "1.2.3", "ecosystem": "npm",
            "purl": "pkg:npm/example@1.2.3",
            "lock_entries": [{
                "file": "package-lock.json", "entry": "node_modules/example",
                "source": "https://registry.npmjs.org/example/-/example-1.2.3.tgz",
                "integrity": "sha512-exact",
            }],
            "lock_licenses": [],
        }
        pypi_package = {
            "name": "PyYAML", "version": "6.0.3", "ecosystem": "pypi",
            "purl": "pkg:pypi/pyyaml@6.0.3",
            "lock_entries": [{
                "file": "requirements.txt", "entry": "1",
                "source": None, "integrity": None,
            }],
            "lock_licenses": [],
        }

        resolved_npm = licenses.resolve_package(npm_package, fetcher)
        resolved_pypi = licenses.resolve_package(pypi_package, fetcher)

        self.assertEqual(resolved_npm["license"], ["MIT"])
        self.assertEqual(resolved_npm["license_status"], "registry")
        self.assertTrue(resolved_npm["integrity_matches_registry"])
        self.assertEqual(resolved_pypi["license"], ["MIT"])
        self.assertEqual(resolved_pypi["artifacts"][0]["sha256"], "abc123")
        self.assertEqual(resolved_pypi["source"],
                         "https://github.com/yaml/pyyaml")

    def test_rejects_registry_version_mismatch_and_does_not_invent_license(self):
        package = {
            "name": "example", "version": "1.2.3", "ecosystem": "npm",
            "purl": "pkg:npm/example@1.2.3",
            "lock_entries": [{
                "file": "pnpm-lock.yaml", "entry": "example@1.2.3",
                "source": None, "integrity": "sha512-lock",
            }],
            "lock_licenses": [],
        }
        with self.assertRaises(licenses.InventoryError):
            licenses.resolve_package(package, lambda _: {
                "name": "example", "version": "1.2.4", "license": "MIT"
            })

        resolved = licenses.resolve_package(package, lambda _: {
            "name": "example", "version": "1.2.3",
            "dist": {"integrity": "sha512-registry"},
        })

        self.assertEqual(resolved["license"], [])
        self.assertEqual(resolved["license_status"], "not-declared")
        self.assertFalse(resolved["integrity_matches_registry"])

    def test_custom_source_requires_matching_integrity_before_using_registry_license(self):
        package = {
            "name": "example", "version": "1.2.3", "ecosystem": "npm",
            "purl": "pkg:npm/example@1.2.3",
            "lock_entries": [{
                "file": "package-lock.json", "entry": "node_modules/example",
                "source": "https://mirror.example.invalid/example.tgz",
                "integrity": "sha512-lock",
            }],
            "lock_licenses": ["MIT"],
        }
        resolved = licenses.resolve_package(package, lambda _: {
            "name": "example", "version": "1.2.3", "license": "Apache-2.0",
            "dist": {"tarball": "https://registry.npmjs.org/example/-/example-1.2.3.tgz",
                     "integrity": "sha512-registry"},
        })

        self.assertEqual(resolved["license"], ["MIT"])
        self.assertEqual(resolved["license_status"], "lockfile")
        self.assertFalse(resolved["integrity_matches_registry"])

    def test_registry_failures_are_reported_but_programming_errors_are_not_hidden(self):
        package = {
            "name": "example", "version": "1.2.3", "ecosystem": "npm",
            "purl": "pkg:npm/example@1.2.3",
            "lock_entries": [{"file": "package-lock.json", "entry": "node_modules/example"}],
            "lock_licenses": ["MIT"],
        }
        for error in (urllib.error.URLError("offline"), json.JSONDecodeError("bad", "", 0)):
            with self.subTest(error=error):
                def unavailable(_):
                    raise error
                result = licenses.resolve_package(package, unavailable)
                self.assertEqual(result["license"], ["MIT"])
                self.assertTrue(result["registry_error"])
                self.assertIn("registry metadata unavailable", licenses.inventory_problems([result])[0])

        def bug(_):
            raise RuntimeError("bug")
        with self.assertRaisesRegex(RuntimeError, "bug"):
            licenses.resolve_package(package, bug)

    def test_checksum_verified_tarball_evidence_and_tampering(self):
        content = b"The MIT License (MIT)\n"
        stream = io.BytesIO()
        with tarfile.open(fileobj=stream, mode="w:gz") as archive:
            member = tarfile.TarInfo("package/LICENSE")
            member.size = len(content)
            archive.addfile(member, io.BytesIO(content))
        archive_bytes = stream.getvalue()
        integrity = "sha512-" + base64.b64encode(
            hashlib.sha512(archive_bytes).digest()).decode()
        evidence = {
            "archive_sha256": hashlib.sha256(archive_bytes).hexdigest(),
            "file": "package/LICENSE",
            "file_sha256": hashlib.sha256(content).hexdigest(),
            "license": "MIT",
        }
        package = {
            "name": "example", "version": "1.2.3", "ecosystem": "npm",
            "purl": "pkg:npm/example@1.2.3",
            "lock_entries": [{
                "file": "pnpm-lock.yaml", "entry": "example@1.2.3",
                "integrity": integrity, "source": None,
            }],
            "lock_licenses": [],
        }
        metadata = {
            "name": "example", "version": "1.2.3",
            "dist": {"integrity": integrity,
                     "tarball": "https://registry.npmjs.org/example/-/example-1.2.3.tgz"},
        }
        with mock.patch.dict(licenses.LICENSE_EVIDENCE, {("example", "1.2.3"): evidence}):
            resolved = licenses.resolve_package(
                package, lambda _: metadata, lambda _: archive_bytes)
            tampered = licenses.resolve_package(
                package, lambda _: metadata, lambda _: b"tampered")
            incorrect = {**package, "lock_entries": [{
                **package["lock_entries"][0], "integrity": "sha512-aW52YWxpZA==",
            }]}
            metadata_wrong = {**metadata, "dist": {
                **metadata["dist"], "integrity": "sha512-aW52YWxpZA==",
            }}
            bad_lock = licenses.resolve_package(
                incorrect, lambda _: metadata_wrong, lambda _: archive_bytes)
        self.assertEqual(resolved["license"], ["MIT"])
        self.assertEqual(resolved["license_status"], "verified-tarball")
        self.assertEqual(resolved["license_evidence"]["file_sha256"], evidence["file_sha256"])
        self.assertEqual(tampered["license"], [])
        self.assertIn("checksum mismatch", tampered["license_evidence_error"])
        self.assertTrue(licenses.inventory_problems([tampered]))
        self.assertEqual(bad_lock["license"], [])
        self.assertIn("does not match lockfile integrity", bad_lock["license_evidence_error"])

    def test_main_writes_both_artifacts_before_failing_for_each_problem(self):
        package = {
            "name": "example", "version": "1.2.3", "ecosystem": "npm",
            "purl": "pkg:npm/example@1.2.3", "license": ["MIT"],
            "license_status": "lockfile", "lock_entries": [],
            "registry_error": None, "integrity_matches_registry": True,
        }
        cases = [
            {"registry_error": "offline"},
            {"integrity_matches_registry": False},
            {"license": [], "license_status": "not-declared"},
            {},
        ]
        for changes in cases:
            with self.subTest(changes=changes):
                resolved = {**package, **changes}
                output = self.root / "inventory.json"
                sbom = self.root / "sbom.json"
                with mock.patch.object(sys, "argv", [
                        "dependency_lock_licenses.py", "--output", str(output),
                        "--sbom-output", str(sbom), "package-lock.json",
                ]), mock.patch.object(licenses, "lockfile_packages", return_value=[]), \
                        mock.patch.object(licenses, "resolve_inventory", return_value=[resolved]):
                    status = licenses.main()
                self.assertEqual(status, 1 if changes else 0)
                self.assertEqual(json.loads(output.read_text())["packages"], [resolved])
                self.assertEqual(json.loads(sbom.read_text())["bomFormat"], "CycloneDX")

    def test_merges_licenses_into_existing_cyclonedx_and_adds_missing_packages(self):
        packages = [{
            "name": "example", "version": "1.2.3", "purl": "pkg:npm/example@1.2.3",
            "license": ["MIT"], "license_source": "https://registry.npmjs.org/example/1.2.3",
            "license_status": "registry", "source": "https://registry.npmjs.org/example.tgz",
            "integrity_matches_registry": True, "lock_entries": [{
                "file": "package-lock.json", "entry": "node_modules/example",
                "integrity": "sha512-example",
            }],
        }, {
            "name": "PyYAML", "version": "6.0.3", "purl": "pkg:pypi/pyyaml@6.0.3",
            "license": [], "license_source": None, "license_status": "not-declared",
            "source": "https://pypi.org/project/PyYAML/6.0.3/",
            "integrity_matches_registry": None, "lock_entries": [{
                "file": "requirements.txt", "entry": "1", "integrity": None,
            }],
        }]
        base = {
            "bomFormat": "CycloneDX", "specVersion": "1.6", "version": 1,
            "components": [{
                "type": "library", "name": "example", "version": "1.2.3",
                "purl": "pkg:npm/example@1.2.3",
                "properties": [{"name": "osv:status", "value": "scanned"}],
            }],
        }

        sbom = licenses.merge_sbom(packages, base)

        self.assertEqual(len(sbom["components"]), 2)
        existing = sbom["components"][0]
        self.assertEqual(existing["licenses"], [{"license": {"name": "MIT"}}])
        self.assertIn({"name": "osv:status", "value": "scanned"}, existing["properties"])
        self.assertEqual(sbom["components"][1]["licenses"], [])
        self.assertIn(
            {"name": "lux:license-status", "value": "not-declared"},
            sbom["components"][1]["properties"],
        )

    def test_scanner_public_registry_qualifier_matches_without_merging_other_sources(self):
        package = {
            "name": "example", "version": "1.2.3", "purl": "pkg:npm/example@1.2.3",
            "license": ["MIT"], "lock_entries": [],
        }
        source = "pkg:npm/example@1.2.3?source=PUBLIC_REGISTRY"
        distinct = [
            "pkg:npm/example@1.2.3?arch=arm64&source=PUBLIC_REGISTRY",
            "pkg:npm/example@1.2.3?source=PRIVATE_REGISTRY",
            "pkg:npm/example@1.2.3?source=PUBLIC_REGISTRY&source=PRIVATE_REGISTRY",
            "pkg:pypi/example@1.2.3?source=PUBLIC_REGISTRY",
        ]
        sbom = {
            "bomFormat": "CycloneDX",
            "components": [{"purl": purl} for purl in [source] + distinct],
        }

        result = licenses.merge_sbom([package], sbom)

        self.assertEqual(len(result["components"]), 5)
        self.assertEqual(result["components"][0]["purl"], source)
        self.assertEqual(result["components"][0]["licenses"], [{"license": {"name": "MIT"}}])
        for component in result["components"][1:]:
            self.assertNotIn("licenses", component)


if __name__ == "__main__":
    unittest.main()
