import argparse
import json
import pathlib
import subprocess
import sys

RESULTS = {"passed", "skipped"}


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--executable", required=True)
    parser.add_argument("--output", required=True)
    parser.add_argument("--port", action="append", required=True)
    parser.add_argument("--skipped", action="append", default=[])
    parser.add_argument("--ran", action="append", default=[])
    args = parser.parse_args()
    output = pathlib.Path(args.output)
    output.unlink(missing_ok=True)
    run = subprocess.run([args.executable, f"--conformance_report={output}"])
    if run.returncode:
        return run.returncode
    report = json.loads(output.read_text(encoding="utf-8"))
    if report["schema"] != 1 or report["interface_version"] < 1:
        print("unexpected report header", file=sys.stderr)
        return 1
    ports = {port["name"]: port for port in report["ports"]}
    if set(ports) != set(args.port):
        print(f"expected ports {sorted(args.port)}, found {sorted(ports)}",
              file=sys.stderr)
        return 1
    for name in args.port:
        port = ports[name]
        if port["interface_version"] != report["interface_version"]:
            print("port interface version differs", file=sys.stderr)
            return 1
        tests = port["tests"]
        if not tests:
            print(f"report has no tests for {name}", file=sys.stderr)
            return 1
        bad = [t for t in tests if t["result"] not in RESULTS]
        if bad:
            print(f"unexpected results: {bad}", file=sys.stderr)
            return 1
        names = {(t["suite"], t["test"]) for t in tests}
        if len(names) != len(tests):
            print("duplicate test entries", file=sys.stderr)
            return 1
    for expectation, result in [(e, "skipped") for e in args.skipped] + [
            (e, "passed") for e in args.ran]:
        name, suite, *case = expectation.split(":", 2)
        suite_tests = [t for t in ports[name]["tests"]
                       if t["suite"] == suite and (not case or t["test"] == case[0])]
        wrong = [t["test"] for t in suite_tests if t["result"] != result]
        if not suite_tests or wrong:
            print(f"{expectation} must report {result}: "
                  f"{wrong or 'no cases found'}", file=sys.stderr)
            return 1
    for path in (str(output.parent), ""):
        failure = subprocess.run(
            [args.executable, "--gtest_filter=ConformanceReportTest.*",
             f"--conformance_report={path}"],
            capture_output=True, text=True)
        if failure.returncode == 0 or "Could not write conformance report" not in (
                failure.stdout + failure.stderr):
            print(f"report write failure was not reported for {path!r}",
                  file=sys.stderr)
            return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
