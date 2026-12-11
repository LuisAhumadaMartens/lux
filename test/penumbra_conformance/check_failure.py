import argparse
import subprocess
import sys


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--executable", required=True)
    parser.add_argument("--case", required=True)
    parser.add_argument("--diagnostic", required=True)
    args = parser.parse_args()
    run = subprocess.run(
        [args.executable, f"--gtest_filter={args.case}"],
        stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    print(run.stdout, end="")
    if run.returncode != 1 or args.diagnostic not in run.stdout:
        print(f"{args.case} did not fail with {args.diagnostic!r}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
