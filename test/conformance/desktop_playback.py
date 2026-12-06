import argparse
import os
import subprocess
import sys


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("assets")
    parser.add_argument("executable")
    parser.add_argument("--asset-id", default="frame-numbered-h264-mp4")
    playback = parser.add_mutually_exclusive_group()
    playback.add_argument("--windowed", action="store_true")
    playback.add_argument("--transport", choices=("file", "http", "https"))
    args = parser.parse_args()
    if args.windowed and os.environ.get("LUX_RUN_WINDOWED_CONFORMANCE") != "1":
        print("Set LUX_RUN_WINDOWED_CONFORMANCE=1 to run the windowed playback test")
        return 77
    path = subprocess.run(
        [sys.executable, args.assets, "path", "--ids", args.asset_id],
        stdout=subprocess.PIPE,
        text=True,
        check=False,
    )
    if path.returncode:
        return path.returncode
    media = path.stdout.strip()
    if args.transport:
        sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "antumbra", "apps"))
        from cli_http_integration_test import conformance_play

        try:
            return conformance_play(
                args.executable, media, f"conformance-{args.transport}"
            )
        except subprocess.TimeoutExpired:
            print("Desktop transport playback timed out", file=sys.stderr)
            return 1
    try:
        result = subprocess.run(
            [args.executable, *([] if args.windowed else ["--headless"]), media],
            check=False,
            timeout=30,
        )
    except subprocess.TimeoutExpired:
        print("Desktop conformance playback timed out after 30 seconds", file=sys.stderr)
        return 1
    return result.returncode


if __name__ == "__main__":
    sys.exit(main())
