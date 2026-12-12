import argparse
import collections
import json
import os
import pathlib
import subprocess
import sys
import tempfile

from evidence_playback import (
    HarnessError,
    LoopbackServer,
    evidence,
    player_command,
    resolve_clip,
    run_player,
)


OUTPUT_TOLERANCE_US = 500_000
PLAYER_TIMEOUT_SECONDS = 60
LIVE_PERIOD_US = 60_000_000
LIVE_BOUNDARIES = 5
LIVE_PLAYBACK_MS = 380_000
LIVE_PLAYER_TIMEOUT_SECONDS = 440
MAX_OUTPUT_WAIT_NS = 500_000_000
BOUNDARY_TOLERANCE_US = 1_000


def verify_playback(log, start_us, end_us, audio_only):
    if log.of_kind("lost"):
        raise HarnessError("the playback log lost records")
    events = log.of_kind("media_event")
    if not any(event.get("event") == "ended"
               and abs(event.get("current_time_us") - end_us) <= OUTPUT_TOLERANCE_US
               for event in events):
        raise HarnessError(f"playback did not end at {end_us} µs")

    kinds = ("audio_rendered",) if audio_only else ("audio_rendered", "video_presented")
    for kind in kinds:
        records = log.of_kind(kind)
        if not records:
            raise HarnessError(f"playback produced no {kind} records")
        first = min(record.get("pts_us") for record in records)
        last = max(record.get("pts_us") + record.get("duration_us") for record in records)
        if abs(first - start_us) > OUTPUT_TOLERANCE_US or abs(last - end_us) > OUTPUT_TOLERANCE_US:
            raise HarnessError(
                f"{kind} covered {first}–{last} µs; expected {start_us}–{end_us} µs")


def live_boundaries(records, kind):
    if not records:
        raise HarnessError(f"live playback produced no {kind} records")
    for record in records:
        duration = record.get("duration_us")
        if record.get("pts_us") is None or duration is None or duration <= 0:
            raise HarnessError(f"{kind} record lacks a timestamp or positive duration")
    boundaries = set()
    for previous, following in zip(records, records[1:]):
        before = previous.get("pts_us")
        after = following.get("pts_us")
        if after <= before:
            raise HarnessError(f"{kind} timestamps did not advance at {after} µs")
        wait = following.time - previous.time
        if wait > MAX_OUTPUT_WAIT_NS:
            raise HarnessError(f"{kind} stalled for {wait // 1_000_000} ms at {before} µs")
        boundary = (before // LIVE_PERIOD_US + 1) * LIVE_PERIOD_US
        gap = after - before - previous.get("duration_us")
        if boundary <= after:
            if abs(gap) > BOUNDARY_TOLERANCE_US or after >= boundary + LIVE_PERIOD_US:
                raise HarnessError(f"{kind} jumped {gap} µs across boundary {boundary} µs")
            boundaries.add(boundary)
        elif kind == "audio_rendered" and abs(gap) > BOUNDARY_TOLERANCE_US:
            raise HarnessError(f"{kind} jumped {gap} µs at {before} µs")
    return boundaries


def verify_live_playback(log):
    if log.of_kind("lost"):
        raise HarnessError("the playback log lost records")
    playing = False
    for record in log.of_kind("media_event", "player_state"):
        event = record.get("event")
        if event in ("error", "ended") or record.get("state") == "starved":
            raise HarnessError(f"live playback reported {event or 'starved'}")
        if playing and event in ("waiting", "stalled"):
            raise HarnessError(f"live playback reported {event} after playing")
        if event == "playing":
            playing = True
    if not playing:
        raise HarnessError("live playback did not start")
    audio = live_boundaries(log.of_kind("audio_rendered"), "audio_rendered")
    video = live_boundaries(log.of_kind("video_presented"), "video_presented")
    crossed = len(audio & video)
    if crossed < LIVE_BOUNDARIES:
        raise HarnessError(f"both sinks crossed {crossed} boundaries; expected {LIVE_BOUNDARIES}")
    return crossed


def play(options, source):
    with tempfile.TemporaryDirectory(prefix="lux-dash-") as directory:
        log = pathlib.Path(directory) / "evidence.jsonl"
        output = log.with_suffix(".txt")
        scenario = None
        timeout = PLAYER_TIMEOUT_SECONDS
        if options.live_periods:
            scenario = pathlib.Path(directory) / "scenario.json"
            scenario.write_text(json.dumps({"schema": 1, "steps": [
                {"after": {"event": "loadedmetadata"}, "do": "play"},
                {"after": {"ms": LIVE_PLAYBACK_MS}, "do": "quit"},
            ]}), encoding="utf-8")
            timeout = LIVE_PLAYER_TIMEOUT_SECONDS
        command = player_command(options.player, log, scenario, (), source)
        if options.remote_start is not None:
            command[-1:-1] = ["--start", str(options.remote_start)]
        try:
            failure = run_player(command, output, timeout)
            if failure:
                raise HarnessError(failure)
            playback_log = evidence.read_log(log.read_text(encoding="utf-8"))
            if options.live_periods:
                crossed = verify_live_playback(playback_log)
                print(f"Both sinks crossed {crossed} live DASH period boundaries without a stall")
            else:
                verify_playback(playback_log, round((options.remote_start or 0) * 1_000_000),
                                round(options.duration * 1_000_000), options.audio_only)
        except (HarnessError, evidence.EvidenceError, OSError):
            if output.is_file():
                with output.open(encoding="utf-8", errors="replace") as console:
                    sys.stderr.writelines(collections.deque(console, maxlen=40))
            raise


def main():
    parser = argparse.ArgumentParser(description="Verify that a DASH vector reaches the sinks.")
    parser.add_argument("assets")
    parser.add_argument("player")
    parser.add_argument("asset_id")
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--duration", type=float)
    mode.add_argument("--live-periods", action="store_true")
    parser.add_argument("--remote-start", type=float)
    parser.add_argument("--audio-only", action="store_true")
    options = parser.parse_args()
    if options.live_periods and (options.remote_start is not None or options.audio_only):
        parser.error("--live-periods uses both sinks and starts at the live position")
    try:
        if options.remote_start is not None or options.live_periods:
            if os.environ.get("LUX_RUN_REMOTE_DASH_PLAYBACK") != "1":
                print("Set LUX_RUN_REMOTE_DASH_PLAYBACK=1 to play published DASH vectors")
                return 77
            location = subprocess.check_output(
                [sys.executable, options.assets, "path", "--ids", options.asset_id],
                text=True).strip()
            play(options, location)
        else:
            media = resolve_clip(options.assets, options.asset_id)
            with LoopbackServer(media.parent) as server:
                play(options, server.url(media.name))
    except (HarnessError, evidence.EvidenceError, OSError, subprocess.CalledProcessError) as error:
        print(f"{options.asset_id}: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
