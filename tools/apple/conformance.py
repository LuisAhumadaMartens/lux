import argparse
import datetime
import importlib
import json
import os
import pathlib
import re
import subprocess
import sys
import urllib.error
import urllib.request

ROOT = pathlib.Path(__file__).resolve().parents[2]
if str(ROOT / "tools/apple") not in sys.path:
    sys.path.insert(0, str(ROOT / "tools/apple"))

import sample_app
import xcresult_junit

TESTS = sample_app.APP / "UITests/ConformanceTests.swift"
KNOWN = pathlib.Path("tools/apple/conformance_known_failures.json")
PLATFORM = "iOS, iPadOS, tvOS"
VIDEO_TAGS = frozenset({"av1", "h264", "hevc", "vp9"})
DECLARATION = re.compile(
    r"func (testStream_\w+)\(\) \{\s*play\(\"([^\"]+)\"(, \.audioOnly)?\)\s*\}")
LOCATION = re.compile(r" \([^()]*\.swift:\d+\)$")
KNOWN_FIELDS = frozenset({"stream", "issue", "device", "os", "intermittent"})


def load_results():
    directory = str(ROOT / "tools/compatibility")
    other = sys.modules.pop("generate", None)
    sys.path.insert(0, directory)
    try:
        return importlib.import_module("results")
    finally:
        sys.path.remove(directory)
        sys.modules.pop("generate", None)
        if other is not None:
            sys.modules["generate"] = other


def test_name(stream):
    return "testStream_" + stream.replace("-", "_")


def check(root=ROOT):
    source = (root / TESTS).read_text(encoding="utf-8")
    declared = {stream: (name, bool(audio)) for name, stream, audio in DECLARATION.findall(source)}
    expected = {
        entry["id"]: (test_name(entry["id"]), not VIDEO_TAGS.intersection(entry["tags"]))
        for entry in sample_app.catalogue(root)
    }
    problems = []
    for stream in sorted(expected.keys() - declared.keys()):
        problems.append(f"{TESTS}: no test for the manifest stream {stream}")
    for stream in sorted(declared.keys() - expected.keys()):
        problems.append(f"{TESTS}: tests {stream}, which is not in the Apple conformance set")
    for stream in sorted(expected.keys() & declared.keys()):
        if declared[stream] != expected[stream]:
            name, audio_only = expected[stream]
            kind = ", .audioOnly" if audio_only else ""
            problems.append(f"{TESTS}: {stream} must be `{name}` calling "
                            f"play(\"{stream}\"{kind})")
    return problems


def known_failures(path, streams):
    entries = json.loads(path.read_text(encoding="utf-8"))["failures"]
    for entry in entries:
        if set(entry) != KNOWN_FIELDS:
            raise ValueError(f"{path}: a known failure needs exactly {sorted(KNOWN_FIELDS)}")
        if entry["stream"] not in streams:
            raise ValueError(f"{path}: unknown stream {entry['stream']}")
        if type(entry["issue"]) is not int or entry["issue"] < 1:
            raise ValueError(f"{path}: {entry['stream']} needs a tracking issue number")
        if entry["device"] not in ("iPhone", "iPad"):
            raise ValueError(f"{path}: {entry['stream']}: device must be iPhone or iPad")
        os_version = entry["os"]
        if not isinstance(os_version, str) or not re.fullmatch(r"[1-9][0-9]*", os_version):
            raise ValueError(f"{path}: {entry['stream']}: os must be a major version string")
        if type(entry["intermittent"]) is not bool:
            raise ValueError(f"{path}: {entry['stream']}: intermittent must be true or false")
    return entries


def known_failure(entries, stream, device, system):
    for entry in entries:
        if (entry["stream"] == stream and device.startswith(entry["device"])
                and system.split(".")[0] == entry["os"]):
            return entry
    return None


def plain(message):
    return LOCATION.sub("", message.removeprefix("failed - ")).replace("\n", " ")


def outcomes(report):
    found = {}
    for _, node in xcresult_junit.cases(report["testNodes"]):
        name = node["name"].removesuffix("()")
        details = xcresult_junit.messages(node, "Failure Message")
        found[name] = (node["result"], plain(details[0]) if details else "")
    return found


def reachable(url):
    request = urllib.request.Request(
        url, headers={"Range": "bytes=0-0", "User-Agent": "lux-conformance"})
    try:
        with urllib.request.urlopen(request, timeout=20) as response:
            response.read(1)
    except (urllib.error.URLError, TimeoutError, ConnectionError):
        return False
    return True


def judge(streams, results, known, device, system, available=reachable):
    cases = []
    problems = []
    for entry in streams:
        stream = entry["id"]
        case = {"id": f"conformance.apple_playback.{stream}"}
        result, message = results.get(test_name(stream), (None, ""))
        expected = known_failure(known, stream, device, system)
        if result == "Passed":
            case["status"] = "passed"
            if expected is not None and not expected["intermittent"]:
                problems.append(
                    f"{stream} passes now: remove its known failure (#{expected['issue']})")
        elif result == "Failed" and not available(entry["url"]):
            case["status"] = "unavailable"
            case["reason"] = "the stream could not be fetched from the host"
        elif result == "Failed":
            case["status"] = "failed"
            reason = message or "XCTest failed"
            if expected is None:
                problems.append(f"{stream} failed: {reason}")
                case["reason"] = reason[:200]
            else:
                case["reason"] = f"known failure #{expected['issue']}: {reason}"[:200]
        else:
            case["status"] = "skipped"
            case["reason"] = "no result"
            problems.append(f"{stream} did not run")
        cases.append(case)
    if not any(case["status"] == "passed" for case in cases):
        problems.append("no stream passed")
    return cases, problems


def document(cases, *, streams, device, system, commit, created, run, toolchain, root=ROOT):
    import manifest

    results = load_results()
    entries = manifest.load(root / "test/conformance/manifest.yaml", root)["entries"]
    features = results.manifest_features(entries)
    for case, entry in zip(cases, streams):
        case["evidence"] = run["url"]
        if entry["id"] in features:
            case["feature"] = features[entry["id"]]
    result = {
        "schema": results.SCHEMA,
        "suite": "stream",
        "commit": commit,
        "created": created,
        "run": run,
        "versions": {
            "interface": results.interface_version(
                root / "penumbra/interface/include/penumbra/interface/interface.h"),
            "manifest_sha256": results.manifest_digest(root / "test/conformance/manifest.yaml"),
        },
        "platform": PLATFORM,
        "environment": {"os": system, "device": device, "toolchain": toolchain},
        "cases": sorted(cases, key=lambda case: case["id"]),
    }
    matrix = json.loads((root / "tools/compatibility/matrix.json").read_text(encoding="utf-8"))
    return results.validate(result, results.platform_names(matrix))


def summary(result, problems, artefact):
    lines = [
        f"## Apple conformance: {result['environment']['device']}, "
        f"{result['environment']['os']}",
        "",
        "| Stream | Result | Reason |",
        "|---|---|---|",
    ]
    for case in result["cases"]:
        reason = case.get("reason", "").replace("|", "\\|").replace("\n", " ")
        lines.append(f"| {case['id'].rsplit('.', 1)[1]} | {case['status']} | {reason} |")
    if problems:
        lines += ["", "The run failed:", ""] + [f"- {problem}" for problem in problems]
    lines += ["", f"The `.xcresult` bundle is in the artefact `{artefact}` of "
                  f"[this run]({result['run']['url']}).", ""]
    return "\n".join(lines)


def read_report(bundle):
    return json.loads(subprocess.check_output(
        ["xcrun", "xcresulttool", "get", "test-results", "tests", "--path", str(bundle)]))


def report(args, root=ROOT):
    results = load_results()
    tests = read_report(args.xcresult)
    device = tests["devices"][0]["modelName"]
    system = tests["devices"][0]["osVersion"]
    streams = sample_app.catalogue(root)
    known = known_failures(root / KNOWN, {entry["id"] for entry in streams})
    cases, problems = judge(streams, outcomes(tests), known, device, system)
    created = datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")
    result = document(
        cases, streams=streams, device=device, system=system, commit=args.commit,
        created=created, run=results.run_record(args.run_id, args.run_attempt),
        toolchain=args.toolchain, root=root)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    sample_app.write_json(args.output, result)
    text = summary(result, problems, args.artefact)
    print(text)
    if os.environ.get("GITHUB_STEP_SUMMARY"):
        with open(os.environ["GITHUB_STEP_SUMMARY"], "a", encoding="utf-8") as target:
            target.write(text)
    for problem in problems:
        print(f"::error::{problem}", file=sys.stderr)
    return 1 if problems else 0


def main(argv=None):
    parser = argparse.ArgumentParser()
    commands = parser.add_subparsers(dest="command", required=True)
    commands.add_parser("check")
    run = commands.add_parser("report")
    run.add_argument("--xcresult", type=pathlib.Path, required=True)
    run.add_argument("--output", type=pathlib.Path, required=True)
    run.add_argument("--commit", required=True)
    run.add_argument("--run-id", required=True)
    run.add_argument("--run-attempt", required=True)
    run.add_argument("--toolchain", required=True)
    run.add_argument("--artefact", required=True)
    args = parser.parse_args(argv)
    if args.command == "report":
        return report(args)
    problems = check()
    for problem in problems:
        print(problem, file=sys.stderr)
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
