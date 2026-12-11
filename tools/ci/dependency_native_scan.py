import argparse
import base64
import configparser
import hashlib
import io
import json
import os
import pathlib
import re
import subprocess
import sys
import tarfile
import urllib.parse
import urllib.request

import dependency_inventory
import third_party


SOURCE = re.compile(
    r"^git\+https://(github\.com|gitlab\.freedesktop\.org)/+"
    r"([A-Za-z0-9_.-]+/[A-Za-z0-9_.-]+)@([A-Za-z0-9_./-]+)$"
)
ARCHIVE_SOURCE = re.compile(
    r"^https://github\.com/([A-Za-z0-9_.-]+/[A-Za-z0-9_.-]+)/archive/([A-Za-z0-9_./-]+)\.tar\.gz$"
)
RAW_SOURCE = re.compile(
    r"^https://raw\.githubusercontent\.com/([A-Za-z0-9_.-]+/[A-Za-z0-9_.-]+)/"
    r"([A-Za-z0-9][A-Za-z0-9_.-]*)/([A-Za-z0-9_.-]+(?:/[A-Za-z0-9_.-]+)*)$"
)
RELEASE_SOURCE = re.compile(
    r"^https://github\.com/([A-Za-z0-9_.-]+/[A-Za-z0-9_.-]+)/releases/download/"
    r"([A-Za-z0-9][A-Za-z0-9_.-]*)/([A-Za-z0-9][A-Za-z0-9_.-]*)$"
)
HELPER_TREES = {
    "vcpkg-cmake": "16b9390dfeaca6df7288ba3f827e40e48e5fc942",
    "vcpkg-cmake-config": "51befcb03097f8d19c1c59f9ec3625e69d85322a",
    "vcpkg-cmake-get-vars": "d6510f888dd526c7828f6b973349e7f30be51254",
    "vcpkg-make": "071f1ee50c003b1e6bcc1b898b8d90002170c04d",
    "vcpkg-pkgconfig-get-modules": "6845369c8cb7d3c318e8e3ae92fd2b7570a756ca",
}
AUTOMAKE_SOURCE = "https://ftpmirror.gnu.org/gnu/automake/automake-1.17.tar.gz"
AUTOMAKE_FILES = (
    ("autotools-mirror/automake", "cb0c4be349e6a3a521ee3ac85a08f60de9eb83ec",
     (("lib/ar-lib", "lib/ar-lib"), ("lib/compile", "lib/compile"))),
    ("chipp/gnu-config", "948ae97ca5703224bd3eada06b7a69f40dd15a02",
     (("lib/config.guess", "config.guess"),)),
)
SHA = re.compile(r"^[0-9a-f]{40}$")
MAX_ARCHIVE = 256 * 1024 * 1024
MAX_CONTENT = 1024 * 1024 * 1024


class SameHostRedirect(urllib.request.HTTPRedirectHandler):
    def redirect_request(self, request, fp, code, message, headers, new_url):
        original = urllib.parse.urlsplit(request.full_url)
        target = urllib.parse.urlsplit(new_url)
        if (original.scheme != "https" or target.scheme != "https"
                or original.hostname not in ("api.github.com", "gitlab.freedesktop.org")
                or target.hostname != original.hostname or target.username or target.password
                or target.port not in (None, 443)):
            return None
        return super().redirect_request(request, fp, code, message, headers, new_url)


def confirm_commit(host, repository, commit):
    if host == "github.com":
        url = f"https://api.github.com/repos/{repository}/commits/{commit}"
        token = os.environ.get("GITHUB_TOKEN")
    else:
        project = urllib.parse.quote(repository, safe="")
        url = f"https://{host}/api/v4/projects/{project}/repository/commits/{commit}"
        token = None
    headers = {"User-Agent": "lux-dependency-scan", "Accept": "application/json"}
    if token:
        headers["Authorization"] = f"Bearer {token}"
    request = urllib.request.Request(url, headers=headers)
    with urllib.request.build_opener(SameHostRedirect()).open(request, timeout=60) as response:
        body = response.read(5 * 1024 * 1024 + 1)
    if len(body) > 5 * 1024 * 1024:
        raise ValueError(f"oversized commit response for {repository}")
    result = json.loads(body)
    if not isinstance(result, dict) or result.get("sha" if host == "github.com" else "id") != commit:
        raise ValueError(f"cannot confirm commit {repository}@{commit}")


def api_json(url, token=None, pagination=False):
    headers = {"User-Agent": "lux-dependency-scan", "Accept": "application/json"}
    if token:
        headers["Authorization"] = f"Bearer {token}"
    request = urllib.request.Request(url, headers=headers)
    with urllib.request.build_opener(SameHostRedirect()).open(request, timeout=60) as response:
        body = response.read(10 * 1024 * 1024 + 1)
        next_page = response.headers.get("X-Next-Page") if pagination else None
    if pagination and next_page is None:
        raise ValueError("Git tree response lacks pagination metadata")
    if len(body) > 10 * 1024 * 1024:
        raise ValueError("oversized Git tree response")
    data = json.loads(body)
    return (data, next_page) if pagination else data


def gitlinks(host, repository, commit):
    if host == "github.com":
        data = api_json(f"https://api.github.com/repos/{repository}/git/trees/{commit}?recursive=1",
                        os.environ.get("GITHUB_TOKEN"))
        if not isinstance(data, dict) or data.get("truncated") is not False or not isinstance(data.get("tree"), list):
            raise ValueError(f"incomplete Git tree for {repository}@{commit}")
        entries = data["tree"]
    else:
        entries = []
        project = urllib.parse.quote(repository, safe="")
        for page in range(1, 101):
            url = (f"https://{host}/api/v4/projects/{project}/repository/tree"
                   f"?recursive=true&per_page=100&page={page}&ref={commit}")
            batch, next_page = api_json(url, pagination=True)
            if not isinstance(batch, list) or len(batch) > 100:
                raise ValueError(f"invalid Git tree for {repository}@{commit}")
            entries.extend(batch)
            if not next_page:
                break
            if next_page != str(page + 1) or not batch:
                raise ValueError(f"invalid Git tree pagination for {repository}@{commit}")
        else:
            raise ValueError(f"incomplete Git tree for {repository}@{commit}")
    links = {}
    for entry in entries:
        if not isinstance(entry, dict):
            raise ValueError("invalid Git tree entry")
        if entry.get("mode") != "160000":
            continue
        path, sha = entry.get("path"), entry.get("sha", entry.get("id"))
        if not isinstance(path, str) or not isinstance(sha, str) or not SHA.fullmatch(sha) or path in links:
            raise ValueError("invalid Git submodule entry")
        links[path] = sha
    return links


def submodule_declarations(data):
    with tarfile.open(fileobj=io.BytesIO(data), mode="r:gz") as archive:
        files = [member for member in archive
                 if member.isfile() and (member.name.endswith("/.gitmodules"))]
        if len(files) != 1 or len(pathlib.PurePosixPath(files[0].name).parts) != 2 or files[0].size > 1024 * 1024:
            raise ValueError("unsupported submodule configuration")
        text = archive.extractfile(files[0]).read().decode("utf-8")
    return parse_submodules(text)


def parse_submodules(text):
    config = configparser.ConfigParser(interpolation=None, strict=True)
    config.read_string(text)
    if config.defaults():
        raise ValueError("unsupported submodule defaults")
    declarations = {}
    for section in config.sections():
        if not re.fullmatch(r'submodule "[^"]+"', section):
            raise ValueError("invalid submodule section")
        path, url = config.get(section, "path", fallback=""), config.get(section, "url", fallback="")
        if not re.fullmatch(r"[A-Za-z0-9_.-]+(?:/[A-Za-z0-9_.-]+)*", path):
            raise ValueError("invalid submodule path")
        if any(part in (".", "..") for part in path.split("/")) or path in declarations:
            raise ValueError("duplicate or unsafe submodule path")
        match = re.fullmatch(r"https://(github\.com|gitlab\.freedesktop\.org)/"
                             r"([A-Za-z0-9_.-]+/[A-Za-z0-9_.-]+?)(?:\.git)?", url)
        if not match:
            raise ValueError(f"unsupported submodule URL: {url}")
        declarations[path] = match.groups()
    if not declarations:
        raise ValueError("empty submodule configuration")
    return declarations


def fetch_submodules(host, repository, commit):
    if host == "github.com":
        url = f"https://api.github.com/repos/{repository}/contents/.gitmodules?ref={commit}"
        data = api_json(url, os.environ.get("GITHUB_TOKEN"))
        key = "sha"
    else:
        project = urllib.parse.quote(repository, safe="")
        url = f"https://{host}/api/v4/projects/{project}/repository/files/.gitmodules?ref={commit}"
        data = api_json(url)
        key = "blob_id"
    if not isinstance(data, dict):
        raise ValueError(f"invalid submodule configuration for {repository}@{commit}")
    blob = data.get(key)
    if not isinstance(blob, str) or not SHA.fullmatch(blob) or data.get("encoding") != "base64":
        raise ValueError(f"invalid submodule configuration for {repository}@{commit}")
    encoded = data.get("content")
    if not isinstance(encoded, str) or len(encoded) > 2 * 1024 * 1024:
        raise ValueError("invalid submodule configuration content")
    content = base64.b64decode("".join(encoded.split()), validate=True)
    if len(content) > 1024 * 1024:
        raise ValueError("oversized submodule configuration")
    actual = hashlib.sha1(f"blob {len(content)}\0".encode() + content).hexdigest()
    if actual != blob:
        raise ValueError("submodule configuration blob checksum mismatch")
    return parse_submodules(content.decode("utf-8"))


def collect_submodules(port, root, packages, provenance, unresolved):
    declarations = root.get("submodules", {}) if root["has_submodules"] else None
    queue = [(root["name"], root["commit"], declarations, 0)]
    visited = set()
    while queue:
        name, commit, declarations, depth = queue.pop(0)
        identity = (name, commit)
        if identity in visited:
            continue
        visited.add(identity)
        if len(visited) > 256 or depth > 8:
            unresolved.append(f"{port['name']}:{port['triplet']}: submodule traversal limit exceeded")
            return
        try:
            host, repository = name.split("/", 1)
            links = gitlinks(host, repository, commit)
            if declarations is None:
                declarations = fetch_submodules(host, repository, commit) if links else {}
            if links.keys() - declarations.keys():
                raise ValueError("submodule declarations and Git tree disagree")
        except (OSError, ValueError, KeyError, TypeError, configparser.Error) as error:
            unresolved.append(f"{port['name']}:{port['triplet']}: {name}@{commit}: {error}")
            continue
        for path, child_commit in links.items():
            child_host, child_repo = declarations[path]
            try:
                confirm_commit(child_host, child_repo, child_commit)
                child_name = f"{child_host}/{child_repo}"
                child_key = (child_name, child_commit)
                packages[child_key] = {"package": {"name": child_name, "commit": child_commit}}
                provenance.append({"port": port["name"], "version": port["version"],
                                   "triplet": port["triplet"], "name": child_name,
                                   "commit": child_commit, "parent": name, "submodule_path": path})
                queue.append((child_name, child_commit, None, depth + 1))
            except (OSError, ValueError, KeyError, TypeError) as error:
                unresolved.append(f"{port['name']}:{port['triplet']}: "
                                  f"{child_host}/{child_repo}@{links.get(path, '<missing>')}: {error}")


def source_checksum(resource):
    checksums = resource.get("checksums")
    if not isinstance(checksums, list):
        raise ValueError("source has no checksum")
    values = [entry.get("checksumValue") for entry in checksums
              if isinstance(entry, dict) and entry.get("algorithm") == "SHA512"]
    if len(values) != 1 or not isinstance(values[0], str) or not re.fullmatch(r"[a-f0-9]{128}", values[0]):
        raise ValueError("source needs one SHA512 checksum")
    return values[0]


def source_details(resource):
    location = resource.get("downloadLocation")
    match = SOURCE.fullmatch(location) if isinstance(location, str) else None
    archive = ARCHIVE_SOURCE.fullmatch(location) if isinstance(location, str) else None
    if match:
        host, repository, ref = match.groups()
    elif archive:
        host = "github.com"
        repository, ref = archive.groups()
    else:
        raise ValueError(f"unsupported source: {location!r}")
    if any(part in ("", ".", "..") or part.startswith("-") for part in ref.split("/")):
        raise ValueError(f"invalid source ref: {ref}")
    return host, repository, ref, source_checksum(resource)


def resolve_commit(host, repository, ref):
    if SHA.fullmatch(ref):
        confirm_commit(host, repository, ref)
        return ref
    tag = f"refs/tags/{ref}"
    env = dict(os.environ, GIT_TERMINAL_PROMPT="0", GIT_CONFIG_NOSYSTEM="1")
    result = subprocess.run(
        ["git", "-c", "credential.helper=", "-c", "protocol.file.allow=never",
         "ls-remote", "--", f"https://{host}/{repository}.git", tag, tag + "^{}"],
        text=True, capture_output=True, check=True, timeout=60, env=env)
    refs = {}
    for line in result.stdout.splitlines():
        sha, separator, name = line.partition("\t")
        if not separator or not SHA.fullmatch(sha) or name not in (tag, tag + "^{}") or name in refs:
            raise ValueError(f"unexpected remote tag response for {repository}@{ref}")
        refs[name] = sha
    commit = refs.get(tag + "^{}", refs.get(tag))
    if not commit:
        raise ValueError(f"cannot resolve tag {repository}@{ref}")
    confirm_commit(host, repository, commit)
    return commit


def archive_url(host, repository, ref):
    quoted = urllib.parse.quote(ref, safe="")
    if host == "github.com":
        return f"https://github.com/{repository}/archive/{quoted}.tar.gz"
    name = repository.rsplit("/", 1)[1]
    return f"https://{host}/{repository}/-/archive/{quoted}/{name}-{quoted}.tar.gz"


def download(url):
    request = urllib.request.Request(url, headers={"User-Agent": "lux-dependency-scan"})
    with urllib.request.urlopen(request, timeout=120) as response:
        data = response.read(MAX_ARCHIVE + 1)
    if len(data) > MAX_ARCHIVE:
        raise ValueError(f"source archive exceeds size limit: {url}")
    return data


def archive_contents(data):
    files = {}
    root = None
    total = 0
    has_submodules = False
    with tarfile.open(fileobj=io.BytesIO(data), mode="r:gz") as archive:
        for member in archive:
            path = pathlib.PurePosixPath(member.name)
            parts = path.parts
            if not parts or path.is_absolute() or any(part in (".", "..") for part in parts):
                raise ValueError("unsafe archive path")
            if root is None:
                root = parts[0]
            if parts[0] != root:
                raise ValueError("source archive has multiple roots")
            if len(parts) == 1:
                if not member.isdir():
                    raise ValueError("source archive root is not a directory")
                continue
            relative = "/".join(parts[1:])
            if relative == ".gitmodules" or relative.endswith("/.gitmodules"):
                has_submodules = True
            if member.isdir():
                continue
            if relative in files:
                raise ValueError(f"duplicate archive path: {relative}")
            if len(files) >= 200000:
                raise ValueError("source archive contains too many files")
            if member.isfile():
                total += member.size
                if total > MAX_CONTENT:
                    raise ValueError("source archive contents exceed size limit")
                content = archive.extractfile(member)
                if content is None:
                    raise ValueError(f"cannot read archive member: {relative}")
                digest = hashlib.sha256()
                for block in iter(lambda: content.read(1024 * 1024), b""):
                    digest.update(block)
                files[relative] = ("file", bool(member.mode & 0o111), digest.hexdigest())
            elif member.issym():
                files[relative] = ("symlink", member.linkname)
            else:
                raise ValueError(f"unsupported archive member: {relative}")
    if not files:
        raise ValueError("empty source archive")
    return files, has_submodules


def verify_release_asset(resource, location, repository, ref, filename):
    checksum = source_checksum(resource)
    commit = resolve_commit("github.com", repository, ref)
    release = api_json(f"https://api.github.com/repos/{repository}/releases/tags/{ref}",
                       os.environ.get("GITHUB_TOKEN"))
    if (not isinstance(release, dict) or release.get("tag_name") != ref
            or release.get("draft") is not False or release.get("immutable") is not True
            or not isinstance(release.get("assets"), list)):
        raise ValueError(f"missing or mutable GitHub release for {repository}@{ref}")
    assets = [asset for asset in release["assets"] if isinstance(asset, dict)
              and asset.get("name") == filename and asset.get("browser_download_url") == location
              and asset.get("state") == "uploaded"]
    if len(assets) != 1:
        raise ValueError(f"GitHub release asset is missing or ambiguous: {location}")
    data = download(location)
    if hashlib.sha512(data).hexdigest() != checksum:
        raise ValueError(f"release asset SHA512 mismatch for {location}")
    if assets[0].get("digest") != f"sha256:{hashlib.sha256(data).hexdigest()}":
        raise ValueError(f"GitHub release asset digest mismatch for {location}")
    return {"name": f"github.com/{repository}", "commit": commit,
            "ref": ref, "sha512": checksum, "has_submodules": False, "archive": True}


def verify_resource(resource):
    location = resource.get("downloadLocation")
    release = RELEASE_SOURCE.fullmatch(location) if isinstance(location, str) else None
    if release:
        return verify_release_asset(resource, location, *release.groups())
    raw = RAW_SOURCE.fullmatch(location) if isinstance(location, str) else None
    if raw:
        repository, ref, file_path = raw.groups()
        if any(part in (".", "..") for part in file_path.split("/")):
            raise ValueError("invalid raw source path")
        checksum = source_checksum(resource)
        commit = resolve_commit("github.com", repository, ref)
        original = download(location)
        if hashlib.sha512(original).hexdigest() != checksum:
            raise ValueError(f"file SHA512 mismatch for {repository}@{ref}")
        if ref != commit:
            pinned_url = f"https://raw.githubusercontent.com/{repository}/{commit}/{file_path}"
            if original != download(pinned_url):
                raise ValueError(f"tag file differs from commit file for {repository}@{ref}")
        return {"name": f"github.com/{repository}", "commit": commit,
                "ref": ref, "sha512": checksum, "has_submodules": False, "archive": False}
    host, repository, ref, checksum = source_details(resource)
    commit = resolve_commit(host, repository, ref)
    original = download(archive_url(host, repository, ref))
    if hashlib.sha512(original).hexdigest() != checksum:
        raise ValueError(f"archive SHA512 mismatch for {repository}@{ref}")
    pinned = original if ref == commit else download(archive_url(host, repository, commit))
    original_contents = archive_contents(original)
    if original_contents != archive_contents(pinned):
        raise ValueError(f"tag archive differs from commit archive for {repository}@{ref}")
    return {"name": f"{host}/{repository}", "commit": commit,
            "ref": ref, "sha512": checksum, "has_submodules": original_contents[1],
            "submodules": submodule_declarations(original) if original_contents[1] else {},
            "archive": True}


def verify_port_resource(port, resource):
    if port["name"] != "vcpkg-make" or resource.get("downloadLocation") != AUTOMAKE_SOURCE:
        return [verify_resource(resource)]
    checksum = source_checksum(resource)
    original = download("https://ftp.gnu.org/gnu/automake/automake-1.17.tar.gz")
    if hashlib.sha512(original).hexdigest() != checksum:
        raise ValueError("Automake archive SHA512 mismatch")
    files, _ = archive_contents(original)
    resolved = []
    for repository, commit, paths in AUTOMAKE_FILES:
        confirm_commit("github.com", repository, commit)
        for archive_path, upstream_path in paths:
            content = download(f"https://raw.githubusercontent.com/{repository}/{commit}/{upstream_path}")
            member = files.get(archive_path)
            if (member is None or member[0] != "file"
                    or member[2] != hashlib.sha256(content).hexdigest()):
                raise ValueError(f"Automake archive file differs from pinned source: {archive_path}")
        resolved.append({"name": f"github.com/{repository}", "commit": commit,
                         "ref": commit, "sha512": checksum, "has_submodules": False})
    return resolved


def helper_source(port, spdx):
    expected = HELPER_TREES.get(port["name"])
    if not expected:
        raise ValueError("no upstream SPDX resources")
    ports = [entry for entry in spdx["packages"]
             if isinstance(entry, dict) and entry.get("SPDXID") == "SPDXRef-port"]
    if len(ports) != 1 or ports[0].get("downloadLocation") != f"git+https://github.com/Microsoft/vcpkg@{expected}":
        raise ValueError("helper SPDX tree does not match reviewed source")
    root = os.environ.get("VCPKG_ROOT")
    if not root:
        raise ValueError("VCPKG_ROOT is required to verify helper source")
    baseline = json.loads(pathlib.Path("vcpkg.json").read_text(encoding="utf-8")).get("builtin-baseline")
    if not isinstance(baseline, str) or not SHA.fullmatch(baseline):
        raise ValueError("invalid vcpkg baseline")
    def git(*args):
        return subprocess.run(["git", "-C", root, *args], check=True, capture_output=True,
                              text=True, timeout=60).stdout.strip()
    if git("rev-parse", "HEAD") != baseline:
        raise ValueError("vcpkg checkout does not match baseline")
    path = f"ports/{port['name']}"
    if git("rev-parse", f"{baseline}:{path}") != expected:
        raise ValueError("vcpkg helper tree differs from reviewed source")
    if git("status", "--porcelain", "--untracked-files=all", "--", path, "scripts"):
        raise ValueError("vcpkg helper or scripts have local changes")
    confirm_commit("github.com", "microsoft/vcpkg", baseline)
    return {"name": "github.com/microsoft/vcpkg", "commit": baseline,
            "ref": baseline, "tree": expected, "has_submodules": False}


def build_input(installed, triplet):
    ports = dependency_inventory.installed_inventory(installed)
    if not any(port["triplet"] == triplet for port in ports):
        raise ValueError(f"requested triplet {triplet} is not installed")
    packages = {}
    provenance = []
    unresolved = []
    for port in ports:
        spdx = third_party.read_json(pathlib.Path(port["spdx"]))
        resources = [entry for entry in spdx["packages"]
                     if isinstance(entry, dict)
                     and str(entry.get("SPDXID", "")).startswith("SPDXRef-resource-")]
        if port["name"] == "vcpkg-make" and not any(
                resource.get("downloadLocation") == AUTOMAKE_SOURCE for resource in resources):
            unresolved.append(f"{port['name']}:{port['triplet']}: expected Automake release is missing")
            continue
        if not resources or port["name"] == "vcpkg-make":
            try:
                resolved = helper_source(port, spdx)
            except (OSError, ValueError, subprocess.SubprocessError) as error:
                unresolved.append(f"{port['name']}:{port['triplet']}: {error}")
                continue
            provenance.append({"port": port["name"], "version": port["version"],
                               "triplet": port["triplet"], **resolved})
            key = (resolved["name"], resolved["commit"])
            packages[key] = {"package": {"name": key[0], "commit": key[1]}}
        for resource in resources:
            try:
                sources = verify_port_resource(port, resource)
            except (OSError, ValueError, subprocess.SubprocessError, tarfile.TarError, configparser.Error) as error:
                unresolved.append(f"{port['name']}:{port['triplet']}: {error}")
                continue
            for resolved in sources:
                provenance.append({"port": port["name"], "version": port["version"],
                                   "triplet": port["triplet"], **resolved})
                key = (resolved["name"], resolved["commit"])
                packages[key] = {"package": {"name": key[0], "commit": key[1]}}
                if resolved.get("archive", resolved["has_submodules"]):
                    collect_submodules(port, resolved, packages, provenance, unresolved)
    return {"results": [{"packages": list(packages.values())}]}, ports, provenance, unresolved


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--installed", type=pathlib.Path, required=True)
    parser.add_argument("--triplet", required=True)
    parser.add_argument("--output", type=pathlib.Path, required=True)
    args = parser.parse_args()
    try:
        args.output.mkdir(parents=True, exist_ok=True)
        for name in ("osv-scanner.json", "inventory.json", "provenance.json"):
            (args.output / name).unlink(missing_ok=True)
        custom, ports, provenance, unresolved = build_input(args.installed, args.triplet)
        (args.output / "osv-scanner.json").write_text(json.dumps(custom, indent=2) + "\n", encoding="utf-8")
        (args.output / "inventory.json").write_text(json.dumps(ports, indent=2) + "\n", encoding="utf-8")
        (args.output / "provenance.json").write_text(
            json.dumps({"resolved": provenance, "unresolved": unresolved}, indent=2) + "\n",
            encoding="utf-8")
        for error in unresolved:
            print(f"unscanned: {error}", file=sys.stderr)
        return 1 if unresolved else 0
    except (OSError, ValueError, KeyError, TypeError, third_party.InventoryError) as error:
        print(f"native inventory failed: {error}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
