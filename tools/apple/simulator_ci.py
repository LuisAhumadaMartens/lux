import json
import os
import pathlib
import subprocess
import sys


ROOT = pathlib.Path(__file__).resolve().parents[2]
MATRIX = ROOT / "tools/apple/simulator-matrix.json"
PLATFORMS = {
    "iPhone": ("iOS", "iphonesimulator"),
    "iPad": ("iOS", "iphonesimulator"),
    "Apple TV": ("tvOS", "appletvsimulator"),
}
MINIMUM = 17


def version(value):
    return tuple(int(part) for part in value.split("."))


def select_runtime(runtimes, device, requested, sdk_version):
    platform, _ = PLATFORMS[device]
    major = MINIMUM if requested == "minimum" else version(sdk_version)[0]
    prefix = f"com.apple.CoreSimulator.SimRuntime.{platform}-"
    candidates = [
        runtime for runtime in runtimes
        if runtime.get("isAvailable")
        and runtime["identifier"].startswith(prefix)
        and version(runtime["version"])[0] == major
    ]
    if not candidates:
        if requested == "minimum":
            return None
        raise RuntimeError(f"No available {platform} runtime matching SDK {sdk_version}")
    compatible = [
        (runtime, device_type)
        for runtime in candidates
        for device_type in runtime.get("supportedDeviceTypes", [])
        if device_type.get("productFamily") == device
    ]
    if not compatible:
        raise RuntimeError(f"No compatible {device} device type for {platform} {major}")
    return max(compatible, key=lambda pair: (
        version(pair[0]["version"]), len(pair[0]["supportedDeviceTypes"]),
        pair[0]["identifier"], pair[1]["identifier"]
    ))


def matrix_for_runtimes(matrix, runtimes, sdk_versions):
    included = []
    gaps = []
    for row in matrix["include"]:
        device = row["device"]
        platform, _ = PLATFORMS[device]
        selected = select_runtime(runtimes, device, row["runtime"], sdk_versions[platform])
        if selected is None:
            gaps.append(f"Coverage gap: {platform} {MINIMUM} runtime is unavailable; {device} was not tested.")
        else:
            included.append(row)
    return {"include": included}, gaps


def available_runtimes():
    return json.loads(subprocess.check_output(
        ["xcrun", "simctl", "list", "runtimes", "--json"], text=True
    ))["runtimes"]


def sdk_version(sdk):
    return subprocess.check_output(
        ["xcrun", "--sdk", sdk, "--show-sdk-version"], text=True
    ).strip()


def report_gaps(gaps):
    for message in gaps:
        print(f"::warning::{message}", file=sys.stderr)
    if gaps and os.environ.get("GITHUB_STEP_SUMMARY"):
        with open(os.environ["GITHUB_STEP_SUMMARY"], "a", encoding="utf-8") as summary:
            print("### Simulator coverage gaps", file=summary)
            for message in gaps:
                print(f"- {message}", file=summary)


def main():
    if sys.argv[1:] == ["matrix"]:
        sdks = {platform: sdk for platform, sdk in PLATFORMS.values()}
        selected, gaps = matrix_for_runtimes(
            json.loads(MATRIX.read_text(encoding="utf-8")),
            available_runtimes(),
            {platform: sdk_version(sdk) for platform, sdk in sdks.items()},
        )
        report_gaps(gaps)
        print(json.dumps(selected, separators=(",", ":")))
        return
    if len(sys.argv) != 4 or sys.argv[1] != "select":
        raise ValueError("Expected matrix or select DEVICE minimum|latest")
    _, _, device, requested = sys.argv
    if device not in PLATFORMS or requested not in ("minimum", "latest"):
        raise ValueError("Unknown device or runtime selection")
    platform, sdk = PLATFORMS[device]
    selected = select_runtime(available_runtimes(), device, requested, sdk_version(sdk))
    if selected is None:
        raise RuntimeError(f"{platform} {MINIMUM} runtime disappeared before testing {device}")
    runtime, device_type = selected
    print(f"runtime_id={runtime['identifier']}")
    print(f"device_type={device_type['identifier']}")
    print(f"Testing {device_type['name']} on {runtime['name']} ({runtime['version']})", file=sys.stderr)


if __name__ == "__main__":
    main()
