import subprocess
import sys


def main():
    assets, executable = sys.argv[1:]
    path = subprocess.run(
        [sys.executable, assets, "path", "--ids", "frame-numbered-h264-mp4"],
        stdout=subprocess.PIPE,
        text=True,
        check=False,
    )
    if path.returncode:
        return path.returncode
    try:
        result = subprocess.run(
            [executable, "--headless", path.stdout.strip()],
            check=False,
            timeout=30,
        )
    except subprocess.TimeoutExpired:
        print("Desktop conformance playback timed out after 30 seconds", file=sys.stderr)
        return 1
    return result.returncode


if __name__ == "__main__":
    sys.exit(main())
