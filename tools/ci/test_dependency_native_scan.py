import hashlib
import base64
import io
import json
import subprocess
import tarfile
import unittest
from unittest import mock
import pathlib

import dependency_native_scan as native


def archive(root, content=b"data", extra=None):
    output = io.BytesIO()
    with tarfile.open(fileobj=output, mode="w:gz") as result:
        info = tarfile.TarInfo(f"{root}/file")
        info.size = len(content)
        info.mode = 0o644
        result.addfile(info, io.BytesIO(content))
        if extra:
            info = tarfile.TarInfo(f"{root}/{extra}")
            info.size = 0
            result.addfile(info, io.BytesIO())
    return output.getvalue()


def module_archive(root, url="https://github.com/example/child.git"):
    output = io.BytesIO()
    text = f'[submodule "child"]\n path = vendor/child\n url = {url}\n'.encode()
    with tarfile.open(fileobj=output, mode="w:gz") as result:
        info = tarfile.TarInfo(f"{root}/.gitmodules")
        info.size = len(text)
        result.addfile(info, io.BytesIO(text))
    return output.getvalue()


class NativeScanTest(unittest.TestCase):
    def setUp(self):
        self.tag_archive = archive("project-tag")
        self.commit_archive = archive("project-commit")
        self.resource = {
            "downloadLocation": "git+https://github.com/example/project@v1.0",
            "checksums": [{"algorithm": "SHA512",
                           "checksumValue": hashlib.sha512(self.tag_archive).hexdigest()}]
        }

    def test_verified_tag_matches_commit_archive(self):
        with mock.patch.object(native, "resolve_commit", return_value="a" * 40), \
                mock.patch.object(native, "download", side_effect=[self.tag_archive, self.commit_archive]):
            result = native.verify_resource(self.resource)
        self.assertEqual(result["name"], "github.com/example/project")
        self.assertEqual(result["commit"], "a" * 40)
        self.assertEqual(result["ref"], "v1.0")

    def test_rejects_moved_tags_and_checksum_mismatch(self):
        with mock.patch.object(native, "resolve_commit", return_value="a" * 40), \
                mock.patch.object(native, "download", side_effect=[self.tag_archive, archive("commit", b"changed")]):
            with self.assertRaisesRegex(ValueError, "differs"):
                native.verify_resource(self.resource)
        with mock.patch.object(native, "resolve_commit", return_value="a" * 40), \
                mock.patch.object(native, "download", return_value=archive("tag", b"changed")):
            with self.assertRaisesRegex(ValueError, "SHA512 mismatch"):
                native.verify_resource(self.resource)

    def test_rejects_unsupported_source_and_missing_checksum(self):
        for location in ("git+https://evil.example/owner/repo@v1",
                         "git+https://github.com/owner/repo@../main",
                         "https://evil.example/owner/repo/archive/v1.tar.gz"):
            self.resource["downloadLocation"] = location
            with self.assertRaises(ValueError):
                native.source_details(self.resource)
        self.resource["downloadLocation"] = "git+https://github.com/owner/repo@v1"
        self.resource["checksums"] = []
        with self.assertRaises(ValueError):
            native.source_details(self.resource)

    def test_github_archive_and_immutable_file_sources(self):
        self.resource["downloadLocation"] = "https://github.com/example/project/archive/v1.0.tar.gz"
        with mock.patch.object(native, "resolve_commit", return_value="a" * 40), \
                mock.patch.object(native, "download", side_effect=[self.tag_archive, self.commit_archive]):
            self.assertEqual(native.verify_resource(self.resource)["commit"], "a" * 40)
        content = b"licence"
        self.resource["downloadLocation"] = (
            "https://raw.githubusercontent.com/example/project/" + "a" * 40 + "/COPYING"
        )
        self.resource["checksums"][0]["checksumValue"] = hashlib.sha512(content).hexdigest()
        with mock.patch.object(native, "confirm_commit") as confirm, \
                mock.patch.object(native, "download", return_value=content):
            self.assertEqual(native.verify_resource(self.resource)["commit"], "a" * 40)
            confirm.assert_called_once_with("github.com", "example/project", "a" * 40)
        with mock.patch.object(native, "confirm_commit"), \
                mock.patch.object(native, "download", return_value=b"different"):
            with self.assertRaisesRegex(ValueError, "SHA512 mismatch"):
                native.verify_resource(self.resource)

    def test_tagged_raw_source_matches_commit_file(self):
        tag = "https://raw.githubusercontent.com/example/project/v1.0/COPYING"
        commit = "a" * 40
        pinned = f"https://raw.githubusercontent.com/example/project/{commit}/COPYING"
        content = b"licence"
        self.resource["downloadLocation"] = tag
        self.resource["checksums"][0]["checksumValue"] = hashlib.sha512(content).hexdigest()
        with mock.patch.object(native, "resolve_commit", return_value=commit), \
                mock.patch.object(native, "download", side_effect=[content, content]) as download:
            self.assertEqual(native.verify_resource(self.resource)["commit"], commit)
            self.assertEqual(download.call_args_list, [mock.call(tag), mock.call(pinned)])
        with mock.patch.object(native, "resolve_commit", return_value=commit), \
                mock.patch.object(native, "download", side_effect=[content, b"different"]):
            with self.assertRaisesRegex(ValueError, "differs"):
                native.verify_resource(self.resource)

    def test_binary_release_requires_both_upstream_and_recipe_checksums(self):
        location = "https://github.com/example/project/releases/download/v1.0/build.tar.gz"
        content = b"binary archive"
        self.resource["downloadLocation"] = location
        self.resource["checksums"][0]["checksumValue"] = hashlib.sha512(content).hexdigest()
        asset = {"name": "build.tar.gz", "browser_download_url": location, "state": "uploaded",
                 "digest": "sha256:" + hashlib.sha256(content).hexdigest()}
        release = {"tag_name": "v1.0", "draft": False, "immutable": True, "assets": [asset]}
        with mock.patch.object(native, "resolve_commit", return_value="a" * 40), \
                mock.patch.object(native, "api_json", return_value=release), \
                mock.patch.object(native, "download", return_value=content):
            self.assertEqual(native.verify_resource(self.resource)["commit"], "a" * 40)
            asset["digest"] = "sha256:" + "0" * 64
            with self.assertRaisesRegex(ValueError, "digest mismatch"):
                native.verify_resource(self.resource)
            self.resource["checksums"][0]["checksumValue"] = "0" * 128
            with self.assertRaisesRegex(ValueError, "asset SHA512 mismatch"):
                native.verify_resource(self.resource)
            release["immutable"] = False
            with self.assertRaisesRegex(ValueError, "mutable"):
                native.verify_resource(self.resource)

    def test_automake_release_matches_each_used_script_to_its_commit(self):
        scripts = {
            "lib/ar-lib": b"archiver wrapper",
            "lib/compile": b"compiler wrapper",
            "lib/config.guess": b"triplet guess",
        }
        original = io.BytesIO()
        with tarfile.open(fileobj=original, mode="w:gz") as output:
            for name, contents in scripts.items():
                info = tarfile.TarInfo(f"automake-1.17/{name}")
                info.size = len(contents)
                output.addfile(info, io.BytesIO(contents))
        data = original.getvalue()
        resource = {
            "downloadLocation": native.AUTOMAKE_SOURCE,
            "checksums": [{"algorithm": "SHA512", "checksumValue": hashlib.sha512(data).hexdigest()}],
        }
        port = {"name": "vcpkg-make"}
        with mock.patch.object(native, "confirm_commit") as confirm, \
                mock.patch.object(native, "download", side_effect=[data, *scripts.values()]):
            sources = native.verify_port_resource(port, resource)
        self.assertEqual([source["name"] for source in sources],
                         ["github.com/autotools-mirror/automake", "github.com/chipp/gnu-config"])
        self.assertEqual(confirm.call_count, 2)
        with mock.patch.object(native, "confirm_commit"), \
                mock.patch.object(native, "download", side_effect=[data, b"wrong"]):
            with self.assertRaisesRegex(ValueError, "file differs"):
                native.verify_port_resource(port, resource)

    def test_reviewed_helper_requires_exact_tree_and_clean_checkout(self):
        tree = native.HELPER_TREES["vcpkg-cmake"]
        port = {"name": "vcpkg-cmake"}
        spdx = {"packages": [{"SPDXID": "SPDXRef-port",
                              "downloadLocation": f"git+https://github.com/Microsoft/vcpkg@{tree}"}]}
        baseline = "a" * 40
        responses = [subprocess.CompletedProcess([], 0, stdout=value)
                     for value in (baseline, tree, "")]
        with mock.patch.dict(native.os.environ, {"VCPKG_ROOT": "root"}), \
                mock.patch.object(native.json, "loads", return_value={"builtin-baseline": baseline}), \
                mock.patch.object(native.subprocess, "run", side_effect=responses), \
                mock.patch.object(native, "confirm_commit"):
            self.assertEqual(native.helper_source(port, spdx)["commit"], baseline)
        responses = [subprocess.CompletedProcess([], 0, stdout=value)
                     for value in (baseline, tree, " M ports/vcpkg-cmake/portfile.cmake")]
        with mock.patch.dict(native.os.environ, {"VCPKG_ROOT": "root"}), \
                mock.patch.object(native.json, "loads", return_value={"builtin-baseline": baseline}), \
                mock.patch.object(native.subprocess, "run", side_effect=responses):
            with self.assertRaisesRegex(ValueError, "local changes"):
                native.helper_source(port, spdx)
        spdx["packages"][0]["downloadLocation"] = "git+https://github.com/Microsoft/vcpkg@" + "b" * 40
        with self.assertRaisesRegex(ValueError, "reviewed"):
            native.helper_source(port, spdx)

    def test_ref_resolution_peels_annotated_tags(self):
        output = "b" * 40 + "\trefs/tags/v1\n" + "c" * 40 + "\trefs/tags/v1^{}\n"
        with mock.patch.object(native.subprocess, "run",
                               return_value=subprocess.CompletedProcess([], 0, stdout=output)) as run, \
                mock.patch.object(native, "confirm_commit") as confirm:
            self.assertEqual(native.resolve_commit("github.com", "owner/repo", "v1"), "c" * 40)
            self.assertEqual(run.call_args.kwargs["timeout"], 60)
            confirm.assert_called_once_with("github.com", "owner/repo", "c" * 40)
        with mock.patch.object(native.subprocess, "run",
                               return_value=subprocess.CompletedProcess([], 0, stdout="")):
            with self.assertRaises(ValueError):
                native.resolve_commit("github.com", "owner/repo", "v1")

    def test_commit_api_rejects_mismatched_sha(self):
        response = io.BytesIO(json.dumps({"sha": "b" * 40}).encode())
        with mock.patch.object(native.urllib.request, "build_opener") as opener:
            opener.return_value.open.return_value = response
            with self.assertRaisesRegex(ValueError, "cannot confirm commit"):
                native.confirm_commit("github.com", "owner/repo", "a" * 40)

    def test_api_redirects_never_send_credentials_to_another_host(self):
        request = native.urllib.request.Request(
            "https://api.github.com/repos/owner/repo",
            headers={"Authorization": "Bearer example"}
        )
        handler = native.SameHostRedirect()
        self.assertIsNone(handler.redirect_request(request, None, 301, "", {},
                                                  "https://evil.example/"))
        self.assertIsNone(handler.redirect_request(request, None, 301, "", {},
                                                  "http://api.github.com/"))
        redirected = handler.redirect_request(request, None, 301, "", {},
                                               "https://api.github.com/repos/new/repo")
        self.assertEqual(redirected.get_header("Authorization"), "Bearer example")

    def test_archive_marks_submodules_as_unresolved(self):
        _, submodules = native.archive_contents(archive("root", extra=".gitmodules"))
        self.assertTrue(submodules)

    def test_submodule_configuration_and_tree_are_both_required(self):
        declarations = native.submodule_declarations(module_archive("root"))
        self.assertEqual(declarations, {"vendor/child": ("github.com", "example/child")})
        with self.assertRaisesRegex(ValueError, "unsupported submodule URL"):
            native.submodule_declarations(module_archive("root", "https://evil.example/owner/repo"))
        port = {"name": "a", "version": "1", "triplet": "arm64-osx", "spdx": "a"}
        resolved = {"name": "github.com/example/project", "commit": "a" * 40,
                    "ref": "v1", "sha512": "b" * 128, "has_submodules": True,
                    "submodules": declarations}
        document = {"packages": [{"SPDXID": "SPDXRef-resource-0"}]}
        with mock.patch.object(native.dependency_inventory, "installed_inventory", return_value=[port]), \
                mock.patch.object(native.third_party, "read_json", return_value=document), \
                mock.patch.object(native, "verify_resource", return_value=resolved), \
                mock.patch.object(native, "gitlinks", side_effect=[{"vendor/child": "c" * 40}, {}]), \
                mock.patch.object(native, "confirm_commit"):
            data, _, provenance, unresolved = native.build_input(pathlib.Path("installed"), "arm64-osx")
            self.assertEqual(len(data["results"][0]["packages"]), 2)
            self.assertEqual(provenance[1]["submodule_path"], "vendor/child")
            self.assertFalse(unresolved)
        with mock.patch.object(native.dependency_inventory, "installed_inventory", return_value=[port]), \
                mock.patch.object(native.third_party, "read_json", return_value=document), \
                mock.patch.object(native, "verify_resource", return_value=resolved), \
                mock.patch.object(native, "gitlinks", return_value={"vendor/other": "c" * 40}):
            _, _, _, unresolved = native.build_input(pathlib.Path("installed"), "arm64-osx")
            self.assertIn("disagree", unresolved[0])
        resolved.update({"has_submodules": False, "archive": True, "submodules": {}})
        with mock.patch.object(native.dependency_inventory, "installed_inventory", return_value=[port]), \
                mock.patch.object(native.third_party, "read_json", return_value=document), \
                mock.patch.object(native, "verify_resource", return_value=resolved), \
                mock.patch.object(native, "gitlinks", return_value={"hidden": "c" * 40}), \
                mock.patch.object(native, "fetch_submodules", return_value={}):
            _, _, _, unresolved = native.build_input(pathlib.Path("installed"), "arm64-osx")
            self.assertIn("disagree", unresolved[0])

    def test_submodule_tree_truncation_and_nested_links_fail_closed(self):
        with mock.patch.object(native, "api_json", return_value={"truncated": True, "tree": []}):
            with self.assertRaisesRegex(ValueError, "incomplete Git tree"):
                native.gitlinks("github.com", "example/project", "a" * 40)
        with mock.patch.object(native, "api_json", return_value={"truncated": False, "tree": [
                {"mode": "160000", "path": "vendor/child", "sha": "b" * 40}
        ]}):
            self.assertEqual(native.gitlinks("github.com", "example/project", "a" * 40),
                             {"vendor/child": "b" * 40})
        with mock.patch.object(native, "api_json", side_effect=[
                ([{"mode": "100644", "path": "file"}], "2"),
                ([{"mode": "160000", "path": "child", "id": "c" * 40}], "")]):
            self.assertEqual(native.gitlinks("gitlab.freedesktop.org", "owner/repo", "a" * 40),
                             {"child": "c" * 40})
        with mock.patch.object(native, "api_json", return_value=([], "3")):
            with self.assertRaisesRegex(ValueError, "pagination"):
                native.gitlinks("gitlab.freedesktop.org", "owner/repo", "a" * 40)

    def test_nested_submodule_content_is_verified_against_git_blob(self):
        content = b'[submodule "nested"]\n path = nested\n url = https://github.com/example/nested\n'
        blob = hashlib.sha1(f"blob {len(content)}\0".encode() + content).hexdigest()
        data = {"sha": blob, "encoding": "base64", "content": base64.b64encode(content).decode()}
        with mock.patch.object(native, "api_json", return_value=data):
            self.assertEqual(native.fetch_submodules("github.com", "example/child", "a" * 40),
                             {"nested": ("github.com", "example/nested")})
        data["sha"] = "0" * 40
        with mock.patch.object(native, "api_json", return_value=data):
            with self.assertRaisesRegex(ValueError, "checksum mismatch"):
                native.fetch_submodules("github.com", "example/child", "a" * 40)

    def test_nested_submodules_are_scanned(self):
        port = {"name": "a", "version": "1", "triplet": "arm64-osx"}
        root = {"name": "github.com/example/root", "commit": "a" * 40, "has_submodules": True,
                "submodules": {"child": ("github.com", "example/child"),
                               "removed": ("github.com", "example/removed")}}
        packages, provenance, unresolved = {}, [], []
        with mock.patch.object(native, "gitlinks", side_effect=[
                {"child": "b" * 40}, {"nested": "c" * 40}, {}]), \
                mock.patch.object(native, "confirm_commit"), \
                mock.patch.object(native, "fetch_submodules",
                                  return_value={"nested": ("github.com", "example/nested")}):
            native.collect_submodules(port, root, packages, provenance, unresolved)
        self.assertEqual(len(packages), 2)
        self.assertEqual(provenance[-1]["submodule_path"], "nested")
        self.assertFalse(unresolved)

    def test_unresolved_ports_do_not_suppress_other_results(self):
        ports = [
            {"name": "a", "version": "1", "triplet": "arm64-osx", "spdx": "a"},
            {"name": "b", "version": "2", "triplet": "x64-linux", "spdx": "b"}
        ]
        documents = {
            "a": {"packages": [{"SPDXID": "SPDXRef-resource-0"}]},
            "b": {"packages": []}
        }
        resolved = {"name": "github.com/example/project", "commit": "a" * 40,
                    "ref": "v1", "sha512": "b" * 128, "has_submodules": True,
                    "submodules": {"vendor/child": ("github.com", "example/child")}}
        with mock.patch.object(native.dependency_inventory, "installed_inventory", return_value=ports), \
                mock.patch.object(native.third_party, "read_json",
                                  side_effect=lambda path: documents[str(path)]), \
                mock.patch.object(native, "verify_resource", return_value=resolved), \
                mock.patch.object(native, "gitlinks", return_value={"vendor/undeclared": "c" * 40}):
            data, inventory, provenance, unresolved = native.build_input(pathlib.Path("installed"), "arm64-osx")
            self.assertEqual(len(data["results"][0]["packages"]), 1)
            self.assertEqual(inventory, ports)
            self.assertEqual(provenance[0]["triplet"], "arm64-osx")
            self.assertTrue(any("a:arm64-osx" in item and "submodule" in item for item in unresolved))
            self.assertTrue(any("b:x64-linux" in item for item in unresolved))
            with self.assertRaisesRegex(ValueError, "not installed"):
                native.build_input(pathlib.Path("installed"), "wasm32-emscripten")


if __name__ == "__main__":
    unittest.main()
