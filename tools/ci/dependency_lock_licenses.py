import argparse
import base64
import binascii
import concurrent.futures
import hashlib
import hmac
import io
import json
import pathlib
import re
import sys
import tarfile
import time
import urllib.error
import urllib.parse
import urllib.request

import yaml


class InventoryError(Exception):
    pass


LICENSE_EVIDENCE = {
    ("khroma", "2.1.0"): {
        "archive_sha256": "8963d209f3a682374d7f7e45e5fa361a58fc060c8528df6656fae0fc7c508110",
        "file": "package/license",
        "file_sha256": "66b333b0f66759a0b710459e03f7029abe17f4358114a128d2c972e642961b49",
        "license": "MIT",
    },
    ("svg-tags", "1.0.0"): {
        "archive_sha256": "910d8e7b8ea8e1b944c7cf6410934d4461e0ed87bbdf075fa331ea6e266fbe2e",
        "file": "package/LICENSE",
        "file_sha256": "4fa26a349d96c6bf268296011d84a70d18a1e85dfbef9a3c3f785c97e28d1f5d",
        "license": "MIT",
    },
}


def npm_name_from_path(path):
    name = path.rsplit("node_modules/", 1)[-1].lstrip("/")
    if not name:
        raise InventoryError(f"cannot determine package name from lock entry: {path}")
    return name


def npm_purl(name, version):
    return f"pkg:npm/{urllib.parse.quote(name, safe='/-._')}@{urllib.parse.quote(version, safe='-._+')}"


def pypi_name(name):
    return re.sub(r"[-_.]+", "-", name).lower()


def pypi_purl(name, version):
    return f"pkg:pypi/{urllib.parse.quote(pypi_name(name), safe='-._')}@{urllib.parse.quote(version, safe='-._+')}"


def license_values(value):
    if isinstance(value, str):
        return [value.strip()] if value.strip() else []
    if isinstance(value, dict):
        kind = value.get("type")
        return [kind.strip()] if isinstance(kind, str) and kind.strip() else []
    if isinstance(value, list):
        result = []
        for item in value:
            result.extend(license_values(item))
        return sorted(set(result))
    return []


def add_package(packages, name, version, ecosystem, lockfile, entry, source,
                integrity, local_license=None):
    if not isinstance(name, str) or not name.strip():
        raise InventoryError(f"missing package name in {lockfile}:{entry}")
    if not isinstance(version, str) or not version.strip():
        raise InventoryError(f"missing locked version for {name} in {lockfile}:{entry}")
    name = name.strip()
    version = version.strip()
    key = ecosystem, name, version
    package = packages.setdefault(key, {
        "name": name,
        "version": version,
        "ecosystem": ecosystem,
        "purl": npm_purl(name, version) if ecosystem == "npm" else pypi_purl(name, version),
        "lock_entries": [],
        "lock_licenses": [],
    })
    lock_entry = {
        "file": str(lockfile),
        "entry": entry,
        "source": source if isinstance(source, str) else None,
        "integrity": integrity if isinstance(integrity, str) else None,
    }
    package["lock_entries"].append(lock_entry)
    package["lock_licenses"].extend(license_values(local_license))


def npm_lock_packages(path):
    try:
        data = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as error:
        raise InventoryError(f"cannot read npm lockfile {path}: {error}") from error
    packages = data.get("packages")
    if not isinstance(packages, dict):
        raise InventoryError(f"npm lockfile lacks packages map: {path}")
    result = {}
    for entry, metadata in packages.items():
        if not entry:
            continue
        if not isinstance(metadata, dict):
            raise InventoryError(f"invalid npm lock entry: {path}:{entry}")
        if metadata.get("link") is True:
            continue
        name = metadata.get("name") or npm_name_from_path(entry)
        version = metadata.get("version")
        if version is None:
            raise InventoryError(f"npm lock entry lacks version: {path}:{entry}")
        add_package(result, name, version, "npm", path, entry,
                    metadata.get("resolved"), metadata.get("integrity"),
                    metadata.get("license"))
    return result


def pnpm_key_package(key):
    base = key.split("(", 1)[0].lstrip("/")
    separator = base.rfind("@")
    if separator <= 0 or separator == len(base) - 1:
        raise InventoryError(f"invalid pnpm package key: {key}")
    name, version = base[:separator], base[separator + 1:]
    if "@npm:" in name:
        name = name.split("@npm:", 1)[1]
    return name, version


def pnpm_lock_packages(path):
    try:
        documents = list(yaml.safe_load_all(path.read_text(encoding="utf-8")))
    except (OSError, yaml.YAMLError) as error:
        raise InventoryError(f"cannot read pnpm lockfile {path}: {error}") from error
    if not documents:
        raise InventoryError(f"pnpm lockfile has no documents: {path}")
    result = {}
    for document in documents:
        if not isinstance(document, dict):
            raise InventoryError(f"invalid pnpm lock document: {path}")
        package_map = document.get("packages", {})
        if not isinstance(package_map, dict):
            raise InventoryError(f"pnpm lock document lacks packages map: {path}")
        for key, metadata in package_map.items():
            if not isinstance(key, str) or not isinstance(metadata, dict):
                raise InventoryError(f"invalid pnpm lock entry: {path}:{key}")
            name, version = pnpm_key_package(key)
            name = metadata.get("name") or name
            resolution = metadata.get("resolution", {})
            if not isinstance(resolution, dict):
                raise InventoryError(f"invalid pnpm resolution: {path}:{key}")
            add_package(result, name, version, "npm", path, key,
                        resolution.get("tarball"), resolution.get("integrity"),
                        metadata.get("license"))
    if not result:
        raise InventoryError(f"pnpm lockfile contains no package entries: {path}")
    return result


def requirements_packages(path):
    result = {}
    requirement = re.compile(r"^([A-Za-z0-9][A-Za-z0-9._-]*)==([^\s;\\[]+)(?:\s+.*)?$")
    try:
        lines = path.read_text(encoding="utf-8").splitlines()
    except OSError as error:
        raise InventoryError(f"cannot read requirements file {path}: {error}") from error
    for number, line in enumerate(lines, 1):
        stripped = line.strip()
        if not stripped or stripped.startswith("#"):
            continue
        match = requirement.fullmatch(stripped)
        if not match:
            raise InventoryError(
                f"requirements entry is not an exact version pin: {path}:{number}")
        name, version = match.groups()
        add_package(result, name, version, "pypi", path, str(number), None, None)
    if not result:
        raise InventoryError(f"requirements file contains no pinned packages: {path}")
    return result


def lockfile_packages(paths):
    packages = {}
    for path in paths:
        if path.name in ("package-lock.json", "npm-shrinkwrap.json"):
            parsed = npm_lock_packages(path)
        elif path.name == "pnpm-lock.yaml":
            parsed = pnpm_lock_packages(path)
        elif path.name.endswith(".txt") and "requirements" in path.name:
            parsed = requirements_packages(path)
        else:
            raise InventoryError(f"unsupported lockfile: {path}")
        for key, package in parsed.items():
            current = packages.setdefault(key, package)
            if current is not package:
                current["lock_entries"].extend(package["lock_entries"])
                current["lock_licenses"].extend(package["lock_licenses"])
    return sorted(packages.values(),
                  key=lambda item: (item["ecosystem"], item["name"].lower(), item["version"]))


def metadata_url(package):
    name = package["name"]
    version = package["version"]
    if package["ecosystem"] == "npm":
        return "https://registry.npmjs.org/" + urllib.parse.quote(name, safe="") + "/" + urllib.parse.quote(version, safe="")
    return (
        "https://pypi.org/pypi/"
        + urllib.parse.quote(name, safe="")
        + "/"
        + urllib.parse.quote(version, safe="")
        + "/json"
    )


def fetch_json(url):
    request = urllib.request.Request(
        url,
        headers={"Accept": "application/json", "User-Agent": "Lux-dependency-inventory/1.0"},
    )
    for attempt in range(4):
        try:
            with urllib.request.urlopen(request, timeout=30) as response:
                return json.load(response)
        except urllib.error.HTTPError as error:
            if error.code not in (429, 500, 502, 503, 504) or attempt == 3:
                raise
        except (urllib.error.URLError, TimeoutError):
            if attempt == 3:
                raise
        time.sleep(min(2 ** attempt, 4))


def fetch_archive(url):
    request = urllib.request.Request(
        url, headers={"User-Agent": "Lux-dependency-inventory/1.0"})
    with urllib.request.urlopen(request, timeout=30) as response:
        content = response.read(10 * 1024 * 1024 + 1)
    if len(content) > 10 * 1024 * 1024:
        raise InventoryError("license evidence archive exceeds size limit")
    return content


def verified_license_evidence(package, archive_fetcher):
    evidence = LICENSE_EVIDENCE.get((package["name"], package["version"]))
    source = package.get("registry_source")
    if not evidence or package["ecosystem"] != "npm" or not source:
        return None
    if urllib.parse.urlparse(source).scheme != "https" or (
            urllib.parse.urlparse(source).hostname != "registry.npmjs.org"):
        raise InventoryError("license evidence archive is not from the npm registry")
    if package.get("integrity_matches_registry") is not True:
        raise InventoryError("license evidence requires matching lock and registry integrity")
    content = archive_fetcher(source)
    if hashlib.sha256(content).hexdigest() != evidence["archive_sha256"]:
        raise InventoryError("license evidence archive checksum mismatch")
    integrities = {entry.get("integrity") for entry in package["lock_entries"]
                   if entry.get("integrity")}
    if not integrities:
        raise InventoryError("license evidence lacks lockfile integrity")
    for integrity in integrities:
        matched = False
        for token in integrity.split():
            algorithm, separator, encoded = token.partition("-")
            if not separator or algorithm not in ("sha256", "sha384", "sha512"):
                continue
            try:
                expected = base64.b64decode(encoded, validate=True)
            except (binascii.Error, ValueError):
                continue
            digest = hashlib.new(algorithm, content).digest()
            if hmac.compare_digest(digest, expected):
                matched = True
        if not matched:
            raise InventoryError("license evidence archive does not match lockfile integrity")
    with tarfile.open(fileobj=io.BytesIO(content), mode="r:gz") as archive:
        members = [member for member in archive.getmembers()
                   if member.name == evidence["file"]]
        if len(members) != 1 or not members[0].isfile() or members[0].size > 65536:
            raise InventoryError("license evidence file missing or invalid")
        handle = archive.extractfile(members[0])
        if handle is None or hashlib.sha256(handle.read()).hexdigest() != evidence["file_sha256"]:
            raise InventoryError("license evidence file checksum mismatch")
    return {
        "license": evidence["license"],
        "archive_url": source,
        "archive_sha256": evidence["archive_sha256"],
        "path": evidence["file"],
        "file_sha256": evidence["file_sha256"],
    }


def npm_metadata_fields(package, data):
    if data.get("name", "").lower() != package["name"].lower():
        raise InventoryError(f"registry package name mismatch for {package['name']}@{package['version']}")
    if data.get("version") != package["version"]:
        raise InventoryError(f"registry version mismatch for {package['name']}@{package['version']}")
    dist = data.get("dist") if isinstance(data.get("dist"), dict) else {}
    licenses = license_values(data.get("license"))
    return {
        "licenses": licenses,
        "registry_source": dist.get("tarball"),
        "registry_integrity": dist.get("integrity"),
        "project_source": data.get("repository"),
    }


def pypi_metadata_fields(package, data):
    info = data.get("info") if isinstance(data.get("info"), dict) else {}
    if pypi_name(info.get("name", "")) != pypi_name(package["name"]):
        raise InventoryError(f"registry package name mismatch for {package['name']}@{package['version']}")
    if info.get("version") != package["version"]:
        raise InventoryError(f"registry version mismatch for {package['name']}@{package['version']}")
    licenses = license_values(info.get("license"))
    license_source = "registry-license-field"
    if not licenses:
        classifiers = info.get("classifiers", [])
        if isinstance(classifiers, list):
            licenses = sorted({
                classifier for classifier in classifiers
                if isinstance(classifier, str) and classifier.startswith("License :: ")
            })
            if licenses:
                license_source = "registry-license-classifier"
    project_urls = info.get("project_urls")
    if not isinstance(project_urls, dict):
        project_urls = {}
    source = next(
        (value for key, value in project_urls.items()
         if key.lower() in ("source", "source code", "repository", "repository url")
         and isinstance(value, str) and value),
        info.get("home_page"),
    )
    files = []
    for item in data.get("urls", []):
        if not isinstance(item, dict):
            continue
        files.append({
            "filename": item.get("filename"),
            "url": item.get("url"),
            "sha256": item.get("digests", {}).get("sha256")
            if isinstance(item.get("digests"), dict) else None,
        })
    return {
        "licenses": licenses,
        "license_source_kind": license_source,
        "registry_source": source,
        "registry_integrity": None,
        "artifacts": files,
        "project_urls": project_urls,
    }


def resolve_package(package, fetcher=fetch_json, archive_fetcher=fetch_archive):
    url = metadata_url(package)
    result = dict(package)
    result["registry_metadata_url"] = url
    try:
        metadata = fetcher(url)
    except (urllib.error.URLError, TimeoutError, ConnectionError,
            json.JSONDecodeError, UnicodeDecodeError) as error:
        result.update({
            "licenses": [],
            "registry_source": None,
            "registry_integrity": None,
            "registry_error": f"{type(error).__name__}: {error}",
        })
    else:
        fields = (
            npm_metadata_fields(package, metadata)
            if package["ecosystem"] == "npm"
            else pypi_metadata_fields(package, metadata)
        )
        result.update(fields)
        result["registry_error"] = None
    lock_integrities = sorted({
        entry["integrity"] for entry in package["lock_entries"]
        if entry.get("integrity")
    })
    registry_integrity = result.get("registry_integrity")
    integrity_matches = None
    if lock_integrities and registry_integrity:
        integrity_matches = all(
            integrity == registry_integrity for integrity in lock_integrities)
    result["integrity_matches_registry"] = integrity_matches
    source = next(
        (entry["source"] for entry in package["lock_entries"] if entry.get("source")),
        None,
    ) or result.get("registry_source")
    result["source"] = source
    registry_licenses = result.get("licenses", [])
    lock_sources = [
        entry["source"] for entry in package["lock_entries"] if entry.get("source")
    ]
    source_trusted = package["ecosystem"] == "pypi" or not lock_sources
    if package["ecosystem"] == "npm" and lock_sources:
        registry_sources = all(
            urllib.parse.urlparse(item).hostname == "registry.npmjs.org"
            for item in lock_sources
        )
        source_trusted = (
            integrity_matches is not False
            and (registry_sources or integrity_matches is True)
        )
    result["license_evidence"] = None
    result["license_evidence_error"] = None
    if registry_licenses and source_trusted:
        result["license"] = registry_licenses
        result["license_source"] = url
        result["license_status"] = "registry"
    else:
        local_licenses = sorted(set(package["lock_licenses"]))
        result["license"] = local_licenses
        local_license_sources = sorted({
                entry["file"] for entry in package["lock_entries"]
                if entry.get("file") and entry.get("file").endswith("package-lock.json")
            })
        result["license_source"] = "; ".join(local_license_sources) or None
        if local_licenses:
            result["license_status"] = "lockfile"
        elif result.get("registry_error"):
            result["license_status"] = "registry-unavailable"
        elif not source_trusted:
            result["license_status"] = "registry-source-unverified"
        else:
            result["license_status"] = "not-declared"
        if not local_licenses and not result.get("registry_error") and source_trusted:
            try:
                evidence = verified_license_evidence(result, archive_fetcher)
            except (urllib.error.URLError, TimeoutError, ConnectionError,
                    tarfile.TarError, OSError, InventoryError) as error:
                result["license_evidence_error"] = f"{type(error).__name__}: {error}"
            else:
                if evidence:
                    result["license"] = [evidence["license"]]
                    result["license_source"] = (
                        f'{evidence["archive_url"]}#{evidence["path"]}')
                    result["license_status"] = "verified-tarball"
                    result["license_evidence"] = evidence
    result["licenses"] = result["license"]
    result["lock_licenses"] = sorted(set(package["lock_licenses"]))
    if package["ecosystem"] == "pypi" and "artifacts" not in result:
        result["artifacts"] = []
    return result


def resolve_inventory(packages, fetcher=fetch_json, workers=4):
    with concurrent.futures.ThreadPoolExecutor(max_workers=min(workers, 4)) as pool:
        return sorted(
            pool.map(lambda package: resolve_package(package, fetcher), packages),
            key=lambda item: (item["ecosystem"], item["name"].lower(), item["version"]),
        )


def summary_for(packages):
    summary = {"total": len(packages), "licenses_reported": 0, "license_unknown": 0,
               "ecosystems": {}}
    for package in packages:
        ecosystem = package["ecosystem"]
        counts = summary["ecosystems"].setdefault(
            ecosystem, {"total": 0, "licenses_reported": 0, "license_unknown": 0})
        counts["total"] += 1
        if package["license"]:
            summary["licenses_reported"] += 1
            counts["licenses_reported"] += 1
        else:
            summary["license_unknown"] += 1
            counts["license_unknown"] += 1
    return summary


def inventory_problems(packages):
    problems = []
    for package in packages:
        identity = f'{package["ecosystem"]} {package["name"]}@{package["version"]}'
        if package.get("registry_error"):
            problems.append(f'{identity}: registry metadata unavailable: {package["registry_error"]}')
        if package.get("integrity_matches_registry") is False:
            problems.append(f"{identity}: lockfile and registry integrity mismatch")
        if not package.get("license"):
            detail = package.get("license_evidence_error") or package.get("license_status")
            problems.append(f"{identity}: unresolved license: {detail}")
    return problems


def cyclonedx_license_entries(values):
    return [{"license": {"name": value}} for value in values]


def package_properties(package):
    properties = []
    for key, value in (
        ("lux:registry-metadata", package.get("registry_metadata_url")),
        ("lux:license-source", package.get("license_source")),
        ("lux:license-status", package.get("license_status")),
        ("lux:source", package.get("source")),
        ("lux:integrity-matches-registry",
         str(package.get("integrity_matches_registry", False)).lower()),
    ):
        if isinstance(value, str) and value:
            properties.append({"name": key, "value": value})
    for entry in package.get("lock_entries", []):
        properties.append({"name": "lux:lockfile", "value": entry["file"]})
        properties.append({"name": "lux:lock-entry", "value": entry["entry"]})
        if entry.get("integrity"):
            properties.append({"name": "lux:integrity", "value": entry["integrity"]})
    unique = {(item["name"], item["value"]): item for item in properties}
    return [unique[key] for key in sorted(unique)]


def matching_purl(purl):
    if not purl.startswith("pkg:npm/"):
        return purl
    before_fragment, marker, fragment = purl.partition("#")
    base, separator, query = before_fragment.partition("?")
    if not separator:
        return purl
    qualifiers = query.split("&")
    source_qualifiers = [item for item in qualifiers
                         if item.partition("=")[0].lower() == "source"]
    if source_qualifiers != ["source=PUBLIC_REGISTRY"]:
        return purl
    qualifiers.remove("source=PUBLIC_REGISTRY")
    return base + ("?" + "&".join(qualifiers) if qualifiers else "") + (
        marker + fragment if marker else "")


def merge_sbom(packages, sbom=None):
    if sbom is None:
        sbom = {
            "bomFormat": "CycloneDX",
            "specVersion": "1.6",
            "version": 1,
            "components": [],
        }
    if not isinstance(sbom, dict) or sbom.get("bomFormat") != "CycloneDX":
        raise InventoryError("input SBOM is not CycloneDX")
    if not isinstance(sbom.get("components"), list):
        raise InventoryError("input CycloneDX SBOM lacks components list")
    by_purl = {}
    for component in sbom["components"]:
        if isinstance(component, dict) and isinstance(component.get("purl"), str):
            by_purl.setdefault(matching_purl(component["purl"]), []).append(component)
    for package in packages:
        key = matching_purl(package["purl"])
        components = by_purl.get(key, [])
        if not components:
            component = {
                "type": "library",
                "name": package["name"],
                "version": package["version"],
                "purl": package["purl"],
            }
            sbom["components"].append(component)
            components = [component]
            by_purl[key] = components
        for component in components:
            component["licenses"] = cyclonedx_license_entries(package["license"])
            existing = component.get("properties", [])
            if not isinstance(existing, list):
                raise InventoryError(f"invalid properties for {package['purl']}")
            merged = {(item.get("name"), item.get("value")): item
                      for item in existing if isinstance(item, dict)}
            merged.update({
                (item["name"], item["value"]): item
                for item in package_properties(package)
            })
            component["properties"] = [merged[key] for key in sorted(merged)]
    return sbom


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--output", required=True, type=pathlib.Path)
    parser.add_argument("--sbom", type=pathlib.Path)
    parser.add_argument("--sbom-output", type=pathlib.Path)
    parser.add_argument("--workers", type=int, default=4)
    parser.add_argument("lockfiles", nargs="+", type=pathlib.Path)
    args = parser.parse_args()
    try:
        if args.workers < 1 or args.workers > 4:
            raise InventoryError("workers must be between 1 and 4")
        if args.sbom and not args.sbom_output:
            raise InventoryError("--sbom-output is required when enriching an SBOM")
        raw_packages = lockfile_packages(args.lockfiles)
        packages = resolve_inventory(raw_packages, workers=args.workers)
        inventory = {
            "format": "lux-lockfile-license-inventory",
            "version": 1,
            "summary": summary_for(packages),
            "packages": packages,
        }
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_text(json.dumps(inventory, indent=2) + "\n", encoding="utf-8")
        if args.sbom:
            base = json.loads(args.sbom.read_text(encoding="utf-8"))
            sbom = merge_sbom(packages, base)
            args.sbom_output.parent.mkdir(parents=True, exist_ok=True)
            args.sbom_output.write_text(json.dumps(sbom, indent=2) + "\n", encoding="utf-8")
        elif args.sbom_output:
            sbom = merge_sbom(packages)
            args.sbom_output.parent.mkdir(parents=True, exist_ok=True)
            args.sbom_output.write_text(json.dumps(sbom, indent=2) + "\n", encoding="utf-8")
        problems = inventory_problems(packages)
        for problem in problems:
            print(f"license inventory incomplete: {problem}", file=sys.stderr)
        return 1 if problems else 0
    except (OSError, ValueError, TypeError, json.JSONDecodeError,
            InventoryError, yaml.YAMLError) as error:
        print(f"license inventory failed: {error}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
