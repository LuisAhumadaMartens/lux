import argparse
import json
import math
import os
import pathlib
import subprocess
import sys

HERE = pathlib.Path(__file__).resolve().parent
ROOT = HERE.parents[1]
for directory in (ROOT / "tools" / "evidence", ROOT / "tools" / "conformance"):
    if str(directory) not in sys.path:
        sys.path.insert(0, str(directory))

import assets
import check
import evidence
import manifest

ASSET_ID = "dashif-livesim2-testpic-2s-multi-period-live"
PERIOD_SECONDS = 60
BOUNDARIES = 5
REQUIRED_RULES = ("C0", "C7", "C10", "C11", "C12")
SKIPPED = 77
SLOW_AUDIO_CLOCK_FACTOR = 1.15
STARTUP_SECONDS = 15
SHUTDOWN_SECONDS = 120
LONGEST_FRAME_WAIT_NS = 500_000_000
BOUNDARY_WINDOW_US = 1_000_000
REPORTED_PROBLEMS = 5
LOG_TAIL_LINES = 40


def play_milliseconds(boundaries, period_seconds):
    media = boundaries * period_seconds * SLOW_AUDIO_CLOCK_FACTOR
    return (math.ceil(media) + STARTUP_SECONDS) * 1000


def scenario(milliseconds):
    return {"schema": 1, "steps": [
        {"after": {"event": "loadedmetadata"}, "do": "play"},
        {"after": {"ms": milliseconds}, "do": "quit"},
    ]}


def expectation():
    return evidence.read_expectation(json.dumps({
        "schema": evidence.SCHEMA,
        "require": list(REQUIRED_RULES),
        "ends": False,
        "audio": {},
    }))


def _timed(records):
    return [record for record in records
            if record.get("pts_us") is not None
            and record.get("duration_us") is not None]


def _crossed(records, period_us):
    if not records:
        return 0
    times = [record.get("pts_us") for record in records]
    return max(times) // period_us - min(times) // period_us


def _near_boundary(pts_us, period_us):
    offset = pts_us % period_us
    return min(offset, period_us - offset) <= BOUNDARY_WINDOW_US


def _limited(problems):
    if len(problems) <= REPORTED_PROBLEMS:
        return problems
    rest = len(problems) - REPORTED_PROBLEMS
    return problems[:REPORTED_PROBLEMS] + [f"and {rest} more of the same kind"]


def _boundary_problems(log, period_us, boundaries):
    problems = []
    for kind, name in (("video_presented", "video"), ("audio_rendered", "audio")):
        crossed = _crossed(_timed(log.of_kind(kind)), period_us)
        if crossed < boundaries:
            problems.append(
                f"{name} crossed {crossed} period boundaries and "
                f"{boundaries} are needed")
    return problems


def _video_gaps(log):
    frames = [record for record in
              _timed(log.of_kind("video_presented", "video_dropped"))
              if record.get("reason") != "refused"]
    frames.sort(key=lambda record: record.get("pts_us"))
    problems = []
    for previous, following in zip(frames, frames[1:]):
        end = previous.get("pts_us") + previous.get("duration_us")
        gap = following.get("pts_us") - end
        if abs(gap) * 2 > previous.get("duration_us"):
            problems.append(
                f"video jumps by {gap} us after the frame at "
                f"{previous.get('pts_us')} us")
    return _limited(problems)


def _boundary_drops(log, period_us):
    return _limited([
        f"a frame at {record.get('pts_us')} us was dropped beside a period "
        "boundary"
        for record in _timed(log.of_kind("video_dropped"))
        if _near_boundary(record.get("pts_us"), period_us)
    ])


def _frozen_picture(log):
    frames = sorted(log.of_kind("video_presented"),
                    key=lambda record: record.time)
    return _limited([
        f"no frame was presented for {(following.time - previous.time) // 1_000_000}"
        f" ms after the frame at {previous.get('pts_us')} us"
        for previous, following in zip(frames, frames[1:])
        if following.time - previous.time > LONGEST_FRAME_WAIT_NS
    ])


def _failure_records(log):
    problems = [
        f"the port starved at {record.get('clock_us')} us"
        for record in log.of_kind("player_state")
        if record.get("state") == "starved"
    ]
    problems += [
        f"the element dispatched error at {record.get('current_time_us')} us"
        for record in log.of_kind("media_event")
        if record.get("event") == "error"
    ]
    return _limited(problems)


def period_problems(log, period_us, boundaries):
    return (_boundary_problems(log, period_us, boundaries)
            + _video_gaps(log)
            + _boundary_drops(log, period_us)
            + _frozen_picture(log)
            + _failure_records(log))


def judge(text, period_us, boundaries, output=sys.stdout):
    wanted = expectation()
    results = check.check_text(text, wanted, check.load_checks())
    output.write(check.render(results, wanted))
    passed = evidence.verdict(results, wanted) == evidence.PASSED
    try:
        log = evidence.read_log(text)
    except evidence.EvidenceError as error:
        output.write(f"periods: the log cannot be read: {error}\n")
        return False
    problems = period_problems(log, period_us, boundaries)
    for problem in problems:
        output.write(f"periods: {problem}\n")
    if not problems:
        output.write(
            f"periods: {_crossed(_timed(log.of_kind('video_presented')), period_us)}"
            " period boundaries crossed without a stall\n")
    return passed and not problems


def entry_url(asset_id):
    document = manifest.load()
    return manifest.select(document["entries"], ids=[asset_id])[0]["urls"][0]


def play(executable, url, output_directory, milliseconds):
    output_directory.mkdir(parents=True, exist_ok=True)
    scenario_path = output_directory / "scenario.json"
    log_path = output_directory / "evidence.jsonl"
    console_path = output_directory / "lux-cli.log"
    scenario_path.write_text(
        json.dumps(scenario(milliseconds)), encoding="utf-8")
    log_path.unlink(missing_ok=True)
    command = [executable, "--headless", "--stats",
               "--scenario", str(scenario_path),
               "--evidence", str(log_path), url]
    with console_path.open("wb") as console:
        try:
            status = subprocess.run(
                command, stdout=console, stderr=subprocess.STDOUT, check=False,
                timeout=milliseconds / 1000 + SHUTDOWN_SECONDS).returncode
        except subprocess.TimeoutExpired:
            status = None
    return status, log_path, console_path


def _console_tail(path):
    lines = path.read_text(encoding="utf-8", errors="replace").splitlines()
    return "\n".join(lines[-LOG_TAIL_LINES:])


def main(arguments=None, environ=os.environ):
    parser = argparse.ArgumentParser(
        description="Play a live multi-period DASH stream across its period "
                    "boundaries and check that it never stalls.")
    parser.add_argument("executable")
    parser.add_argument("--output", required=True, type=pathlib.Path)
    parser.add_argument("--asset-id", default=ASSET_ID)
    parser.add_argument("--period-seconds", type=int, default=PERIOD_SECONDS)
    parser.add_argument("--boundaries", type=int, default=BOUNDARIES)
    options = parser.parse_args(arguments)
    if environ.get("LUX_RUN_LIVE_CONFORMANCE") != "1":
        print("Set LUX_RUN_LIVE_CONFORMANCE=1 to play the live stream")
        return SKIPPED
    reachable = assets.run(["probe", "--ids", options.asset_id])
    if reachable:
        return reachable
    status, log_path, console_path = play(
        options.executable, entry_url(options.asset_id), options.output,
        play_milliseconds(options.boundaries, options.period_seconds))
    try:
        text = log_path.read_text(encoding="utf-8")
    except (OSError, UnicodeDecodeError):
        text = ""
    passed = judge(text, options.period_seconds * 1_000_000, options.boundaries)
    if status != 0:
        print("lux-cli did not finish in time" if status is None
              else f"lux-cli exited with status {status}")
        passed = False
    if not passed:
        print(_console_tail(console_path))
    return 0 if passed else 1


if __name__ == "__main__":
    sys.exit(main())
