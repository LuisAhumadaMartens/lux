import subprocess
import sys


def main():
    result = subprocess.run(
        [sys.argv[1], sys.argv[2]],
        capture_output=True,
        text=True,
        check=False,
        timeout=15,
    )
    if (
        result.returncode != 2
        or "windowed playback requires the desktop UI build" not in result.stderr
    ):
        sys.stderr.write(f"Unexpected exit code {result.returncode}: {result.stderr}\n")
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
