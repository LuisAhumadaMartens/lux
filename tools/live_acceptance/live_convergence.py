import argparse
import dataclasses
import json
import pathlib
import statistics
import sys

import live_frame_latency
from live_acceptance import (Case, CheckFailed, expect_exit, live_samples, media_events,
                             read_evidence, require, run_case)

PLAY_SECONDS = 120
LL_DASH_PLAY_SECONDS = 150
LL_DASH_EDGE_LEAD_MS = round(
    (live_frame_latency.SEGMENT_SECONDS - live_frame_latency.LL_DASH_CHUNK_SECONDS) * 1000)
LL_DASH_TOLERANCE_MS = 500
SETTLED_NS = 10_000_000_000
JOIN_NS = 1_000_000_000
MIN_RATE = 970_000
NORMAL_RATE = 1_000_000
MAX_RATE = 1_030_000
MIN_MOVE_NS = 300_000_000
MAX_DRIFT_NS = 100_000_000
START_SETTINGS = {
    "hls": "hls.live.start_offset_ms",
    "ll-dash": "dash.live.start_delay_ms",
}


@dataclasses.dataclass(frozen=True)
class Scenario:
    protocol: str
    target_ms: int
    start_ms: int
    edge_lead_ms: int = 0
    tolerance_ms: int | None = None
    play_seconds: int = PLAY_SECONDS

    @property
    def behind(self):
        return self.start_ms - self.edge_lead_ms > self.target_ms


SCENARIOS = {
    "hls-behind": Scenario("hls", target_ms=4000, start_ms=5000),
    "hls-ahead": Scenario("hls", target_ms=5000, start_ms=3000),
    "ll-dash-behind": Scenario("ll-dash", target_ms=3000, start_ms=5300,
                               edge_lead_ms=LL_DASH_EDGE_LEAD_MS,
                               tolerance_ms=LL_DASH_TOLERANCE_MS,
                               play_seconds=LL_DASH_PLAY_SECONDS),
    "ll-dash-ahead": Scenario("ll-dash", target_ms=4000, start_ms=3300,
                              edge_lead_ms=LL_DASH_EDGE_LEAD_MS,
                              tolerance_ms=LL_DASH_TOLERANCE_MS,
                              play_seconds=LL_DASH_PLAY_SECONDS),
}


def settings(scenario):
    return {
        "decode.prefer_hardware": "never",
        "live.low_latency.enabled": "true" if scenario.protocol.startswith("ll-") else "false",
        "live.target_latency_ms": str(scenario.target_ms),
        START_SETTINGS[scenario.protocol]: str(scenario.start_ms),
    }


def median_latency(samples, begin_ns, end_ns):
    ages = [sample["latency_ns"] for sample in samples
            if begin_ns <= sample["presentation_ns"] < end_ns]
    require(ages, "no frame was presented in a measured window")
    return statistics.median(ages)


def check_convergence(scenario, records, samples):
    playing = media_events(records, "playing")
    require(playing, "playback did not reach playing")
    after = records[playing[0]:]
    for name in ("waiting", "seeking"):
        found = media_events(after, name)
        require(not found, f"playback raised {name} {len(found)} times after it started")
    targets = {sample.get("target_latency_us") for sample in live_samples(after)}
    require(targets == {scenario.target_ms * 1000},
            f"expected a target latency of {scenario.target_ms} ms, saw {targets} us")
    rates = [(record["t"], record["rate_millionths"]) for record in after
             if record.get("kind") == "clock" and record.get("rate_millionths")]
    outside = sorted({rate for _, rate in rates if not MIN_RATE <= rate <= MAX_RATE})
    require(not outside, f"the clock left the catch-up band: {outside} ppm")
    corrections = [rate for _, rate in rates if rate != NORMAL_RATE]
    side = "faster" if scenario.behind else "slower"
    require(corrections and all((rate > NORMAL_RATE) == scenario.behind for rate in corrections),
            f"expected only {side} than normal corrections, saw {sorted(set(corrections))} ppm")
    require(rates[-1][1] == NORMAL_RATE,
            f"the rate was still {rates[-1][1]} ppm when playback ended")
    last_correction = max(index for index, (_, rate) in enumerate(rates) if rate != NORMAL_RATE)
    settled_ns = rates[last_correction + 1][0]
    end_ns = samples[-1]["presentation_ns"] + 1
    require(end_ns - settled_ns >= SETTLED_NS,
            f"normal speed lasted only {(end_ns - settled_ns) / 1e9:.1f} s before the end")
    start_ns = records[playing[0]]["t"]
    join = median_latency(samples, start_ns, start_ns + JOIN_NS)
    middle_ns = end_ns - SETTLED_NS // 2
    earlier = median_latency(samples, end_ns - SETTLED_NS, middle_ns)
    final = median_latency(samples, middle_ns, end_ns)
    moved = join - final if scenario.behind else final - join
    require(moved >= MIN_MOVE_NS,
            f"the frame latency moved from {join / 1e9:.3f} s to {final / 1e9:.3f} s, "
            f"which is not {MIN_MOVE_NS / 1e9:.1f} s towards the target")
    require(abs(final - earlier) <= MAX_DRIFT_NS,
            f"the frame latency still drifts at normal speed: {earlier / 1e9:.3f} s "
            f"then {final / 1e9:.3f} s")
    if scenario.tolerance_ms is not None:
        error_ms = (final / 1e6) - scenario.target_ms
        require(abs(error_ms) <= scenario.tolerance_ms,
                f"the frame latency settled at {final / 1e9:.3f} s, which is not within "
                f"{scenario.tolerance_ms} ms of the {scenario.target_ms} ms target")
    return {"join_ns": join, "final_ns": final,
            "converged_after_ns": settled_ns - start_ns}


def run(lux_cli, directory, name):
    scenario = SCENARIOS[name]
    directory.mkdir(parents=True, exist_ok=True)
    report = directory / "convergence.json"
    report.unlink(missing_ok=True)
    origin = live_frame_latency.PROTOCOLS[scenario.protocol][0]
    with origin(directory) as url:
        case = Case(
            name=name, url=url, timeout_s=scenario.play_seconds + 30,
            steps=[{"do": "play"},
                   {"after": {"ms": scenario.play_seconds * 1000}, "do": "quit"}],
            settings=settings(scenario),
            check=lambda result, records: expect_exit(result, 0),
        )
        outcome = run_case(lux_cli, case, directory)
        require(outcome["passed"], outcome.get("reason", "live playback failed"))
    source = read_evidence((directory / "source.jsonl").read_text(encoding="utf-8"))
    records = read_evidence((directory / "evidence.jsonl").read_text(encoding="utf-8"))
    samples = live_frame_latency.frame_latencies(
        records, {record["frame"]: record["source_ns"] for record in source})
    result = check_convergence(scenario, records, samples)
    report.write_text(json.dumps({"scenario": name, **dataclasses.asdict(scenario), **result},
                                 indent=2) + "\n", encoding="utf-8")
    return report


def main(argv=None):
    parser = argparse.ArgumentParser(
        description="Start desktop live playback off target and check that latency converges.")
    parser.add_argument("lux_cli")
    parser.add_argument("output", type=pathlib.Path)
    parser.add_argument("--scenario", action="append", choices=SCENARIOS,
                        help="run only this scenario; repeat to run several")
    args = parser.parse_args(argv)
    failed = False
    for name in args.scenario or SCENARIOS:
        try:
            report = run(args.lux_cli, args.output / name, name)
            print(report.read_text(encoding="utf-8"), end="", flush=True)
        except (CheckFailed, OSError, ValueError) as error:
            print(f"Live convergence {name}: {error}", file=sys.stderr, flush=True)
            failed = True
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
