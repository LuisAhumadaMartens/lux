import datetime
import json
import pathlib
import sys
import tempfile
import unittest
from unittest import mock

import dependency_scan


class DependencyScanTest(unittest.TestCase):
    def setUp(self):
        self.path = pathlib.Path("tools/design/package-lock.json").resolve()
        self.package = {
            "package": {
                "name": "example", "version": "1.0", "ecosystem": "npm",
                "purl": "pkg:npm/example@1.0"
            },
            "vulnerabilities": [{"id": "GHSA-example"}],
            "groups": [{"ids": ["GHSA-example"], "max_severity": "7.0"}]
        }
        self.report = {"results": [{
            "source": {"path": str(self.path)}, "packages": [self.package]
        }]}

    def test_severity_and_missing_score(self):
        _, blocked, _ = dependency_scan.assess(self.report, [self.path], set())
        self.assertEqual(len(blocked), 1)
        self.package["groups"][0]["max_severity"] = "6.9"
        self.assertFalse(dependency_scan.assess(self.report, [self.path], set())[1])
        self.package["vulnerabilities"][0]["database_specific"] = {"severity": "HIGH"}
        self.assertTrue(dependency_scan.assess(self.report, [self.path], set())[1])
        del self.package["vulnerabilities"][0]["database_specific"]
        for value in ("NaN", "11", None):
            self.package["groups"][0]["max_severity"] = value
            self.assertTrue(dependency_scan.assess(self.report, [self.path], set())[1])
        self.package["groups"] = []
        self.assertTrue(dependency_scan.assess(self.report, [self.path], set())[1])

    def test_exemption_is_exact_package_version_and_advisory(self):
        key = ("npm", "example", "1.0", "GHSA-example")
        self.assertFalse(dependency_scan.assess(self.report, [self.path], {key})[1])
        self.package["package"]["version"] = "1.1"
        self.assertTrue(dependency_scan.assess(self.report, [self.path], {key})[1])

    def test_missing_input_and_malformed_result_fail(self):
        with self.assertRaises(dependency_scan.ScanError):
            dependency_scan.assess(self.report, [self.path, pathlib.Path("missing")], set())
        del self.package["package"]["purl"]
        with self.assertRaises(dependency_scan.ScanError):
            dependency_scan.assess(self.report, [self.path], set())

    def test_git_commit_findings_and_invalid_commits(self):
        self.package["package"] = {
            "name": "github.com/example/action", "version": "", "ecosystem": "GIT",
            "commit": "a" * 40
        }
        _, blocked, components = dependency_scan.assess(self.report, [self.path], set())
        self.assertTrue(blocked)
        self.assertEqual(components[0]["purl"], "pkg:github/example/action@" + "a" * 40)
        global_exemption = {("GIT", "github.com/example/action", "a" * 40, "GHSA-example")}
        self.assertTrue(dependency_scan.assess(self.report, [self.path], global_exemption)[1])
        self.package["package"]["commit"] = "main"
        with self.assertRaises(dependency_scan.ScanError):
            dependency_scan.assess(self.report, [self.path], set())
        self.package["package"]["name"] = "gitlab.freedesktop.org/freetype/freetype"
        self.package["package"]["commit"] = "b" * 40
        _, blocked, components = dependency_scan.assess(self.report, [self.path], set())
        self.assertTrue(blocked)
        self.assertEqual(components[0]["purl"],
                         "pkg:generic/gitlab.freedesktop.org/freetype/freetype@" + "b" * 40)

    def test_custom_scan_rejects_missing_package(self):
        with tempfile.TemporaryDirectory(dir=".") as directory:
            output = pathlib.Path(directory)
            input_path = output / "osv-scanner.json"
            input_path.write_text(json.dumps({"results": [{"packages": [
                {"package": {"name": "missing", "version": "1.0", "ecosystem": "npm"}}
            ]}]}), encoding="utf-8")
            self.report["results"][0]["source"]["path"] = str(input_path.resolve())
            (output / "results.json").write_text(json.dumps(self.report), encoding="utf-8")
            with mock.patch("dependency_scan.subprocess.run", return_value=mock.Mock(returncode=1)):
                with self.assertRaises(dependency_scan.ScanError):
                    dependency_scan.scan("scanner", [input_path], set(), output, custom=True)

    def test_native_scan_does_not_apply_cross_triplet_git_exemptions(self):
        git = ("GIT", "github.com/example/project", "a" * 40, "CVE-1")
        npm = ("npm", "example", "1.0", "GHSA-1")
        with tempfile.TemporaryDirectory(dir=".") as directory, \
                mock.patch.object(sys, "argv", ["dependency_scan.py", "--scanner", "scanner",
                           "--output", directory, "--exemptions", "exemptions.json",
                           "--no-git-exemptions", "--custom", "source.json"]), \
                mock.patch.object(dependency_scan, "load_exemptions", return_value={git, npm}), \
                mock.patch.object(dependency_scan, "scan", return_value=False) as scan:
            self.assertEqual(dependency_scan.main(), 0)
            self.assertEqual(scan.call_args.args[2], {npm})

    def test_exemptions_require_reason_and_unexpired_date(self):
        with tempfile.TemporaryDirectory(dir=".") as directory:
            path = pathlib.Path(directory) / "exemptions.json"
            entry = {
                "ecosystem": "npm", "name": "example", "version": "1.0",
                "id": "GHSA-example", "reason": "The vulnerable feature is not used",
                "expires": "2027-01-01"
            }
            path.write_text(json.dumps([entry]), encoding="utf-8")
            self.assertEqual(len(dependency_scan.load_exemptions(path, datetime.date(2026, 12, 1))), 1)
            with self.assertRaises(dependency_scan.ScanError):
                dependency_scan.load_exemptions(path, datetime.date(2027, 1, 2))
            entry["reason"] = "accepted"
            path.write_text(json.dumps([entry]), encoding="utf-8")
            with self.assertRaises(dependency_scan.ScanError):
                dependency_scan.load_exemptions(path, datetime.date(2026, 12, 1))

    def test_scanner_errors_are_not_ignored(self):
        with tempfile.TemporaryDirectory(dir=".") as directory:
            output = pathlib.Path(directory)
            (output / "results.json").write_text(json.dumps(self.report), encoding="utf-8")
            for code in (2, 127, 128):
                with mock.patch("dependency_scan.subprocess.run", return_value=mock.Mock(returncode=code)):
                    with self.assertRaises(dependency_scan.ScanError):
                        dependency_scan.scan("scanner", [self.path], set(), output)
            with mock.patch("dependency_scan.subprocess.run", return_value=mock.Mock(returncode=0)):
                with self.assertRaises(dependency_scan.ScanError):
                    dependency_scan.scan("scanner", [self.path], set(), output)
            self.package["groups"][0]["max_severity"] = "6.0"
            (output / "results.json").write_text(json.dumps(self.report), encoding="utf-8")
            with mock.patch("dependency_scan.subprocess.run", return_value=mock.Mock(returncode=1)):
                self.assertFalse(dependency_scan.scan("scanner", [self.path], set(), output))
            sbom = json.loads((output / "lockfiles.cdx.json").read_text(encoding="utf-8"))
            self.assertEqual(sbom["components"][0]["purl"], "pkg:npm/example@1.0")

    def test_native_shared_commit_requires_every_use(self):
        commit = "a" * 40
        name = "github.com/example/project"
        features = ("core", "tls")
        uses = {(name, commit): {
            ("first", "1.0", "arm64-osx", features),
            ("second", "2.0", "x64-linux", ("core",))
        }}
        self.package["package"] = {"name": name, "commit": commit, "ecosystem": "GIT"}
        global_exemption = {("GIT", name, commit, "GHSA-example")}
        first = ("GHSA-example", name, commit, "first", "1.0", "arm64-osx", features)
        second = ("GHSA-example", name, commit, "second", "2.0", "x64-linux", ("core",))
        _, blocked, _ = dependency_scan.assess(self.report, [self.path], global_exemption, (uses, {first}))
        self.assertEqual(len(blocked), 1)
        self.assertIn("second@2.0:x64-linux features=core", blocked[0])
        self.assertFalse(dependency_scan.assess(self.report, [self.path], global_exemption,
                                                (uses, {first, second}))[1])
        uses[(name, commit)].add(("first", "1.0", "x64-linux", features))
        _, blocked, _ = dependency_scan.assess(self.report, [self.path], global_exemption,
                                               (uses, {first, second}))
        self.assertIn("first@1.0:x64-linux", blocked[0])
        uses[(name, commit)].remove(("first", "1.0", "x64-linux", features))
        uses[(name, commit)].remove(("first", "1.0", "arm64-osx", features))
        uses[(name, commit)].add(("first", "1.0", "arm64-osx", ("core",)))
        self.assertIn("features=core", dependency_scan.assess(
            self.report, [self.path], global_exemption, (uses, {first, second}))[1][0])
        uses[(name, commit)] = {("first", "1.1", "arm64-osx", features)}
        self.assertIn("first@1.1", dependency_scan.assess(
            self.report, [self.path], global_exemption, (uses, {first}))[1][0])
        uses[(name, commit)] = {("first", "1.0", "arm64-osx", features)}
        self.package["vulnerabilities"][0]["id"] = "GHSA-other"
        self.package["groups"][0]["ids"] = ["GHSA-other"]
        self.assertTrue(dependency_scan.assess(self.report, [self.path], global_exemption,
                                               (uses, {first}))[1])
        with self.assertRaisesRegex(dependency_scan.ScanError, "lacks native provenance"):
            dependency_scan.assess(self.report, [self.path], set(), ({}, {first, second}))

    def test_native_exemptions_require_exact_source_evidence_and_expiry(self):
        entry = {
            "id": "GHSA-example", "name": "github.com/example/project", "commit": "a" * 40,
            "port": "first", "version": "1.0", "triplet": "arm64-osx",
            "features": ["tls", "core"], "reason": "The vulnerable feature is disabled",
            "expires": "2027-01-01", "evidence": "build/verified-feature-output"
        }
        path = pathlib.Path("native-exemptions.json")
        today = datetime.date(2026, 12, 1)
        def load(entries):
            with mock.patch.object(pathlib.Path, "read_text", return_value=json.dumps(entries)):
                return dependency_scan.load_native_exemptions(path, today)
        loaded = load([entry])
        self.assertIn(("GHSA-example", entry["name"], entry["commit"], "first", "1.0",
                       "arm64-osx", ("core", "tls")), loaded)
        for field, value in (("evidence", ""), ("reason", "accepted"),
                             ("expires", "2026-11-30"), ("commit", "main"),
                             ("features", ["core", "core"]), ("features", ["tls"])):
            invalid = dict(entry, **{field: value})
            with self.subTest(field=field, value=value), self.assertRaises(dependency_scan.ScanError):
                load([invalid])
        with self.assertRaisesRegex(dependency_scan.ScanError, "duplicate"):
            load([entry, dict(entry, features=["core", "tls"])])
        self.package["package"] = {"name": entry["name"], "commit": "b" * 40, "ecosystem": "GIT"}
        uses = {(entry["name"], "b" * 40): {("first", "1.0", "arm64-osx", ("core", "tls"))}}
        self.assertTrue(dependency_scan.assess(self.report, [self.path], set(), (uses, loaded))[1])

    def test_native_provenance_must_cover_inventory_and_scanner_input(self):
        name, commit = "github.com/example/project", "a" * 40
        ports = [
            {"name": "first", "version": "1", "triplet": "arm64-osx", "features": ["core"]},
            {"name": "second", "version": "2", "triplet": "x64-linux", "features": ["core", "tls"]}
        ]
        resolved = [
            {"port": port["name"], "version": port["version"], "triplet": port["triplet"],
             "name": name, "commit": commit} for port in ports
        ]
        custom = {"results": [{"packages": [{"package": {"name": name, "commit": commit}}]}]}
        provenance = {"resolved": resolved, "unresolved": []}
        def load():
            contents = {
                "inventory.json": json.dumps(ports), "provenance.json": json.dumps(provenance),
                "input.json": json.dumps(custom)
            }
            with mock.patch.object(pathlib.Path, "read_text", lambda path, **_: contents[str(path)]):
                return dependency_scan.native_uses(pathlib.Path("inventory.json"),
                                                   pathlib.Path("provenance.json"),
                                                   [pathlib.Path("input.json")])
        self.assertEqual(len(load()[(name, commit)]), 2)
        provenance["unresolved"] = ["first:arm64-osx: unknown source"]
        with self.assertRaisesRegex(dependency_scan.ScanError, "incomplete"):
            load()
        provenance["unresolved"] = []
        provenance["resolved"] = resolved[:1]
        with self.assertRaisesRegex(dependency_scan.ScanError, "every installed port"):
            load()
        provenance["resolved"] = resolved
        custom["results"][0]["packages"].append({"package": {"name": name, "commit": "b" * 40}})
        with self.assertRaisesRegex(dependency_scan.ScanError, "scanner input"):
            load()
        custom["results"][0]["packages"].pop()
        ports[0]["features"] = ["tls"]
        with self.assertRaisesRegex(dependency_scan.ScanError, "features"):
            load()
        ports[0]["features"] = ["core"]
        provenance["resolved"] = [dict(resolved[0], version="3"), resolved[1]]
        with self.assertRaisesRegex(dependency_scan.ScanError, "does not match inventory"):
            load()
        provenance["resolved"] = resolved
        ports.append(dict(ports[0], version="3"))
        with self.assertRaisesRegex(dependency_scan.ScanError, "duplicate native inventory"):
            load()

    def test_scoped_native_exemptions_integrate_with_custom_scan(self):
        name, commit = "github.com/example/project", "a" * 40
        self.package["package"] = {"name": name, "commit": commit, "ecosystem": "GIT"}
        custom = {"results": [{"packages": [{"package": {"name": name, "commit": commit}}]}]}
        uses = {(name, commit): {("first", "1.0", "arm64-osx", ("core",))}}
        exemption = ("GHSA-example", name, commit, "first", "1.0", "arm64-osx", ("core",))
        def read(path, **_):
            return json.dumps(custom if path == self.path else self.report)
        with mock.patch.object(pathlib.Path, "read_text", read), \
                mock.patch.object(pathlib.Path, "write_text"), \
                mock.patch("dependency_scan.subprocess.run", return_value=mock.Mock(returncode=1)):
            self.assertFalse(dependency_scan.scan("scanner", [self.path], set(), pathlib.Path("."),
                                                  custom=True, native=(uses, {exemption})))
            self.assertTrue(dependency_scan.scan("scanner", [self.path], set(), pathlib.Path("."),
                                                 custom=True, native=(uses, set())))

    def test_native_cli_rejects_incomplete_or_conflicting_options(self):
        for flags in (["--native-inventory", "inventory.json"],
                      ["--native-inventory", "inventory.json", "--native-provenance", "provenance.json",
                       "--native-exemptions", "native.json", "--custom", "--no-git-exemptions"]):
            with mock.patch.object(sys, "argv", ["dependency_scan.py", "--scanner", "scanner",
                           "--output", ".", "--exemptions", "exemptions.json", *flags, "source.json"]), \
                    mock.patch.object(pathlib.Path, "unlink"), \
                    mock.patch.object(dependency_scan, "load_exemptions", return_value=set()), \
                    mock.patch.object(dependency_scan, "scan") as scan:
                self.assertEqual(dependency_scan.main(), 2)
                scan.assert_not_called()


if __name__ == "__main__":
    unittest.main()
