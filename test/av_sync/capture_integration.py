import json
import pathlib
import shutil
import subprocess
import sys
import tempfile


ROOT = pathlib.Path(__file__).resolve().parents[2]


def run(command, cwd=ROOT):
    return subprocess.run(command, check=False, cwd=cwd).returncode


def clip_seconds(rate):
    if rate is None:
        return 8
    return int(round(12 * max(1.0, float(rate))))


def split_container(arguments):
    if "--container" not in arguments:
        return arguments, "mp4"
    index = arguments.index("--container")
    if index + 1 >= len(arguments):
        return None, None
    return arguments[:index] + arguments[index + 2:], arguments[index + 1]


def opening_flash_is_captured(capture):
    frames = json.loads(capture.read_text(encoding="utf-8"))["frames"]
    return bool(frames) and frames[0]["media_time_ms"] < 40.0 and frames[0]["luma"] >= 0.8


def main():
    if shutil.which("ffmpeg") is None:
        print("SKIP: ffmpeg is unavailable for A/V capture generation")
        return 77
    arguments, container = split_container(sys.argv)
    if arguments is None or container not in ("mp4", "ts") or len(arguments) not in (3, 4):
        print("usage: capture_integration.py [--container mp4|ts] <runner> <analyser> [rate]",
              file=sys.stderr)
        return 2
    runner, analyser = arguments[1:3]
    rate = arguments[3] if len(arguments) == 4 else None
    runner = str(pathlib.Path(runner).resolve())
    with tempfile.TemporaryDirectory(prefix="lux-av-sync-") as directory:
        root = pathlib.Path(directory)
        clip = root / f"capture.{container}"
        capture = root / "capture.json"
        report = root / "report.json"
        result = run([
            sys.executable,
            str(ROOT / "tools/av_sync/generate_clip.py"),
            str(clip),
            "--container", container,
            "--fps", "25",
            "--sample-rate", "48000",
            "--duration", str(clip_seconds(rate)),
            *(["--beep-ms", "100"] if rate is not None else []),
        ])
        if result != 0:
            return result
        invocation = [runner]
        if rate is not None:
            invocation += ["--rate", rate]
        result = run([*invocation, str(clip), str(capture)], cwd=root)
        if result != 0:
            return result
        if container == "ts" and not opening_flash_is_captured(capture):
            print("the capture lacks the opening flash of the clip", file=sys.stderr)
            return 1
        invocation = [
            sys.executable,
            analyser,
            "analyse", str(capture), "--json", str(report),
            "--plot", str(root / "report.svg"), "--enforce",
        ]
        if rate is not None:
            invocation.append("--require-steady-state")
        if container == "ts":
            invocation += ["--expected-markers", str(clip_seconds(rate))]
        result = run(invocation)
        if result != 0 or rate is None:
            return result
        data = json.loads(report.read_text(encoding="utf-8"))
        if (data["metadata"].get("playback_rate") != float(rate)
                or not {"startup", "steady_state"} <= data["phases"].keys()):
            print(f"capture at {rate}x lacks rate metadata or both phases", file=sys.stderr)
            return 1
        return 0


if __name__ == "__main__":
    raise SystemExit(main())
