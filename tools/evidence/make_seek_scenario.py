#!/usr/bin/env python3
import argparse
import json
import pathlib
import sys

MASK = (1 << 64) - 1


def splitmix64(seed):
    state = seed & MASK
    while True:
        state = (state + 0x9E3779B97F4A7C15) & MASK
        value = state
        value = ((value ^ (value >> 30)) * 0xBF58476D1CE4E5B9) & MASK
        value = ((value ^ (value >> 27)) * 0x94D049BB133111EB) & MASK
        yield value ^ (value >> 31)


def positions(seed, count, duration_us):
    stream = splitmix64(seed)
    return [next(stream) % duration_us for _ in range(count)]


def make_scenario(seed, count, duration_us, storm=False, mode="accurate",
                  settle_ms=None, paused=False):
    steps = [] if paused else [{"do": "play"}]
    first_event = "loadedmetadata" if paused else "playing"
    for index, target_us in enumerate(positions(seed, count, duration_us)):
        step = {"do": "seek", "target_us": target_us, "mode": mode}
        if index == 0:
            step = {"after": {"event": first_event}, **step}
        elif storm:
            pass
        elif settle_ms is not None:
            step = {"after": {"ms": settle_ms}, **step}
        else:
            step = {"after": {"event": "seeked"}, **step}
        steps.append(step)
    if settle_ms is not None:
        steps.append({"after": {"ms": settle_ms}, "do": "quit"})
    return {"schema": 1, "steps": steps}


def render(scenario):
    lines = [json.dumps(step, separators=(",", ":")) for step in scenario["steps"]]
    return '{"schema":1,"steps":[\n' + ",\n".join(lines) + "\n]}\n"


def positive(text):
    value = int(text)
    if value < 1:
        raise argparse.ArgumentTypeError("must be at least 1")
    return value


def main(arguments=None, output=sys.stdout):
    parser = argparse.ArgumentParser(
        description="Write a lux-cli scenario of seeks to pseudo-random positions.")
    parser.add_argument("--seed", type=int, required=True)
    parser.add_argument("--count", type=positive, required=True)
    parser.add_argument("--duration-us", type=positive, required=True)
    parser.add_argument("--storm", action="store_true")
    parser.add_argument("--mode", choices=("accurate", "fast"), default="accurate")
    parser.add_argument("--settle-ms", type=positive)
    parser.add_argument("--paused", action="store_true")
    parser.add_argument("--output", type=pathlib.Path)
    options = parser.parse_args(arguments)
    if options.seed < 0:
        parser.error("--seed must not be negative")
    if options.paused and options.settle_ms is None:
        parser.error("--paused needs --settle-ms, because a paused run never ends")
    text = render(
        make_scenario(
            options.seed, options.count, options.duration_us, options.storm,
            options.mode, options.settle_ms, options.paused))
    if options.output is None:
        output.write(text)
    else:
        options.output.write_text(text, encoding="utf-8")
    return 0


if __name__ == "__main__":
    sys.exit(main())
