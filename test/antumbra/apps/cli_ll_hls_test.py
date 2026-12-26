import json
import pathlib
import subprocess
import sys
import tempfile

sys.path.insert(
    0, str(pathlib.Path(__file__).resolve().parents[3] / "tools" / "conformance"))

import ll_hls_origin

SEGMENT_NAMES = tuple(f"abr_ts_baseline_160x90_{index}.ts" for index in range(4))
RENDITION_SEGMENT_NAMES = (
    SEGMENT_NAMES,
    tuple(f"abr_ts_high_320x180_{index}.ts" for index in range(4)))
SWITCH_AFTER_MS = 2000
FRAME_US = 40000
INITIAL_PARTS = 8
PART_INTERVAL_SECONDS = 0.5
RUN_TIMEOUT_SECONDS = 90
BACKOFF_FLOOR_SECONDS = 0.45
UNAVAILABLE_HOLD_PARTS = 2
MINIMUM_BLOCKING_REQUESTS = 6
BASE_OPTIONS = ("--set", "hls.live.start_offset_ms=1500")
OUTAGE_OPTIONS = ("--set", "hls.live.start_offset_ms=3000")
LIVE_SEGMENTS = ("/seg.7.ts", "/seg.8.ts", "/seg.9.ts")
FINAL_SEGMENT = 9
MINIMUM_PARTS = 3
JOIN_STARTUP_SECONDS = 3.0
JOIN_TOLERANCE_US = 500000
PART_ORIGIN = {"part_hold_back_seconds": 4.0, "hold_hinted_parts": True}
FAILING_HINT_ORIGIN = {"part_hold_back_seconds": 4.0}
STEP_ORIGIN = {"part_hold_back_seconds": 4.0, "history_segments": 0,
               "discontinuity_every": len(SEGMENT_NAMES)}
STEP_SEGMENT_BYTES = (190000, 350000)
STEP_LOOPS = 5
STEP_LINK = ((0.0, 5000000), (8.0, 1250000), (16.0, 5000000))
STEP_RENDITIONS = [0, 1, 0, 1]
TARGET_LATENCY_US = 4000000
LATENCY_TOLERANCE_US = 1000000
SETTLED_TOLERANCE_US = 500000


class Scenario:
    def __init__(self, name, faults=(), options=(), check=None, origin=None,
                 renditions=False, capture_evidence=False, link=None):
        self.name = name
        self.renditions = renditions
        self.link = link
        self.capture_evidence = capture_evidence or renditions
        self.faults = faults
        self.options = options
        self.check = check
        self.origin = origin or {}


def first_blocking_index(playlist):
    for index, request in enumerate(playlist):
        if "_HLS_msn" in request.query:
            return index
    return None


def plain_after_first_blocking(playlist):
    start = first_blocking_index(playlist)
    if start is None:
        return []
    return [index for index, request in enumerate(playlist)
            if index > start and not request.directives()]


def fetched_once(origin):
    media = origin.media_requests()
    return [f"{path} fetched {media.count(path)} times" for path in LIVE_SEGMENTS
            if media.count(path) != 1]


def check_blocking(origin):
    playlist = origin.playlist_requests()
    problems = []
    if first_blocking_index(playlist) is None:
        return ["no blocking reload was issued"]
    plain = plain_after_first_blocking(playlist)
    if plain:
        problems.append(f"{len(plain)} polling request(s) after blocking reload "
                        "was advertised")
    targets = [(int(request.query["_HLS_msn"]), int(request.query["_HLS_part"]))
               for request in playlist if "_HLS_msn" in request.query]
    if len(targets) < MINIMUM_BLOCKING_REQUESTS:
        problems.append(f"only {len(targets)} blocking requests")
    if targets != sorted(set(targets)):
        problems.append(f"blocking targets repeat or go backwards: {targets}")
    problems += fetched_once(origin)
    return problems


def check_polling(origin):
    playlist = origin.playlist_requests()
    problems = []
    if any("_HLS_msn" in request.query for request in playlist):
        problems.append("a blocking directive was sent with blocking reload off")
    if len(playlist) < 4:
        problems.append(f"only {len(playlist)} playlist requests")
    return problems + fetched_once(origin)


def check_delta(origin):
    playlist = origin.playlist_requests()
    problems = []
    deltas = [request for request in playlist
              if request.query.get("_HLS_skip") == "YES"]
    if not deltas:
        problems.append("no delta update was requested")
    return problems + fetched_once(origin)


def check_no_delta(origin):
    playlist = origin.playlist_requests()
    problems = []
    if any("_HLS_skip" in request.query for request in playlist):
        problems.append("a delta directive was sent with delta updates off")
    if first_blocking_index(playlist) is None:
        problems.append("no blocking reload was issued")
    return problems + fetched_once(origin)


def check_missing_history(origin):
    playlist = origin.playlist_requests()
    problems = []
    plain = plain_after_first_blocking(playlist)
    if len(plain) != 1:
        problems.append(f"expected exactly one full reload, saw {len(plain)}")
        return problems + fetched_once(origin)
    if playlist[plain[0] - 1].query.get("_HLS_skip") != "YES":
        problems.append("the full reload did not follow a delta request")
    if not any(request.directives() for request in playlist[plain[0] + 1:]):
        problems.append("no directive request followed the full reload")
    return problems + fetched_once(origin)


def check_recovery_playback(origin, evidence, failed, recovered):
    events = [record for record in evidence if record["kind"] == "media_event"]
    playing = next((event["t"] for event in events
                    if event["event"] == "playing"), None)
    ended = next((event["t"] for event in events
                  if event["event"] == "ended"), None)
    if playing is None or ended is None:
        return ["missing playing or ended event in recovery evidence"]
    problems = []
    if not (playing <= failed.replied_at_ns <= recovered.received_at_ns
            <= recovered.replied_at_ns < ended):
        problems.append("the reload did not start after the fault reply and finish during playback")
    if not any(request.status == 200
               and recovered.replied_at_ns <= request.received_at_ns
               <= request.replied_at_ns < ended
               for _, request in part_requests(origin)):
        problems.append("no partial segment received a 200 response after playlist recovery")
    if not any(record["kind"] == "video_presented"
               and recovered.replied_at_ns <= record["t"] < ended
               for record in evidence):
        problems.append("no video frame was presented after playlist recovery")
    waiting = [event for event in events
               if playing <= event["t"] <= ended and event["event"] == "waiting"]
    if waiting:
        positions = [event["current_time_us"] for event in waiting]
        problems.append(f"playback stalled during the recovery test at {positions} us")
    if any(record["kind"] == "lost" for record in evidence):
        problems.append("the recovery evidence lost records")
    media = origin.media_requests()
    problems.extend(f"{path} fetched {media.count(path)} times"
                    for path in LIVE_SEGMENTS if media.count(path) > 1)
    return problems


def check_bad_request(origin, evidence):
    playlist = origin.playlist_requests()
    failed = [index for index, request in enumerate(playlist)
              if request.status == 400]
    if len(failed) != 1:
        return [f"expected one 400 reply, saw {len(failed)}"]
    problems = []
    after = playlist[failed[0] + 1:]
    if not after or after[0].directives() or after[0].status != 200:
        problems.append("the request after the 400 reply was not a successful full reload")
    else:
        problems += check_recovery_playback(origin, evidence, playlist[failed[0]],
                                            after[0])
    if len(plain_after_first_blocking(playlist)) != 1:
        problems.append("expected exactly one full reload after the 400 reply")
    return problems


def check_unavailable(origin, evidence):
    playlist = origin.playlist_requests()
    failed = [index for index, request in enumerate(playlist)
              if request.status == 503]
    if len(failed) != 1:
        return [f"expected one 503 reply, saw {len(failed)}"]
    retries = playlist[failed[0] + 1:]
    if not retries or retries[0].status != 200:
        return ["no successful retry after the 503 reply"]
    before, after = playlist[failed[0]], retries[0]
    problems = check_recovery_playback(origin, evidence, before, after)
    if before.parts_published_during_fault < UNAVAILABLE_HOLD_PARTS:
        problems.append(
            f"only {before.parts_published_during_fault} parts were published while "
            f"the fault was held, expected at least {UNAVAILABLE_HOLD_PARTS}")
    retry_delay = (after.received_at_ns - before.replied_at_ns) / 1e9
    if retry_delay < BACKOFF_FLOOR_SECONDS:
        problems.append(f"retry came {retry_delay:.3f} s after the 503 reply")
    keys = ("_HLS_msn", "_HLS_part")
    requested_part = tuple(before.query.get(key) for key in keys)
    retried_part = tuple(after.query.get(key) for key in keys)
    if None in requested_part or requested_part != retried_part:
        problems.append("the retry did not ask for the same part")
    return problems


def part_requests(origin):
    with origin.condition:
        return [(origin.part_of(request.path), request)
                for request in origin.requests
                if origin.part_of(request.path) is not None]


def check_part_delivery(origin):
    parts = part_requests(origin)
    delivered = [part for part, request in parts if request.status == 200]
    problems = []
    if len(delivered) < MINIMUM_PARTS:
        problems.append(f"only {len(delivered)} partial segments were fetched")
    if len(delivered) != len(set(delivered)):
        problems.append(f"a partial segment was fetched twice: {delivered}")
    media = origin.media_requests()
    whole = sorted({msn for msn, part in delivered
                    if part > 0 and msn != FINAL_SEGMENT
                    and origin.segment_uri(msn) in
                    [path.lstrip("/") for path in media]})
    if whole:
        problems.append(
            f"segments {whole} were fetched whole after their partial segments")
    return problems


def check_parts(origin):
    parts = part_requests(origin)
    problems = check_part_delivery(origin)
    if not any(request.early for _, request in parts):
        problems.append("no hinted partial segment was requested ahead of the "
                        "playlist")
    failed = [request.path for _, request in parts if request.status != 200]
    if failed:
        problems.append(f"partial segment requests failed: {failed}")
    return problems


def check_failing_hints(origin):
    parts = part_requests(origin)
    problems = check_part_delivery(origin)
    refused = {part for part, request in parts if request.status == 404}
    if not refused:
        problems.append("no hinted request was refused")
    delivered = {part for part, request in parts if request.status == 200}
    lost = sorted(part for part in refused - delivered
                  if part != (FINAL_SEGMENT, 3))
    if lost:
        problems.append(f"refused partial segments were never fetched: {lost}")
    return problems


def check_no_hints(origin):
    parts = part_requests(origin)
    problems = check_part_delivery(origin)
    early = [request.path for _, request in parts if request.early]
    if early:
        problems.append(f"hinted requests were sent with preload hints off: "
                        f"{early}")
    return problems


def check_join(origin, evidence):
    playing = next((record for record in evidence
                    if record.get("event") == "playing"), None)
    first = next((record for record in evidence
                  if record["kind"] == "video_presented"), None)
    if playing is None or first is None:
        return ["missing playing event or presented frame at the join"]
    problems = []
    join = playing["current_time_us"]
    if join <= 0:
        problems.append(f"the join position is {join} us")
    delay = (first["t"] - playing["t"]) / 1e9
    if delay > JOIN_STARTUP_SECONDS:
        problems.append(f"the first frame came {delay:.2f} s after playing")
    if abs(first["pts_us"] - join) > JOIN_TOLERANCE_US:
        problems.append(f"the first frame is at {first['pts_us']} us, the join "
                        f"position is {join} us")
    return problems


def playlist_requests_of(origin, rendition):
    return [request for request in origin.playlist_requests()
            if request.rendition == rendition and not request.is_multivariant()]


def read_evidence(path):
    return [json.loads(line) for line in path.read_text().splitlines() if line]


def check_rendition_switch(origin, evidence):
    problems = []
    switched = playlist_requests_of(origin, 1)
    if not switched:
        problems.append("the second rendition was never requested")
    elif "_HLS_msn" not in switched[0].query:
        problems.append("the first request for the second rendition was a "
                        f"tune-in request: {switched[0].path} "
                        f"{switched[0].query}")
    plain = [request.query for request in switched
             if "_HLS_msn" not in request.query]
    if plain:
        problems.append(f"plain playlist requests for the second rendition: "
                        f"{plain}")
    renditions = [event["index"] for event in evidence
                  if event["kind"] == "rendition"]
    if renditions != [0, 1]:
        problems.append(f"expected renditions [0, 1] on screen, saw "
                        f"{renditions}")
    playing = next((position for position, event in enumerate(evidence)
                    if event.get("event") == "playing"), None)
    if playing is None:
        problems.append("playback never started")
    elif any(event.get("event") == "waiting" for event in evidence[playing:]):
        problems.append("playback stalled after it started")
    pts = [event["pts_us"] for event in evidence
           if event["kind"] == "video_presented"]
    gaps = [(before, after) for before, after in zip(pts, pts[1:])
            if after - before != FRAME_US]
    if gaps:
        problems.append(f"presented frames are not contiguous: {gaps[:3]}")
    if not any(event.get("event") == "ended" for event in evidence):
        problems.append("playback did not end")
    return problems


def check_bandwidth_step(origin, evidence):
    problems = []
    switches = [event for event in evidence if event["kind"] == "rendition"]
    renditions = [event["index"] for event in switches]
    if renditions != STEP_RENDITIONS:
        first = next((event["t"] for event in evidence if "t" in event), 0)
        times = [round((event["t"] - first) / 1e9, 1) for event in switches]
        problems.append(f"expected renditions {STEP_RENDITIONS} on screen, "
                        f"saw {renditions} at {times} s")
    playing = next((position for position, event in enumerate(evidence)
                    if event.get("event") == "playing"), None)
    if playing is None:
        return problems + ["playback never started"]
    stalls = [event["current_time_us"] for event in evidence[playing:]
              if event.get("event") == "waiting"]
    if stalls:
        problems.append(f"playback stalled at {stalls} us")
    samples = [event for event in evidence[playing:]
               if event["kind"] == "live"]
    targets = {sample.get("target_latency_us") for sample in samples}
    if targets != {TARGET_LATENCY_US}:
        problems.append(f"expected a target latency of {TARGET_LATENCY_US} "
                        f"us, saw {targets}")
    late = [(sample["elapsed_ms"], sample.get("live_latency_us"))
            for sample in samples
            if sample.get("live_latency_us", float("inf"))
            > TARGET_LATENCY_US + LATENCY_TOLERANCE_US]
    if late:
        problems.append(f"latency exceeded the target by more than "
                        f"{LATENCY_TOLERANCE_US} us: {late}")
    if not samples or (samples[-1].get("live_latency_us", float("inf"))
                       > TARGET_LATENCY_US + SETTLED_TOLERANCE_US):
        problems.append("latency did not return to the target after the steps")
    for rendition, expected in ((0, 1), (1, 0)):
        plain = [request.query
                 for request in playlist_requests_of(origin, rendition)
                 if "_HLS_msn" not in request.query]
        if len(plain) != expected:
            problems.append(f"expected {expected} tune-in request(s) for "
                            f"rendition {rendition}, saw {len(plain)}")
    return problems


SCENARIOS = {scenario.name: scenario for scenario in (
    Scenario("join", check=check_join, capture_evidence=True),
    Scenario("join-parts", origin=PART_ORIGIN, check=check_join,
             capture_evidence=True),
    Scenario("blocking-reload", check=check_blocking),
    Scenario("polling", options=("--set", "hls.ll.blocking_reload=false"),
             check=check_polling),
    Scenario("delta-updates", check=check_delta),
    Scenario("no-delta-updates", options=("--set", "hls.ll.delta_updates=false"),
             check=check_no_delta),
    Scenario("missing-history",
             faults=(ll_hls_origin.Fault("delta", 1, extra_skipped=100),),
             check=check_missing_history),
    Scenario("bad-request", faults=(ll_hls_origin.Fault("blocking", 5, status=400),),
             origin=PART_ORIGIN, check=check_bad_request, capture_evidence=True),
    Scenario("unavailable",
             faults=(ll_hls_origin.Fault("blocking", 5, status=503,
                                         hold_parts=UNAVAILABLE_HOLD_PARTS),),
             origin=PART_ORIGIN, options=OUTAGE_OPTIONS,
             check=check_unavailable, capture_evidence=True),
    Scenario("parts", origin=PART_ORIGIN, check=check_parts),
    Scenario("failing-hints", origin=FAILING_HINT_ORIGIN,
             check=check_failing_hints),
    Scenario("rendition-switch", origin=PART_ORIGIN, renditions=True,
             check=check_rendition_switch),
    Scenario("bandwidth-step", origin=STEP_ORIGIN, renditions=True,
             link=STEP_LINK, options=("--set", "abr.ll.estimator=request"),
             check=check_bandwidth_step),
    Scenario("no-preload-hints", origin=PART_ORIGIN,
             options=("--set", "hls.ll.preload_hints=false"),
             check=check_no_hints),
)}


def run_scenario(executable, fixtures, scenario):
    segments = [(fixtures / name).read_bytes() for name in SEGMENT_NAMES]
    origin_options = dict(scenario.origin)
    if scenario.renditions:
        origin_options["renditions"] = [
            [(fixtures / name).read_bytes() for name in names]
            for names in RENDITION_SEGMENT_NAMES]
    base_options = BASE_OPTIONS
    if scenario.link is not None:
        base_options = ()
        origin_options["link"] = ll_hls_origin.Link(scenario.link)
        origin_options["renditions"] = [
            [ll_hls_origin.pad_transport_stream(segment, size)
             for segment in rendition] * STEP_LOOPS
            for rendition, size in zip(origin_options["renditions"],
                                       STEP_SEGMENT_BYTES)]
        segments = origin_options["renditions"][0]
    with ll_hls_origin.LowLatencyOrigin(
            segments, faults=scenario.faults, **origin_options) as origin, \
            tempfile.TemporaryDirectory() as scratch:
        scratch = pathlib.Path(scratch)
        options = list(scenario.options)
        entry = origin.url()
        evidence = scratch / "evidence.log"
        if scenario.capture_evidence:
            options += ["--evidence", str(evidence)]
        if scenario.link is not None:
            entry = origin.url(ll_hls_origin.MULTIVARIANT_PATH)
        elif scenario.renditions:
            steps = scratch / "steps.json"
            steps.write_text(json.dumps({"schema": 1, "steps": [
                {"do": "play"},
                {"after": {"ms": SWITCH_AFTER_MS}, "do": "select_quality",
                 "index": 1}]}))
            options += ["--scenario", str(steps)]
            entry = origin.url(ll_hls_origin.MULTIVARIANT_PATH)
        origin.publish(INITIAL_PARTS)
        origin.start_pacing(PART_INTERVAL_SECONDS)
        if origin.link is not None:
            origin.link.start()
        try:
            result = subprocess.run(
                [executable, "--headless", *base_options, *options, entry],
                capture_output=True, check=False, timeout=RUN_TIMEOUT_SECONDS)
        except subprocess.TimeoutExpired:
            return [f"{scenario.name}: lux-cli did not finish within "
                    f"{RUN_TIMEOUT_SECONDS} s"]
        problems = []
        if result.returncode != 0:
            problems.append(f"expected exit 0, got {result.returncode}\n"
                            + result.stderr.decode(errors="replace"))
        if scenario.capture_evidence:
            if evidence.is_file():
                problems += scenario.check(origin, read_evidence(evidence))
            else:
                problems.append("lux-cli did not write playback evidence")
        else:
            problems += scenario.check(origin)
        log = "\n".join(
            f"  {request.path} {request.query} -> {request.status}"
            for request in origin.requests)
    return [f"{scenario.name}: {problem}\n{log}" for problem in problems]


def main(arguments=None):
    arguments = sys.argv[1:] if arguments is None else arguments
    executable, fixtures, names = arguments[0], pathlib.Path(arguments[1]), arguments[2:]
    unknown = [name for name in names if name not in SCENARIOS]
    if unknown:
        sys.stderr.write(f"Unknown scenarios: {', '.join(unknown)}\n")
        return 2
    problems = []
    for name in names or SCENARIOS:
        problems += run_scenario(executable, fixtures, SCENARIOS[name])
    for problem in problems:
        sys.stderr.write(problem + "\n")
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
