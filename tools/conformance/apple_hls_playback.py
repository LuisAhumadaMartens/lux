import argparse
import functools
import http.server
import json
import os
import pathlib
import re
import subprocess
import sys
import tempfile
import threading
import urllib.parse

import assets
import manifest

ROOT = pathlib.Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools" / "evidence"))

import check
import evidence


EXPECTATION = ROOT / "test" / "conformance" / "apple_hls_playback.expect.json"
APPLE_MASTERS = ("apple-bipbop-advanced-ts-hls", "apple-bipbop-advanced-fmp4-hls")
SWITCH_MASTER = "apple-bipbop-basic-16x9-hls"
SWITCH_SCENARIO = ROOT / "test" / "conformance" / "scenarios" / "bipbop-audio-switch.json"
PLAY_UNTIL_US = 7_000_000
FIRST_SEGMENT_END_US = 6_000_000
PAST_FIRST_SEGMENT_US = 6_500_000
VARIANT_TIMEOUT_S = 60
ATTRIBUTE = re.compile(r'(?:^|,)([A-Z0-9-]+)=("[^"]*"|[^,]*)')


def media_uri(master_url, reference):
    url = urllib.parse.urljoin(master_url, reference)
    if urllib.parse.urlsplit(url).scheme != "https":
        raise assets.AssetError(f"expected an HTTPS playlist reference: {reference}")
    return url


def attributes(tag):
    return ATTRIBUTE.finditer(tag.split(":", 1)[1])


def variant_manifests(master_url, master):
    lines = [line.strip() for line in master.decode("utf-8").splitlines() if line.strip()]
    if not lines or lines[0] != "#EXTM3U":
        raise assets.AssetError("expected an HLS master playlist")
    headers = [line for line in lines if line == "#EXTM3U"
               or line.startswith("#EXT-X-VERSION:") or line == "#EXT-X-INDEPENDENT-SEGMENTS"]
    audio = {}
    auxiliary_media = []
    for line in lines:
        if not line.startswith("#EXT-X-MEDIA:"):
            continue
        fields = {match[1]: match for match in attributes(line)}
        values = {name: match[2] for name, match in fields.items()}
        if "URI" in values:
            original = line.split(":", 1)[1]
            start, end = fields["URI"].span(2)
            url = media_uri(master_url, values["URI"].strip('"'))
            line = f'#EXT-X-MEDIA:{original[:start]}"{url}"{original[end:]}'
        if values.get("TYPE") == "AUDIO":
            audio.setdefault(values.get("GROUP-ID"), []).append(line)
        else:
            auxiliary_media.append(line)

    variants = []
    for index, tag in enumerate(lines):
        if not tag.startswith("#EXT-X-STREAM-INF:"):
            continue
        group = next((match[2] for match in attributes(tag) if match[1] == "AUDIO"), None)
        if group is None or group not in audio:
            raise assets.AssetError(f"variant has no declared audio group: {tag}")
        if index + 1 == len(lines) or lines[index + 1].startswith("#"):
            raise assets.AssetError(f"variant has no media playlist reference: {tag}")
        source = lines[index + 1]
        playlist = [*headers, *audio[group], *auxiliary_media, tag, media_uri(master_url, source)]
        group_name = group.strip('"')
        variants.append((f"{source} ({group_name})", ("\n".join(playlist) + "\n").encode("utf-8")))
    if not variants:
        raise assets.AssetError("master playlist has no variants")
    return variants


class VariantHandler(http.server.BaseHTTPRequestHandler):
    def __init__(self, *args, playlists):
        self.playlists = playlists
        super().__init__(*args)

    def do_GET(self):
        playlist = self.playlists.get(self.path)
        if playlist is None:
            self.send_error(404)
            return
        self.send_response(200)
        self.send_header("Content-Type", "application/vnd.apple.mpegurl")
        self.send_header("Content-Length", str(len(playlist)))
        self.end_headers()
        self.wfile.write(playlist)

    def log_message(self, *_):
        return


def check_playback(log, expectation, checks):
    results = evidence.evaluate(log, expectation, checks)
    if evidence.verdict(results, expectation) != evidence.PASSED:
        raise assets.AssetError(check.render(results, expectation).strip())
    events = {record.get("event") for record in log.of_kind("media_event")}
    if "playing" not in events or "error" in events:
        raise assets.AssetError("playback did not start, or it reported an error")
    for kind in ("video_presented", "audio_rendered"):
        times = [record.get("pts_us") for record in log.of_kind(kind) if record.get("pts_us") is not None]
        if not times or min(times) >= FIRST_SEGMENT_END_US or max(times) < PAST_FIRST_SEGMENT_US:
            raise assets.AssetError(f"{kind} did not span the first segment boundary")
    presented = len(log.of_kind("video_presented"))
    dropped = len(log.of_kind("video_dropped"))
    continuity = ", ".join(f"{info.identifier} {outcome.status}" for info, outcome in results
                           if info.identifier in ("C7", "C11"))
    return f"{presented} frames presented, {dropped} dropped. {continuity}"


def run_variant(executable, url, scenario, log, expectation, checks):
    result = subprocess.run(
        [str(executable), "--headless", "--scenario", str(scenario), "--evidence", str(log), url],
        capture_output=True, text=True, errors="replace", check=False, timeout=VARIANT_TIMEOUT_S)
    if result.returncode:
        raise assets.AssetError(f"lux-cli exited with {result.returncode}\n{result.stderr.strip()}")
    return check_playback(evidence.read_log(log.read_text(encoding="utf-8")), expectation, checks)


def play_variants(executable, variants):
    expectation = evidence.read_expectation(EXPECTATION.read_text(encoding="utf-8"))
    checks = check.load_checks()
    paths = [f"/{index}.m3u8" for index in range(len(variants))]
    handler = functools.partial(VariantHandler, playlists=dict(zip(paths, (data for _, data in variants))))
    successes = 0
    with tempfile.TemporaryDirectory(prefix="lux-apple-hls-") as directory, \
            http.server.ThreadingHTTPServer(("127.0.0.1", 0), handler) as server:
        root = pathlib.Path(directory)
        scenario = root / "play.json"
        scenario.write_text(json.dumps({"schema": 1, "steps": [
            {"after": {"event": "loadedmetadata"}, "do": "play"},
            {"after": {"position_us": PLAY_UNTIL_US}, "do": "quit"},
        ]}), encoding="utf-8")
        thread = threading.Thread(target=server.serve_forever)
        thread.start()
        try:
            for index, ((name, _), path) in enumerate(zip(variants, paths)):
                try:
                    summary = run_variant(executable, f"http://127.0.0.1:{server.server_port}{path}",
                                          scenario, root / f"{index}.jsonl", expectation, checks)
                except (assets.AssetError, evidence.EvidenceError, OSError, subprocess.TimeoutExpired,
                        ValueError) as error:
                    print(f"{name}: {error}", file=sys.stderr, flush=True)
                else:
                    print(f"{name}: played, {summary}", flush=True)
                    successes += 1
        finally:
            server.shutdown()
            thread.join()
    print(f"{successes}/{len(variants)} variants played")
    return 0 if successes == len(variants) else 1


def check_bipbop_signal(pcm):
    samples = memoryview(pcm).cast("f")
    block_size = 44100 * 2 // 50
    peaks = [max(map(abs, samples[start:start + block_size]))
             for start in range(0, len(samples) - block_size + 1, block_size)]
    first = next((index for index, peak in enumerate(peaks) if peak > 0.1), len(peaks))
    fractions = []
    for start, end, alternate in [(0, 3, False), (10, 14, True), (20, 24, True), (30, 34, False)]:
        blocks = peaks[first + 50 * start:first + 50 * end]
        if len(blocks) != 50 * (end - start):
            raise assets.AssetError(f"audio ended before the {start}–{end} s observation")
        fraction = sum(peak > 0.02 for peak in blocks) / len(blocks)
        if alternate and fraction < 0.3:
            raise assets.AssetError(f"expected alternate audio at {start}–{end} s, heard {fraction:.0%} activity")
        if not alternate and not (0.02 <= fraction <= 0.15 and max(blocks) > 0.25):
            raise assets.AssetError(f"expected muxed tones at {start}–{end} s, heard {fraction:.0%} activity")
        fractions.append(f"{fraction:.0%}")
    return ", ".join(fractions)


def check_bipbop_video(log):
    frames = log.of_kind("video_presented")
    if not frames or frames[0].get("pts_us") > 500_000 or frames[-1].get("pts_us") < 34_500_000:
        raise assets.AssetError("video did not span the audio round trip")
    for left, right in zip(frames, frames[1:]):
        delta = right.get("pts_us") - left.get("pts_us")
        if delta < 0 or delta > 250_000 or right.time - left.time > 500_000_000:
            raise assets.AssetError(f"video interrupted at {left.get('pts_us')} µs")
    if not any(record.get("event") == "videotrackschange" and
               15_000_000 <= record.get("current_time_us", 0) < 16_000_000
               for record in log.of_kind("media_event")):
        raise assets.AssetError("no video track change while alternate audio was playing")
    renditions = log.of_kind("rendition")
    before = presented_renditions(frames, renditions, 12_000_000, 14_000_000)
    after = presented_renditions(frames, renditions, 22_000_000, 24_000_000)
    if before != {0} or after != {1}:
        raise assets.AssetError("no change from video rendition 0 to 1 while alternate audio was playing")
    if log.of_kind("seek"):
        raise assets.AssetError("the audio round trip restarted playback")


def presented_rendition(frame, renditions):
    return next((record.get("index") for record in reversed(renditions)
                 if record.line < frame.line and record.ticket == frame.ticket and
                 record.get("track") == frame.get("track") and
                 record.get("pts_us") is not None and record.get("pts_us") <= frame.get("pts_us")), None)


def presented_renditions(frames, renditions, start, end):
    indices = set()
    for frame in frames:
        if start <= frame.get("pts_us") < end:
            index = presented_rendition(frame, renditions)
            if index is not None:
                indices.add(index)
    return indices


def play_audio_switch(executable, url):
    with tempfile.TemporaryDirectory(prefix="lux-bipbop-") as directory:
        log = pathlib.Path(directory) / "play.jsonl"
        environment = {**os.environ, "SDL_AUDIO_DRIVER": "disk", "SDL_AUDIO_DISK_OUTPUT_FILE": "/dev/fd/1"}
        result = subprocess.run(
            [str(executable), "--headless", "--scenario", str(SWITCH_SCENARIO), "--evidence", str(log), url],
            env=environment, capture_output=True, timeout=90)
        diagnostics = result.stderr.decode(errors="replace")
        if result.returncode:
            raise assets.AssetError(f"lux-cli exited with {result.returncode}\n{diagnostics.strip()}")
        if "format=F32LE channels=2 freq=44100" not in diagnostics:
            raise assets.AssetError("expected 44.1 kHz stereo floating-point PCM from the SDL output")
        playback = evidence.read_log(log.read_text(encoding="utf-8"))
        summary = check_playback(playback, evidence.read_expectation(EXPECTATION.read_text(encoding="utf-8")),
                                 check.load_checks())
        check_bipbop_video(playback)
        activity = check_bipbop_signal(result.stdout)
        print(f"{summary}. Audible blocks before and after each selection: {activity}")
    return 0


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("executable", type=pathlib.Path)
    parser.add_argument("asset_id", choices=(*APPLE_MASTERS, SWITCH_MASTER))
    args = parser.parse_args()
    if assets.offline_from(os.environ):
        print("Offline mode skips Apple HLS playback")
        return assets.UNAVAILABLE
    try:
        entry, = manifest.select(manifest.load()["entries"], ids=(args.asset_id,), kinds=("remote",))
        master_url, = entry["urls"]
        master = assets.Network(timeout=10).prefix(master_url)
        if args.asset_id == SWITCH_MASTER:
            return play_audio_switch(args.executable.resolve(), master_url)
        variants = variant_manifests(master_url, master)
        return play_variants(args.executable.resolve(), variants)
    except assets.Unavailable as error:
        print(f"{args.asset_id}: {error}", file=sys.stderr)
        return assets.UNAVAILABLE
    except (assets.AssetError, evidence.EvidenceError, manifest.ManifestError, OSError,
            subprocess.TimeoutExpired, ValueError) as error:
        print(f"{args.asset_id}: {error}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
