import json
import os
import sys

FOUNDATION_JOBS = ("changes", "actionlint", "settings", "conformance",
                   "compatibility")
PATH_JOBS = {
    "cxx": ("format",),
    "tokens": ("tokens", "tokens_swift", "tokens_validate"),
    "site": ("prose", "site"),
}
FULL_PATH_JOBS = {
    "cxx": ("tidy", "build", "sanitizers", "fuzz", "windows"),
    "av_sync": ("av_sync",),
    "wasm": ("wasm",),
    "cpp_reference": ("cpp-reference",),
}
FULL_JOBS = ("licence", "conformance-remote")


def validation_error(needs, event="", ref=""):
    outputs = needs.get("changes", {}).get("outputs", {})
    for flag in {"full_ci", *PATH_JOBS, *FULL_PATH_JOBS}:
        if outputs.get(flag) not in ("true", "false"):
            return f"Missing or invalid change classification for {flag}."

    full = outputs["full_ci"] == "true"
    selected = dict.fromkeys(FOUNDATION_JOBS, True)
    selected.update(dict.fromkeys(FULL_JOBS, full))
    for flag, jobs in PATH_JOBS.items():
        selected.update(dict.fromkeys(jobs, outputs[flag] == "true"))
    for flag, jobs in FULL_PATH_JOBS.items():
        selected.update(dict.fromkeys(jobs, full and outputs[flag] == "true"))
    if event == "pull_request":
        selected["wasm"] = True

    for name in needs.keys() - selected.keys():
        return f"Missing CI policy for {name}."
    for name, required in selected.items():
        expected = "success" if required else "skipped"
        result = needs.get(name, {}).get("result")
        if (name == "windows" and required and result == "failure"
                and event == "push" and ref == "refs/heads/main"):
            continue
        if result != expected:
            return f"{name} returned {result}, expected {expected}."
    return ""


def main():
    needs = json.loads(os.environ["CI_NEEDS"])
    event = os.environ.get("GITHUB_EVENT_NAME", "")
    ref = os.environ.get("GITHUB_REF", "")
    error = validation_error(needs, event, ref)
    if error:
        print(error, file=sys.stderr)
        return 1
    if (event == "push" and ref == "refs/heads/main"
            and needs["windows"]["result"] == "failure"):
        print("Windows is temporarily non-blocking on main: issue #608.")
    print("CI job results match the event, label and changed paths.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
