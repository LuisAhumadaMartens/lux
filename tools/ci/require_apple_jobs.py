import json
import os
import sys

ALWAYS_JOBS = ("gate", "simulator-matrix")
MACOS_JOBS = ("apple-xcframework", "simulator")


def validation_error(needs):
    run = needs.get("gate", {}).get("outputs", {}).get("run")
    if run not in ("true", "false"):
        return "Missing or invalid Apple gate decision."
    selected = dict.fromkeys(ALWAYS_JOBS, True)
    selected.update(dict.fromkeys(MACOS_JOBS, run == "true"))
    for name in needs.keys() - selected.keys():
        return f"Missing Apple policy for {name}."
    for name, required in selected.items():
        expected = "success" if required else "skipped"
        result = needs.get(name, {}).get("result")
        if result != expected:
            return f"{name} returned {result}, expected {expected}."
    return ""


def main():
    error = validation_error(json.loads(os.environ["APPLE_NEEDS"]))
    if error:
        print(error, file=sys.stderr)
        return 1
    print("Apple job results match the event, label and changed paths.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
