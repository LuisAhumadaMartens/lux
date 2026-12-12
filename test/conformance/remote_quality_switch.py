import argparse
import contextlib
import json
import os
import pathlib
import sys
import tempfile

from evidence_playback import HarnessError, LoopbackServer, check, evidence, player_command, run_player

HERE = pathlib.Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parents[1] / "tools" / "conformance"))
import apple_hls_playback as apple
import assets
import manifest

APPLE = "apple-bipbop-advanced-fmp4-hls"
DASH = "dashif-testvector-segmenttemplate-number"
SETTINGS = ("abr.enabled=false", "buffer.forward_goal_ms=1000", "buffer.start_threshold_ms=250")


def check_sequence(log, *, fps, first_frame_times, frames_per_segment, sequence, until_us):
    if log.of_kind("video_dropped", "seek"):
        raise HarnessError("the switch dropped a frame or issued a seek")
    frames = log.of_kind("video_presented")
    if not frames or frames[0].get("pts_us") not in first_frame_times:
        raise HarnessError(f"the first presented frame must start at one of {first_frame_times} µs")
    first_pts = frames[0].get("pts_us")
    renditions = log.of_kind("rendition")
    for index, frame in enumerate(frames):
        expected = first_pts + round(index * 1_000_000 / fps)
        pts = frame.get("pts_us")
        if pts is None or abs(pts - expected) > 1:
            raise HarnessError(f"frame {index} presented at {pts} µs, expected {expected} µs")
        segment = index // frames_per_segment
        rendition = apple.presented_rendition(frame, renditions)
        if segment >= len(sequence) or rendition != sequence[segment]:
            raise HarnessError(f"frame {index} has unexpected rendition {rendition} in segment {segment}")
    if frames[-1].get("pts_us") + 1_000_000 / fps < until_us:
        raise HarnessError(f"video ended before the scenario reached {until_us} µs")


def avc_master(url):
    variants = dict(apple.variant_manifests(url, assets.Network(timeout=10).prefix(url)))
    names = [f"v{index}/prog_index.m3u8 (aud1)" for index in (2, 3)]
    if any(name not in variants for name in names):
        raise HarnessError("the Apple AVC variants v2 and v3 with aud1 are unavailable")
    return variants[names[0]] + b"\n".join(variants[names[1]].splitlines()[-2:]) + b"\n"


def play(asset, player, directory):
    entry, = manifest.select(manifest.load()["entries"], ids=(asset,), kinds=("remote",))
    source, = entry["urls"]
    with contextlib.ExitStack() as stack:
        if asset == APPLE:
            (directory / "master.m3u8").write_bytes(avc_master(source))
            server = stack.enter_context(LoopbackServer(directory))
            source = server.url("master.m3u8")
            scenario = "bipbop-fmp4-quality-switch.json"
            golden = dict(fps=30, first_frame_times=(33_333, 77_333), frames_per_segment=180,
                          sequence=(0, 1, 0, 1), until_us=20_200_000)
        else:
            scenario = "dashif-number-quality-switch.json"
            golden = dict(fps=24, first_frame_times=(0,), frames_per_segment=48,
                          sequence=(0, 1, 2, 0, 1), until_us=9_200_000)
        log = directory / "play.jsonl"
        console = directory / "player.txt"
        command = player_command(player, log, HERE / "scenarios" / scenario, SETTINGS, source)
        failure = run_player(command, console, 90)
        if failure:
            raise HarnessError(f"{failure}\n{console.read_text(errors='replace')[-2000:]}")
    playback = evidence.read_log(log.read_text(encoding="utf-8"))
    expectation = evidence.read_expectation(json.dumps({
        "schema": 1, "require": ["C0", "C4", "C9", "C10", "C11", "C12"], "ends": False, "audio": {}}))
    results = evidence.evaluate(playback, expectation, check.load_checks())
    if evidence.verdict(results, expectation) != evidence.PASSED:
        raise HarnessError(check.render(results, expectation).strip())
    events = {event.get("event") for event in playback.of_kind("media_event")}
    if "playing" not in events or "error" in events:
        raise HarnessError("playback did not start or reported an error")
    check_sequence(playback, **golden)
    print(f"{len(playback.of_kind('video_presented'))} frames matched the golden sequence")
    print(check.render(results, expectation).strip())


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("asset", choices=(APPLE, DASH))
    parser.add_argument("player", type=pathlib.Path)
    args = parser.parse_args()
    if (args.asset == DASH and os.environ.get("LUX_RUN_REMOTE_DASH_PLAYBACK") != "1"
            or args.asset == APPLE and assets.offline_from(os.environ)):
        return assets.UNAVAILABLE
    try:
        with tempfile.TemporaryDirectory(prefix="lux-remote-switch-") as directory:
            play(args.asset, args.player, pathlib.Path(directory))
    except assets.Unavailable as error:
        print(error, file=sys.stderr)
        return assets.UNAVAILABLE
    except (HarnessError, assets.AssetError, evidence.EvidenceError, manifest.ManifestError, OSError) as error:
        print(error, file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
