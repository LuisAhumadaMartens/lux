import argparse
import ast
import json
import pathlib
import re
import sys

import yaml

import check_action_pins
import third_party


VERSION_KEY = re.compile(r"^[A-Z][A-Z0-9_]*_VERSION$")
TRIPLET = re.compile(r"^[A-Za-z0-9][A-Za-z0-9_.-]*$")


def yaml_versions(node):
    if isinstance(node, yaml.MappingNode):
        for key, value in node.value:
            if isinstance(key, yaml.ScalarNode) and (
                    VERSION_KEY.fullmatch(key.value)
                    or key.value in ("node-version", "java-version", "EMSDK_MANAGER_COMMIT")):
                if not isinstance(value, yaml.ScalarNode) or not value.value:
                    raise ValueError(f"unresolved version for {key.value}")
                if key.value in ("node-version", "java-version") and not re.fullmatch(
                        r"\d+(?:\.\d+)+(?:\+\d+)?", value.value):
                    raise ValueError(f"unresolved version for {key.value}")
                if key.value == "EMSDK_MANAGER_COMMIT" and not re.fullmatch(r"[0-9a-f]{40}", value.value):
                    raise ValueError("invalid Emscripten SDK manager commit")
                yield key.value, value.value
            yield from yaml_versions(value)
    elif isinstance(node, yaml.SequenceNode):
        for child in node.value:
            yield from yaml_versions(child)


def pinned_tool_inventory(root):
    doxygen = root / "tools/cpp-reference/doxygen.py"
    tree = ast.parse(doxygen.read_text(encoding="utf-8"), filename=str(doxygen))
    values = [
        node.value.value for node in tree.body
        if isinstance(node, ast.Assign)
        and len(node.targets) == 1
        and isinstance(node.targets[0], ast.Name)
        and node.targets[0].id == "VERSION"
        and isinstance(node.value, ast.Constant)
        and isinstance(node.value.value, str)
    ]
    if len(values) != 1 or not re.fullmatch(r"\d+(?:\.\d+)+", values[0]):
        raise ValueError(f"invalid Doxygen version in {doxygen}")
    nvmrc = root / "tools/site/.nvmrc"
    node_version = nvmrc.read_text(encoding="utf-8").strip()
    if not re.fullmatch(r"\d+(?:\.\d+)+", node_version):
        raise ValueError(f"invalid Node.js version in {nvmrc}")
    return [
        {"name": "doxygen", "version": values[0], "source": str(doxygen),
         "license": "NOASSERTION"},
        {"name": "nodejs", "version": node_version, "source": str(nvmrc),
         "license": "NOASSERTION"},
    ]


def workflow_inventory(root):
    actions = {}
    tools = []
    files = sorted(root.glob("*.yml")) + sorted(root.glob("*.yaml"))
    if not files:
        raise ValueError("no workflow files found")
    for path in files:
        tree = yaml.compose(path.read_text(encoding="utf-8"), Loader=yaml.SafeLoader)
        for line, value in check_action_pins.uses_entries(tree):
            target = value.value if isinstance(value, yaml.ScalarNode) else ""
            if check_action_pins.LOCAL.fullmatch(target):
                continue
            if not check_action_pins.PINNED.fullmatch(target):
                raise ValueError(f"unsupported or unpinned action at {path}:{line}: {target}")
            name, sha = target.rsplit("@", 1)
            parts = name.split("/")
            source = f"https://github.com/{parts[0]}/{parts[1]}/tree/{sha}"
            if len(parts) > 2:
                source += "/" + "/".join(parts[2:])
            action = actions.setdefault(target, {
                "name": name, "version": sha, "source": source,
                "license": "NOASSERTION", "used_by": []
            })
            action["used_by"].append(f"{path}:{line}")
        for key, version in yaml_versions(tree):
            tools.append({"name": key, "version": version, "source": str(path),
                          "license": "NOASSERTION"})
    if not actions:
        raise ValueError("no remote actions found")
    return list(actions.values()), tools


def installed_inventory(root):
    packages = {}
    features = {}
    status_path = root / "vcpkg" / "status"
    for stanza in status_path.read_text(encoding="utf-8").split("\n\n"):
        fields = third_party.fields_from_stanza(stanza)
        if not fields:
            continue
        if not fields.get("Status"):
            raise ValueError("installed vcpkg entry lacks status")
        if fields["Status"] != "install ok installed":
            continue
        name, triplet, version = fields.get("Package"), fields.get("Architecture"), fields.get("Version")
        if not name or not triplet or not TRIPLET.fullmatch(name) or not TRIPLET.fullmatch(triplet):
            raise ValueError("invalid installed vcpkg package")
        key = (triplet, name)
        if fields.get("Feature"):
            feature = fields["Feature"]
            if not TRIPLET.fullmatch(feature) or feature in features.setdefault(key, set()):
                raise ValueError(f"invalid or duplicate feature for {name}:{triplet}")
            features[key].add(feature)
            continue
        if not version:
            raise ValueError(f"installed port lacks a version: {name}:{triplet}")
        if key in packages:
            raise ValueError(f"duplicate installed port: {name}:{triplet}")
        port_version = fields.get("Port-Version", "0")
        if port_version not in ("", "0"):
            version += f"#{port_version}"
        port, _ = third_party.package_expression(
            root / triplet / "share" / name / third_party.SPDX_DOC, name)
        if port.get("versionInfo") != version:
            raise ValueError(f"SPDX version mismatch for {name}:{triplet}")
        license_expression = port.get("licenseConcluded") or "NOASSERTION"
        if not isinstance(license_expression, str):
            raise ValueError(f"invalid SPDX licence for {name}:{triplet}")
        third_party.parse_expression(license_expression)
        packages[key] = {
            "name": name, "version": version, "triplet": triplet,
            "source": port.get("homepage") or port.get("downloadLocation") or "NOASSERTION",
            "license": license_expression,
            "spdx": str(root / triplet / "share" / name / third_party.SPDX_DOC)
        }
    if not packages:
        raise ValueError(f"no installed ports in {status_path}")
    spdx_packages = {
        (path.parent.parent.parent.name, path.parent.name)
        for path in root.glob("*/share/*/vcpkg.spdx.json")
    }
    if spdx_packages != set(packages) or not features.keys() <= packages.keys():
        raise ValueError("installed vcpkg status and SPDX documents disagree")
    for key, package in packages.items():
        package["features"] = sorted({"core"} | features.get(key, set()))
    return list(packages.values())


def make_inventory(workflows, emsdk, swift, installed, root=None):
    actions, tools = workflow_inventory(workflows)
    if root is not None:
        tools.extend(pinned_tool_inventory(root))
    emsdk_version = emsdk.read_text(encoding="utf-8").strip()
    if not re.fullmatch(r"\d+(?:\.\d+)+", emsdk_version):
        raise ValueError("invalid emsdk version")
    tools.append({"name": "emsdk", "version": emsdk_version, "source": str(emsdk),
                  "license": "NOASSERTION"})
    swift_data = json.loads(swift.read_text(encoding="utf-8"))
    dependencies = swift_data.get("dependencies")
    if not isinstance(dependencies, list):
        raise ValueError("Swift manifest dump lacks dependencies")
    installed_packages = installed_inventory(installed) if installed else []
    missing = [
        "vcpkg dependency closures and advisory matching for every host and target triplet",
        "GitHub Actions advisory matching for pinned commits",
        "pinned tool advisory matching and complete tool provenance",
        "lockfile package licences and complete SBOM",
    ]
    if dependencies:
        missing.append("Swift external dependencies and advisory matching")
    return {
        "actions": actions, "tools": tools, "vcpkg_installed": installed_packages,
        "swift_dependencies": dependencies, "unscanned": missing
    }


def custom_scan_input(inventory):
    packages = {}
    for action in inventory["actions"]:
        owner, repository, *_ = action["name"].split("/")
        name = f"github.com/{owner}/{repository}"
        commit = action["version"]
        packages[(name, commit)] = {"package": {"name": name, "commit": commit}}
    mappings = {
        "TYPOS_VERSION": ("typos-cli", "crates.io", ""),
        "LYCHEE_VERSION": ("lychee", "crates.io", ""),
        "VALE_VERSION": ("github.com/errata-ai/vale", "Go", "v"),
    }
    found = set()
    for tool in inventory["tools"]:
        if tool["name"] == "EMSDK_MANAGER_COMMIT":
            commit = tool["version"]
            if not re.fullmatch(r"[0-9a-f]{40}", commit):
                raise ValueError("invalid Emscripten SDK manager commit")
            name = "github.com/emscripten-core/emsdk"
            packages[(name, commit)] = {"package": {"name": name, "commit": commit}}
            continue
        if tool["name"] not in mappings:
            continue
        name, ecosystem, prefix = mappings[tool["name"]]
        version = tool["version"]
        if not re.fullmatch(r"\d+(?:\.\d+)+", version):
            raise ValueError(f"unresolved version for {tool['name']}")
        version = prefix + version
        found.add(tool["name"])
        packages[(name, version)] = {
            "package": {"name": name, "ecosystem": ecosystem, "version": version}
        }
    if found != set(mappings):
        raise ValueError(f"missing mapped tool versions: {', '.join(sorted(set(mappings) - found))}")
    return {"results": [{"packages": list(packages.values())}]}


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--workflows", type=pathlib.Path, default=pathlib.Path(".github/workflows"))
    parser.add_argument("--emsdk", type=pathlib.Path, default=pathlib.Path("cmake/emsdk-version.txt"))
    parser.add_argument("--swift", type=pathlib.Path, required=True)
    parser.add_argument("--installed", type=pathlib.Path)
    parser.add_argument("--output", type=pathlib.Path, required=True)
    parser.add_argument("--custom-output", type=pathlib.Path)
    args = parser.parse_args()
    try:
        args.output.unlink(missing_ok=True)
        if args.custom_output:
            args.custom_output.unlink(missing_ok=True)
        inventory = make_inventory(args.workflows, args.emsdk, args.swift, args.installed,
                                   pathlib.Path("."))
        args.output.write_text(json.dumps(inventory, indent=2) + "\n", encoding="utf-8")
        if args.custom_output:
            custom = custom_scan_input(inventory)
            args.custom_output.write_text(json.dumps(custom, indent=2) + "\n", encoding="utf-8")
        for scope in inventory["unscanned"]:
            print(f"unscanned: {scope}", file=sys.stderr)
        return 1 if inventory["unscanned"] else 0
    except (OSError, ValueError, SyntaxError, TypeError, AttributeError, yaml.YAMLError,
            third_party.InventoryError) as error:
        print(f"inventory failed: {error}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
