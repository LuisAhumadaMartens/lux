import argparse
import json
import pathlib
import re
import subprocess
import sys

import dependency_inventory
import third_party


ENTRY = re.compile(
    r"^\s*(?:\*\s+)?([a-z0-9][a-z0-9-]*)(?:\[([a-z0-9,-]+)\])?"
    r":([a-z0-9][a-z0-9-]*)@([^\s]+)(?: -- .+)?\s*$"
)
HEADER = "The following packages will be built and installed:"


def parse_plan(text):
    lines = text.splitlines()
    if lines.count(HEADER) != 1:
        raise ValueError("expected one install plan")
    packages = {}
    for line in lines[lines.index(HEADER) + 1:]:
        if not line.strip() or line.startswith("Additional packages (*)"):
            break
        match = ENTRY.fullmatch(line)
        if not match:
            raise ValueError(f"unrecognized install plan line: {line}")
        name, features, triplet, version = match.groups()
        key = (triplet, name)
        if key in packages:
            raise ValueError(f"duplicate planned package: {name}:{triplet}")
        packages[key] = {"name": name, "triplet": triplet, "version": version,
                         "features": features.split(",") if features else ["core"]}
    if not packages:
        raise ValueError("empty install plan")
    return list(packages.values())


def verify_installed(plan, installed):
    expected = {(p["triplet"], p["name"]): p["version"] for p in plan}
    installed_packages = dependency_inventory.installed_inventory(installed)
    actual = {(p["triplet"], p["name"]): p["version"]
              for p in installed_packages}
    if expected != actual:
        missing = sorted(f"{t}:{n}@{v}" for (t, n), v in expected.items()
                         if actual.get((t, n)) != v)
        extra = sorted(f"{t}:{n}@{v}" for (t, n), v in actual.items()
                       if expected.get((t, n)) != v)
        raise ValueError(f"plan/install mismatch: missing={missing}, unexpected={extra}")
    expected_features = {}
    for package in plan:
        key = (package["triplet"], package["name"])
        features = package["features"]
        if not isinstance(features, list) or not features or "core" not in features \
                or len(features) != len(set(features)):
            raise ValueError(f"invalid planned features for {key}")
        expected_features[key] = set(features)
    actual_features = {(p["triplet"], p["name"]): set(p["features"])
                       for p in installed_packages}
    if expected_features != actual_features:
        differences = [
            f"{triplet}:{name}: planned={sorted(expected_features.get((triplet, name), set()))} "
            f"installed={sorted(actual_features.get((triplet, name), set()))}"
            for triplet, name in sorted(set(expected_features) | set(actual_features))
            if expected_features.get((triplet, name)) != actual_features.get((triplet, name))
        ]
        raise ValueError(f"plan/install feature mismatch: {differences}")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--vcpkg", required=True)
    parser.add_argument("--triplet", required=True)
    parser.add_argument("--host-triplet", required=True)
    parser.add_argument("--feature", action="append", default=[])
    parser.add_argument("--installed", type=pathlib.Path, required=True)
    parser.add_argument("--output", type=pathlib.Path, required=True)
    parser.add_argument("--verify", action="store_true")
    args = parser.parse_args()
    try:
        if args.verify:
            data = json.loads(args.output.read_text(encoding="utf-8"))
            verify_installed(data["packages"], args.installed)
            return 0
        args.output.unlink(missing_ok=True)
        if args.installed.exists():
            raise ValueError("install root must not exist before generating a plan")
        command = [args.vcpkg, "install", f"--triplet={args.triplet}",
                   f"--host-triplet={args.host_triplet}", "--x-no-default-features",
                   f"--x-install-root={args.installed}", "--dry-run", "--no-print-usage"]
        command.extend(f"--x-feature={feature}" for feature in args.feature)
        result = subprocess.run(command, capture_output=True, text=True, timeout=600, check=True)
        packages = parse_plan(result.stdout)
        if not any(package["triplet"] == args.triplet for package in packages):
            raise ValueError("plan has no target packages")
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_text(json.dumps({
            "target_triplet": args.triplet, "host_triplet": args.host_triplet,
            "manifest_features": args.feature, "packages": packages,
            "limitations": ["Planned versions are not installed provenance or licence evidence.",
                            "Only verified installed upstream commits are scanned."]
        }, indent=2) + "\n", encoding="utf-8")
        return 0
    except subprocess.CalledProcessError as error:
        print(f"vcpkg plan failed: {error}", file=sys.stderr)
        print((error.stdout or "")[-4000:], file=sys.stderr)
        print((error.stderr or "")[-4000:], file=sys.stderr)
        return 2
    except (OSError, ValueError, KeyError, TypeError, subprocess.SubprocessError,
            third_party.InventoryError) as error:
        print(f"vcpkg plan failed: {error}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
