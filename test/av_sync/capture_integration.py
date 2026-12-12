import argparse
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


def opening_flash_is_captured(frames):
    return bool(frames) and frames[0]["media_time_ms"] < 40.0 and frames[0]["luma"] >= 0.8


def presenter_timing_is_recorded(capture):
    try:
        metadata = capture["metadata"]
        return (
            metadata["presenter_iterations"] > 0
            and metadata["presenter_frames"] == len(capture["frames"]) > 0
            and 0 <= metadata["presenter_oversleep_p95_ms"] <= metadata["presenter_oversleep_max_ms"]
            and 0 < metadata["presenter_cost_p95_ms"] <= metadata["presenter_cost_max_ms"]
        )
    except (KeyError, TypeError):
        return False


def main():
    parser = argparse.ArgumentParser(description="Capture and check desktop A/V sync")
    parser.add_argument("--container", choices=("mp4", "ts"), default="mp4")
    parser.add_argument("--long", action="store_true", help="Check a ten-minute clip")
    parser.add_argument("--output-dir", type=pathlib.Path,
                        help="Keep the capture and reports in a new directory")
    parser.add_argument("runner")
    parser.add_argument("analyser")
    parser.add_argument("rate", nargs="?")
    args = parser.parse_intermixed_args()
    if args.long and args.rate not in ("0.5", "2.0"):
        parser.error("--long requires a playback rate of 0.5 or 2.0")
    if shutil.which("ffmpeg") is None:
        print("SKIP: ffmpeg is unavailable for A/V capture generation")
        return 77
    container, rate = args.container, args.rate
    duration = 600 if args.long else clip_seconds(rate)
    runner = str(pathlib.Path(args.runner).resolve())
    with tempfile.TemporaryDirectory(prefix="lux-av-sync-") as directory:
        root = pathlib.Path(directory)
        output = root
        if args.output_dir is not None:
            output = args.output_dir.resolve()
            output.mkdir(parents=True)
        clip = root / f"capture.{container}"
        capture = root / "capture.json"
        report = output / "report.json"
        result = run([
            sys.executable,
            str(ROOT / "tools/av_sync/generate_clip.py"),
            str(clip),
            "--container", container,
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
        if args.long:
            invocation += ["--require-gpu", "--timeout", "1440"]
        result = run([*invocation, str(clip), str(capture)], cwd=root)
        if output != root and capture.exists():
            capture = pathlib.Path(shutil.move(capture, output / capture.name))
        if result != 0:
            return result
        observations = json.loads(capture.read_text(encoding="utf-8"))
        if not presenter_timing_is_recorded(observations):
            print("the capture lacks valid presenter timings", file=sys.stderr)
            return 1
        if container == "ts" and not opening_flash_is_captured(observations["frames"]):
            print("the capture lacks the opening flash of the clip", file=sys.stderr)
            return 1
        invocation = [
            sys.executable,
            args.analyser,
            "analyse", str(capture), "--json", str(report),
            "--plot", str(output / "report.svg"), "--enforce",
        ]
        if rate is not None:
            invocation.append("--require-steady-state")
        if args.long or container == "ts":
            invocation += ["--expected-markers", str(duration)]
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
