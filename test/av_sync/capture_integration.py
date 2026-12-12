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
    if rate is None or float(rate) < 1.0:
        return 8
    return int(round(12 * float(rate)))


def main():
    if shutil.which("ffmpeg") is None:
        print("SKIP: ffmpeg is unavailable for A/V capture generation")
        return 77
    if len(sys.argv) not in (3, 4):
        print("usage: capture_integration.py <runner> <analyser> [rate]", file=sys.stderr)
        return 2
    runner, analyser = sys.argv[1:3]
    rate = sys.argv[3] if len(sys.argv) == 4 else None
    duration = clip_seconds(rate)
    runner = str(pathlib.Path(runner).resolve())
    with tempfile.TemporaryDirectory(prefix="lux-av-sync-") as directory:
        root = pathlib.Path(directory)
        clip = root / "capture.mp4"
        capture = root / "capture.json"
        report = root / "report.json"
        result = run([
            sys.executable,
            str(ROOT / "tools/av_sync/generate_clip.py"),
            str(clip),
            "--container", "mp4",
            "--fps", "25",
            "--sample-rate", "48000",
            "--duration", str(duration),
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
        invocation = [
            sys.executable,
            analyser,
            "analyse", str(capture), "--json", str(report),
            "--plot", str(root / "report.svg"), "--enforce",
        ]
        if rate is not None:
            invocation.append("--require-steady-state")
        result = run(invocation)
        if result != 0 or rate is None:
            return result
        data = json.loads(report.read_text(encoding="utf-8"))
        if data["event_count"] != duration:
            print(f"capture at {rate}x detected {data['event_count']} of {duration} marker pairs",
                  file=sys.stderr)
            return 1
        if (data["metadata"].get("playback_rate") != float(rate)
                or not {"startup", "steady_state"} <= data["phases"].keys()):
            print(f"capture at {rate}x lacks rate metadata or both phases", file=sys.stderr)
            return 1
        return 0


if __name__ == "__main__":
    raise SystemExit(main())
