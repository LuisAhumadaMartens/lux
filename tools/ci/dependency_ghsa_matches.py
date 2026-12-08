import argparse
import base64
import datetime
import json
import pathlib
import re
import subprocess
import sys
import urllib.request

import yaml


class AuditError(Exception):
    pass


VERSION = re.compile(
    r"^v?(0|[1-9]\d*)\.(0|[1-9]\d*)\.(0|[1-9]\d*)"
    r"(?:-([0-9A-Za-z.-]+))?(?:\+[0-9A-Za-z.-]+)?$"
)
ACTION_PIN = re.compile(r"^[A-Za-z0-9_.-]+/[A-Za-z0-9_.-]+(?:/[A-Za-z0-9_.-]+)*$")
COMMIT = re.compile(r"^[0-9a-f]{40}$")
SHA256 = re.compile(r"^[0-9a-f]{64}$")


def version_parts(value):
    match = VERSION.fullmatch(value)
    if not match:
        raise AuditError(f"unsupported semantic version: {value}")
    major, minor, patch, prerelease = match.groups()
    return int(major), int(minor), int(patch), prerelease


def compare_versions(left, right):
    left_parts = version_parts(left)
    right_parts = version_parts(right)
    if left_parts[:3] != right_parts[:3]:
        return (left_parts[:3] > right_parts[:3]) - (left_parts[:3] < right_parts[:3])
    left_pre, right_pre = left_parts[3], right_parts[3]
    if left_pre == right_pre:
        return 0
    if left_pre is None:
        return 1
    if right_pre is None:
        return -1
    left_ids = left_pre.split(".")
    right_ids = right_pre.split(".")
    for left_id, right_id in zip(left_ids, right_ids):
        if left_id == right_id:
            continue
        left_numeric = left_id.isdigit()
        right_numeric = right_id.isdigit()
        if left_numeric and right_numeric:
            return (int(left_id) > int(right_id)) - (int(left_id) < int(right_id))
        if left_numeric != right_numeric:
            return -1 if left_numeric else 1
        return (left_id > right_id) - (left_id < right_id)
    return (len(left_ids) > len(right_ids)) - (len(left_ids) < len(right_ids))


def version_matches_range(version, vulnerable_range):
    constraints = vulnerable_range.split(",")
    for constraint in constraints:
        match = re.fullmatch(r"\s*(>=|<=|>|<|=)?\s*(v?[0-9][0-9A-Za-z.+-]*)\s*", constraint)
        if not match:
            raise AuditError(f"unsupported GitHub vulnerable version range: {vulnerable_range}")
        operator, bound = match.groups()
        comparison = compare_versions(version, bound)
        operator = operator or "="
        if operator == ">=" and comparison < 0:
            return False
        if operator == "<=" and comparison > 0:
            return False
        if operator == ">" and comparison <= 0:
            return False
        if operator == "<" and comparison >= 0:
            return False
        if operator == "=" and comparison != 0:
            return False
    return True


def action_release_version(tag_names):
    stable = {}
    for name in tag_names:
        if not isinstance(name, str) or not VERSION.fullmatch(name):
            continue
        version = name.removeprefix("v")
        if "-" in version:
            continue
        stable.setdefault(version, []).append(name)
    if len(stable) != 1:
        return None, sorted(tag for tags in stable.values() for tag in tags)
    version, tags = next(iter(stable.items()))
    return version, sorted(tags)


def pinned_actions(inventory, tag_fetcher):
    actions = {}
    for item in inventory.get("actions", []):
        name, commit = item.get("name"), item.get("version")
        if not isinstance(name, str) or not ACTION_PIN.fullmatch(name):
            raise AuditError(f"invalid action repository: {name}")
        if not isinstance(commit, str) or not COMMIT.fullmatch(commit):
            raise AuditError(f"invalid action commit for {name}")
        owner, repository, *_ = name.split("/")
        repo = f"{owner}/{repository}"
        key = repo, commit
        target = actions.setdefault(key, {
            "name": repo,
            "commit": commit,
            "source": f"https://github.com/{repo}/tree/{commit}",
            "used_by": [],
        })
        if item.get("name") != repo and item.get("name") not in target["used_by"]:
            target["used_by"].append(item["name"])
    result = []
    for (repo, commit), target in sorted(actions.items()):
        tags = tag_fetcher(repo, commit)
        version, matching_tags = action_release_version(tags)
        version_mapping = (
            "unique-current-stable-tag"
            if version is not None
            else "unresolved-current-tags"
        )
        result.append({
            **target,
            "version": version,
            "matching_tags": matching_tags,
            "tag_refs_at_pinned_commit": sorted(set(tags)),
            "tag_ref_target_sha_verified": bool(tags),
            "version_mapping": version_mapping,
            "ecosystem": "ACTIONS",
            "status": "version-unmapped" if version is None else "pending",
        })
    return result


def action_tag_fetcher(repo, commit):
    expression = f'.[] | select(.commit.sha == "{commit}") | .name'
    command = [
        "gh", "api", "--paginate",
        f"repos/{repo}/tags?per_page=100",
        "--jq", expression,
    ]
    result = subprocess.run(command, check=False, capture_output=True, text=True)
    if result.returncode:
        raise AuditError(f"cannot resolve tags for {repo}@{commit}: {result.stderr.strip()}")
    return [line for line in result.stdout.splitlines() if line]


def inventory_tool_targets(inventory):
    mapping = {
        "TYPOS_VERSION": ("RUST", "typos-cli", ""),
        "LYCHEE_VERSION": ("RUST", "lychee", ""),
        "VALE_VERSION": ("GO", "github.com/errata-ai/vale", "v"),
        "PNPM_VERSION": ("NPM", "pnpm", ""),
        "OSV_VERSION": ("GO", "github.com/google/osv-scanner", "v"),
        "ACTIONLINT_VERSION": ("GO", "github.com/rhysd/actionlint", "v"),
    }
    found = {}
    sources = {}
    unsupported = []
    for item in inventory.get("tools", []):
        name, version = item.get("name"), item.get("version")
        if name not in mapping:
            continue
        ecosystem, package, prefix = mapping[name]
        if not isinstance(version, str) or not re.fullmatch(r"\d+(?:\.\d+)+", version):
            unsupported.append({
                "name": name, "version": version,
                "status": "version-unresolved",
                "source": item.get("source"),
            })
            continue
        normalized_version = prefix + version
        key = ecosystem, package, normalized_version
        entry = found.setdefault(key, {
            "name": package,
            "version": normalized_version,
            "ecosystem": ecosystem,
            "source": item.get("source"),
            "status": "pending",
        })
        sources.setdefault(key, set())
        if item.get("source"):
            sources[key].add(item["source"])
        if len(sources[key]) > 1:
            entry["source"] = sorted(sources[key])
    emsdk_items = [
        item for item in inventory.get("tools", [])
        if item.get("name") in ("EMSDK", "emsdk", "EMSDK_MANAGER_COMMIT")
    ]
    if emsdk_items:
        unsupported.append({
            "name": "Emscripten SDK/toolchain",
            "version": next(
                (item.get("version") for item in emsdk_items
                 if item.get("name") != "EMSDK_MANAGER_COMMIT"),
                next((item.get("version") for item in emsdk_items), None),
            ),
            "status": "unsupported-ecosystem",
            "reason": (
                "GitHub Security Vulnerabilities has no ecosystem for the "
                "Emscripten SDK/toolchain; provenance is reported separately"
            ),
            "source": sorted({item.get("source", "") for item in emsdk_items}),
        })
    return list(found.values()), unsupported


def load_emsdk_pins(workflow):
    try:
        data = yaml.load(workflow.read_text(encoding="utf-8"), Loader=yaml.BaseLoader)
    except (OSError, yaml.YAMLError) as error:
        raise AuditError(f"cannot read CI workflow: {error}") from error

    def find(node, key):
        if isinstance(node, dict):
            if key in node:
                return node[key]
            for value in node.values():
                found = find(value, key)
                if found is not None:
                    return found
        elif isinstance(node, list):
            for value in node:
                found = find(value, key)
                if found is not None:
                    return found
        return None

    commit = find(data, "EMSDK_MANAGER_COMMIT")
    digest = find(data, "EMSDK_MANAGER_SHA256")
    if not isinstance(commit, str) or not COMMIT.fullmatch(commit):
        raise AuditError("CI workflow lacks a full pinned emsdk manager commit")
    if not isinstance(digest, str) or not SHA256.fullmatch(digest):
        raise AuditError("CI workflow lacks an emsdk manager archive SHA-256")
    return commit, digest


def emsdk_provenance(version_file, workflow, fetcher):
    try:
        version = version_file.read_text(encoding="utf-8").strip()
    except OSError as error:
        raise AuditError(f"cannot read emsdk version: {error}") from error
    if not re.fullmatch(r"\d+(?:\.\d+)+", version):
        raise AuditError("invalid pinned emsdk version")
    manager_commit, manager_sha256 = load_emsdk_pins(workflow)
    manager_root = f"https://raw.githubusercontent.com/emscripten-core/emsdk/{manager_commit}"
    tags_data = json.loads(fetcher(f"{manager_root}/emscripten-releases-tags.json"))
    releases = tags_data.get("releases", {})
    release_commit = releases.get(version)
    if not isinstance(release_commit, str) or not COMMIT.fullmatch(release_commit):
        raise AuditError(f"emsdk manager has no exact release mapping for {version}")
    manifest = json.loads(fetcher(f"{manager_root}/emsdk_manifest.json"))
    sdk = next(
        (item for item in manifest.get("sdks", [])
         if item.get("version") == "releases-%releases-tag%"),
        None,
    )
    if sdk is None:
        raise AuditError("pinned emsdk manager manifest lacks release SDK entry")
    deps_text = fetcher(
        f"https://chromium.googlesource.com/emscripten-releases/+/{release_commit}/DEPS?format=TEXT",
        base64_content=True,
    )
    repositories = {
        "binaryen": "binaryen",
        "emscripten": "emscripten",
        "llvm_project": "llvm_project",
        "llvm-test-suite": "llvm-test-suite",
    }
    component_sources = {}
    for component, variable in repositories.items():
        url_match = re.search(
            rf"['\"]{re.escape(variable)}_url['\"]\s*:\s*['\"]([^'\"]+)['\"]",
            deps_text,
        )
        revision_match = re.search(
            rf"['\"]{re.escape(variable)}_revision['\"]\s*:\s*['\"]([0-9a-f]{{40}})['\"]",
            deps_text,
        )
        if not url_match or not revision_match:
            raise AuditError(f"cannot resolve {component} revision from release DEPS")
        source = url_match.group(1)
        component_sources[component] = {
            "repository": source,
            "commit": revision_match.group(1),
            "source": f"{source}/+/{revision_match.group(1)}",
        }
    def tool_versions(dependencies):
        output = {}
        for dependency in dependencies:
            match = re.fullmatch(r"(node|python)-(\d+\.\d+\.\d+)-64bit", dependency)
            if match:
                output[match.group(1)] = match.group(2)
        return output
    return {
        "version": version,
        "manager": {
            "repository": "https://github.com/emscripten-core/emsdk",
            "commit": manager_commit,
            "source": f"https://github.com/emscripten-core/emsdk/tree/{manager_commit}",
            "archive_sha256": manager_sha256,
        },
        "release": {
            "repository": "https://chromium.googlesource.com/emscripten-releases",
            "commit": release_commit,
            "source": (
                "https://chromium.googlesource.com/emscripten-releases/+/"
                f"{release_commit}/DEPS"
            ),
            "components": component_sources,
        },
        "bundled_tools": {
            "all_platforms": tool_versions(sdk.get("deps", [])),
            "linux": tool_versions(sdk.get("deps_linux", [])),
        },
    }


def fetch_url(url, base64_content=False):
    request = urllib.request.Request(
        url, headers={"User-Agent": "Lux-dependency-audit/1.0"})
    with urllib.request.urlopen(request, timeout=30) as response:
        content = response.read()
    if base64_content:
        return base64.b64decode(content).decode("utf-8")
    return content.decode("utf-8")


def graphql_query(targets, after=None):
    fields = (
        "totalCount pageInfo { hasNextPage endCursor } nodes { "
        "package { ecosystem name } vulnerableVersionRange "
        "firstPatchedVersion { identifier } severity "
        "advisory { ghsaId cveId summary permalink } }"
    )
    selections = []
    for index, target in enumerate(targets):
        alias = f"p{index}"
        package = json.dumps(target["name"])
        cursor = f", after: {json.dumps(after)}" if after else ""
        selections.append(
            f'{alias}: securityVulnerabilities(first: 100{cursor}, '
            f'ecosystem: {target["ecosystem"]}, package: {package}) {{ {fields} }}'
        )
    return "query { " + " ".join(selections) + " }"


def run_graphql(query):
    result = subprocess.run(
        ["gh", "api", "graphql", "-f", f"query={query}"],
        check=False,
        capture_output=True,
        text=True,
    )
    if result.returncode:
        raise AuditError(f"GitHub GraphQL query failed: {result.stderr.strip()}")
    try:
        data = json.loads(result.stdout)
    except json.JSONDecodeError as error:
        raise AuditError("GitHub GraphQL returned invalid JSON") from error
    if data.get("errors"):
        raise AuditError("GitHub GraphQL returned errors")
    return data.get("data", {})


def vulnerabilities_for(targets, query_runner=run_graphql):
    if not targets:
        return {}
    data = query_runner(graphql_query(targets))
    result = {}
    for index, target in enumerate(targets):
        connection = data.get(f"p{index}")
        if not isinstance(connection, dict):
            raise AuditError(f"GitHub omitted advisory results for {target['name']}")
        records = list(connection.get("nodes", []))
        page = connection.get("pageInfo", {})
        while page.get("hasNextPage"):
            next_data = query_runner(
                graphql_query([target], after=page.get("endCursor")))
            next_page = next_data.get("p0")
            if not isinstance(next_page, dict):
                raise AuditError(f"GitHub omitted an advisory page for {target['name']}")
            records.extend(next_page.get("nodes", []))
            page = next_page.get("pageInfo", {})
        if connection.get("totalCount", 0) != len(records):
            raise AuditError(
                f"GitHub advisory count mismatch for {target['ecosystem']} {target['name']}")
        result[(target["ecosystem"], target["name"])] = records
    return result


def match_vulnerabilities(target, records):
    matches = []
    inconclusive = []
    for record in records:
        vulnerable_range = record.get("vulnerableVersionRange")
        try:
            affected = version_matches_range(target["version"], vulnerable_range)
        except (AuditError, TypeError):
            inconclusive.append({
                "ghsa": record.get("advisory", {}).get("ghsaId"),
                "range": vulnerable_range,
            })
            continue
        if affected:
            advisory = record.get("advisory", {})
            matches.append({
                "ghsa": advisory.get("ghsaId"),
                "cve": advisory.get("cveId"),
                "severity": record.get("severity"),
                "range": vulnerable_range,
                "first_patched_version": record.get("firstPatchedVersion", {}).get("identifier")
                if record.get("firstPatchedVersion") else None,
                "summary": advisory.get("summary"),
                "source": advisory.get("permalink"),
            })
    status = "matched" if matches else ("inconclusive" if inconclusive else "no-match")
    return {"status": status, "advisories": matches, "unresolved_ranges": inconclusive}


def scan_inventory(inventory, tag_fetcher=action_tag_fetcher, query_runner=run_graphql,
                   doxygen_script=pathlib.Path("tools/cpp-reference/doxygen.py")):
    actions = pinned_actions(inventory, tag_fetcher)
    tools, unsupported = inventory_tool_targets(inventory)
    if doxygen_script.is_file():
        match = re.search(
            r'^VERSION\s*=\s*"([^"]+)"',
            doxygen_script.read_text(encoding="utf-8"),
            re.MULTILINE,
        )
        if match:
            unsupported.append({
                "name": "Doxygen",
                "version": match.group(1),
                "status": "unsupported-ecosystem",
                "reason": "GitHub Security Vulnerabilities has no C/C++ toolchain ecosystem",
                "source": str(doxygen_script),
            })
    targets = [
        {"name": action["name"], "ecosystem": "ACTIONS", "version": action["version"]}
        for action in actions if action.get("version")
    ] + tools
    records = vulnerabilities_for(targets, query_runner)
    for target in actions:
        if target.get("version"):
            result = match_vulnerabilities(
                target, records[("ACTIONS", target["name"])])
            target.update(result)
            target["assessment_basis"] = (
                "GitHub advisory version ranges applied to the unique stable "
                "version tag currently resolving to the pinned commit"
            )
        else:
            target["assessment_basis"] = "not-assessed"
            target["assessment_gap"] = (
                "GitHub securityVulnerabilities matches semantic-version ranges, "
                "not commit SHAs; no unique stable version tag currently resolves "
                "to this pinned commit"
            )
            target["advisories"] = None
            target["unresolved_ranges"] = None
    for target in tools:
        target.update(match_vulnerabilities(
            target, records[(target["ecosystem"], target["name"])]))
    return {
        "source": "GitHub GraphQL securityVulnerabilities",
        "authentication": (
            "Requires authenticated GitHub CLI credentials for read-only GraphQL "
            "and tag API requests; no write operations are used. Missing/failed "
            "authentication aborts the scan. Do not expose credentials to "
            "repository-code PR steps."
        ),
        "action_version_matching": (
            "Advisories are checked against a version inferred from a stable tag "
            "that currently resolves to the pinned SHA, not against the SHA itself. "
            "Tags can move; this is a time-bound tag observation."
        ),
        "exact_versions_checked": len(targets),
        "action_pins": len(actions),
        "actions_with_version_assessment": sum(
            1 for action in actions if action.get("version")),
        "actions_without_version_assessment": sum(
            1 for action in actions if not action.get("version")),
        "generated_at_utc": datetime.datetime.now(datetime.timezone.utc).isoformat(),
        "actions": actions,
        "tools": tools,
        "unsupported_tools": unsupported,
    }


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--inventory", required=True, type=pathlib.Path)
    parser.add_argument("--output", required=True, type=pathlib.Path)
    parser.add_argument("--ci-workflow", type=pathlib.Path,
                        default=pathlib.Path(".github/workflows/ci.yml"))
    parser.add_argument("--emsdk-version", type=pathlib.Path,
                        default=pathlib.Path("cmake/emsdk-version.txt"))
    parser.add_argument("--no-emsdk", action="store_true")
    args = parser.parse_args()
    try:
        args.output.unlink(missing_ok=True)
        inventory = json.loads(args.inventory.read_text(encoding="utf-8"))
        report = scan_inventory(inventory)
        if not args.no_emsdk:
            provenance = emsdk_provenance(
                args.emsdk_version, args.ci_workflow, fetch_url)
            report["emsdk"] = provenance
            for item in report["unsupported_tools"]:
                if item.get("name") == "Emscripten SDK/toolchain":
                    item["version"] = provenance["version"]
                    item["manager_commit"] = provenance["manager"]["commit"]
                    item["source"] = [
                        provenance["manager"]["source"],
                        provenance["release"]["source"],
                    ]
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
        for group in ("actions", "tools"):
            for item in report[group]:
                if item.get("status") in ("matched", "inconclusive", "version-unmapped"):
                    print(
                        f"{item['status']}: {item['ecosystem']} {item['name']}@"
                        f"{item.get('version') or item.get('commit')}",
                        file=sys.stderr,
                    )
        return 0
    except (OSError, ValueError, TypeError, json.JSONDecodeError, AuditError,
            yaml.YAMLError) as error:
        print(f"GHSA matching failed: {error}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
