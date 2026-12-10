import argparse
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


def play(options, source):
    with tempfile.TemporaryDirectory(prefix="lux-dash-") as directory:
        log = pathlib.Path(directory) / "evidence.jsonl"
        output = log.with_suffix(".txt")
        command = player_command(options.player, log, None, (), source)
        if options.remote_start is not None:
            command[-1:-1] = ["--start", str(options.remote_start)]
        try:
            failure = run_player(command, output, PLAYER_TIMEOUT_SECONDS)
            if failure:
                raise HarnessError(failure)
            verify_playback(
                evidence.read_log(log.read_text(encoding="utf-8")),
                round((options.remote_start or 0) * 1_000_000),
                round(options.duration * 1_000_000),
                options.audio_only,
            )
        except (HarnessError, evidence.EvidenceError, OSError):
            if output.is_file():
                sys.stderr.write(output.read_text(encoding="utf-8", errors="replace"))
            raise


def main():
    parser = argparse.ArgumentParser(description="Verify that a DASH vector reaches the sinks.")
    parser.add_argument("assets")
    parser.add_argument("player")
    parser.add_argument("asset_id")
    parser.add_argument("--duration", required=True, type=float)
    parser.add_argument("--remote-start", type=float)
    parser.add_argument("--audio-only", action="store_true")
    options = parser.parse_args()
    try:
        if options.remote_start is not None:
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
