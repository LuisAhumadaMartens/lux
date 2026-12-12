import bisect
import struct

import audio_log
import evidence

SAMPLE_RATE = 48_000
DEVICE_FRAMES = 1024
DEVICE_BUFFER_US = (DEVICE_FRAMES * 1_000_000 + SAMPLE_RATE - 1) // SAMPLE_RATE
WINDOW_FRAMES = SAMPLE_RATE // 100
STABLE_WINDOWS = 3
FRAME = struct.Struct("<ff")


def tone(window):
    crossings = [0, 0]
    armed = [False, False]
    for frame in window:
        for channel, sample in enumerate(frame):
            if sample < -0.015:
                armed[channel] = True
            elif sample > 0.015 and armed[channel]:
                crossings[channel] += 1
                armed[channel] = False
    return tuple(count * 100 for count in crossings)


def matches(observed, expected):
    return all(abs(actual - wanted) <= 100 for actual, wanted in zip(observed, expected))


def spans_by_frame(spans, ticket):
    ends = [0]
    for span in spans:
        frames = span.get("frames", 0)
        if (span.ticket != ticket or span.get("sample_rate") != SAMPLE_RATE
                or not audio_log.is_timed(span) or frames <= 0
                or abs(span.get("duration_us") * SAMPLE_RATE - frames * 1_000_000)
                > SAMPLE_RATE):
            return None
        ends.append(ends[-1] + frames)
    return ends[1:]


def capture_windows(data, frames):
    if not data or len(data) % (FRAME.size * DEVICE_FRAMES):
        raise ValueError("the PCM capture has no complete device buffers")
    samples = memoryview(data)
    first = next((index for index, frame in enumerate(FRAME.iter_unpack(samples))
                  if frame != (0.0, 0.0)), None)
    if first is None:
        raise ValueError("the PCM capture is silent")
    start = first - first % DEVICE_FRAMES
    end = start + frames
    remainder = samples[end * FRAME.size:]
    if end * FRAME.size > len(samples) or any(
            frame != (0.0, 0.0) for frame in FRAME.iter_unpack(remainder)):
        raise ValueError("the PCM capture does not align with the rendered audio spans")
    previous_silent = False
    for frame in FRAME.iter_unpack(samples[first * FRAME.size:end * FRAME.size]):
        silent = frame == (0.0, 0.0)
        if silent and previous_silent:
            raise ValueError("consecutive silent PCM frames inside the rendered audio")
        previous_silent = silent
    window_bytes = WINDOW_FRAMES * FRAME.size
    return [tone(FRAME.iter_unpack(samples[offset:offset + window_bytes]))
            for offset in range(start * FRAME.size, end * FRAME.size - window_bytes + 1,
                                window_bytes)]


def manual_audio_switch_latency(log, expectation, *, capture=None):
    switch = expectation.audio_switch
    if switch is None:
        return evidence.not_evaluated("the expectation names no manual audio switch")
    if capture is None:
        return evidence.not_evaluated("no SDL PCM capture was supplied")
    trigger = next((record for record in log.of_kind("media_event")
                    if record.get("event") == "timeupdate"
                    and record.get("current_time_us", -1) >= switch.position_us), None)
    if trigger is None:
        return evidence.failed(f"no timeupdate reached {switch.position_us} us")
    selection = audio_log.select(log, expectation)
    if selection.problem:
        return evidence.failed(selection.problem)
    first = selection.spans[0]
    ends = spans_by_frame(selection.spans, first.ticket)
    if ends is None or first.time >= trigger.time:
        return evidence.failed("expected a single continuous 48 kHz run starting before the switch")
    try:
        windows = capture_windows(capture.read_bytes(), ends[-1])
    except (OSError, ValueError) as error:
        return evidence.failed(f"cannot align PCM capture: {error}")

    def span_at(frame):
        return selection.spans[bisect.bisect_right(ends, frame)]

    if not any(matches(observed, switch.initial_hz)
               for index, observed in enumerate(windows)
               if span_at((index + 1) * WINDOW_FRAMES - 1).time < trigger.time):
        return evidence.failed("the initial language was never audible before selection",
                               (trigger.line,))
    selected = [matches(observed, switch.selected_hz) for observed in windows]
    target = next((index for index in range(len(selected) - STABLE_WINDOWS + 1)
                   if all(selected[index:index + STABLE_WINDOWS])), None)
    if target is None:
        return evidence.failed("the selected language was never audible at the sink",
                               (trigger.line,))
    start = span_at(target * WINDOW_FRAMES)
    confirmed = span_at((target + STABLE_WINDOWS) * WINDOW_FRAMES - 1)
    lines = (trigger.line, start.line, confirmed.line)
    if start.time < trigger.time:
        return evidence.failed("the selected language was audible before selection", lines)
    if any(matches(observed, switch.initial_hz) for observed in windows[target + STABLE_WINDOWS:]):
        return evidence.failed("the initial language returned after the switch", lines)
    splice = next((record for record in log.of_kind("rendition")
                   if record.ticket == start.ticket and record.get("track") == start.get("track")
                   and record.get("index") == switch.rendition
                   and trigger.time <= record.time <= confirmed.time
                   and record.get("pts_us") is not None), None)
    if splice is None or abs(splice.get("pts_us") - start.get("pts_us")) > 2 * DEVICE_BUFFER_US:
        return evidence.failed("no matching audio rendition splice near the first switched PCM", lines)
    elapsed_us = (confirmed.time - trigger.time + 999) // 1_000 + DEVICE_BUFFER_US
    message = f"selected language confirmed at the sink within {elapsed_us} us"
    if elapsed_us > switch.max_latency_us:
        return evidence.failed(f"{message}, limit {switch.max_latency_us} us", (*lines, splice.line))
    return evidence.passed(message)


CHECKS = {"C16": manual_audio_switch_latency}
