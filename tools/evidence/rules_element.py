import fractions

import evidence
import video_log

MIN_BASELINE_NS = 1_000_000_000
SEEK_BOUNDARY_EVENTS = frozenset({"seeking", "emptied", "loadstart"})
STATES = frozenset({"ready", "presenting", "starved", "end_of_stream"})
AFTER = {
    "start": {"ready": "ready"},
    "ready": {"presenting": "presenting"},
    "presenting": {"ready": "ready", "starved": "start"},
}


def _ordered(records):
    return sorted(records, key=lambda record: record.time)


def _port_problems(states):
    problems = []
    groups = {}
    for record in _ordered(states):
        groups.setdefault(record.ticket, []).append(record)
    for ticket in sorted(groups):
        phase = "start"
        shown = None
        ended_tracks = set()
        finished = None
        for record in groups[ticket]:
            name = record.get("state")
            if name not in STATES:
                problems.append((
                    f"ticket {ticket}: the state {name} is not known",
                    (record.line,)))
                continue
            if finished is not None:
                problems.append((
                    f"ticket {ticket}: {name} follows the end of the stream",
                    (finished.line, record.line)))
                continue
            if name == "end_of_stream":
                track = record.get("track")
                if track is None:
                    finished = record
                elif track in ended_tracks:
                    problems.append((
                        f"ticket {ticket}: track {track} ends twice",
                        (record.line,)))
                ended_tracks.add(track)
                continue
            following = AFTER[phase].get(name)
            if following is None:
                after = shown.get("state") if shown else "the start of the generation"
                problems.append((
                    f"ticket {ticket}: {name} cannot follow {after}",
                    tuple(r.line for r in (shown, record) if r)))
            else:
                phase = following
            shown = record
    return problems


def _element_problems(log):
    problems = []
    pending = None
    ended = None
    after_end = None
    walk = _ordered(
        log.of_kind("media_event", "seek", "video_presented", "player_state"))
    for record in walk:
        if record.kind == "seek":
            after_end = None
        elif record.kind == "player_state":
            if record.get("state") == "end_of_stream" and record.get("track") is None:
                after_end = record
        elif record.kind == "video_presented":
            if after_end is not None:
                problems.append((
                    f"a frame at {record.get('pts_us')} us is presented after "
                    f"the stream ended",
                    (after_end.line, record.line)))
        else:
            name = record.get("event")
            if name == "seeking":
                pending = record
            elif name == "seeked":
                if pending is None:
                    problems.append((
                        "seeked has no seeking before it", (record.line,)))
                pending = None
            elif name == "ended":
                if ended is not None:
                    problems.append((
                        "ended fires twice with no seek or load between",
                        (ended.line, record.line)))
                ended = record
                after_end = record
            if name in SEEK_BOUNDARY_EVENTS:
                ended = None
                after_end = None
    if pending is not None:
        problems.append((
            "a seeking event is never followed by seeked", (pending.line,)))
    return problems


def _has_ended(log):
    events = log.of_kind("media_event")
    if events:
        return any(record.get("event") == "ended" for record in events)
    return any(record.get("state") == "end_of_stream"
               and record.get("track") is None
               for record in log.of_kind("player_state"))


def state_and_event_grammar(log, expectation):
    states = log.of_kind("player_state")
    if not states and not log.of_kind("media_event"):
        return evidence.not_evaluated(
            "the log has no player_state or media_event record")
    problems = _port_problems(states) + _element_problems(log)
    if expectation.ends and not _has_ended(log):
        problems.append(("the log never reaches ended", ()))
    if problems:
        return video_log.collect(problems)
    return evidence.passed()


def _waiting_wait_kind(last):
    if last == "playing":
        return None
    if last == "seeking":
        return "seek"
    return "start"


def waiting_events(log, expectation):
    events = log.of_kind("media_event")
    if not events:
        return evidence.not_evaluated("the log has no media_event record")
    counted = []
    skipped = {"start": 0, "seek": 0}
    last = None
    for record in _ordered(events):
        name = record.get("event")
        if name in ("playing", "seeking", "play", "emptied"):
            last = name
        elif name == "waiting":
            kind = _waiting_wait_kind(last)
            if kind is None:
                counted.append(record)
            else:
                skipped[kind] += 1
    allowed = expectation.allow.waiting_events
    detail = (f"{skipped['start']} start waits and {skipped['seek']} seek "
              "waits skipped")
    if len(counted) > allowed:
        return evidence.failed(
            f"{len(counted)} waiting events occurred and {allowed} may; "
            f"{detail}",
            [record.line for record in counted])
    return evidence.passed(
        f"{len(counted)} waiting events; {detail}")


def _snapped_back(seek):
    target = seek.get("target_us")
    resolved = seek.get("resolved_us")
    return (seek.get("mode") == "fast" and target is not None
            and resolved is not None and resolved < target)


def _at_pending_target(event, seek):
    return (seek is not None and event is not None
            and event.get("event") in ("seeking", "progress")
            and event.get("current_time_us") == seek.get("target_us"))


def current_time_never_decreases(log, expectation):
    walk = _ordered(log.of_kind("media_event", "seek"))
    if not any(record.kind == "media_event" for record in walk):
        return evidence.not_evaluated("the log has no media_event record")
    problems = []
    last = None
    fast_seek = None
    for record in walk:
        if record.kind == "seek":
            fast_seek = record if _snapped_back(record) else None
            if not _at_pending_target(last, fast_seek):
                last = None
            continue
        name = record.get("event")
        if name in SEEK_BOUNDARY_EVENTS:
            last = None
            if name != "seeking":
                fast_seek = None
        current = record.get("current_time_us")
        if current is None:
            continue
        if last is not None and current < last.get("current_time_us"):
            snapped = (_at_pending_target(last, fast_seek)
                       and current >= fast_seek.get("resolved_us"))
            if not snapped:
                problems.append((
                    f"currentTime went back from {last.get('current_time_us')} us "
                    f"to {current} us at {name} with no seek between",
                    (last.line, record.line)))
        if not _at_pending_target(record, fast_seek):
            fast_seek = None
        last = record
    if problems:
        return video_log.collect(problems)
    return evidence.passed()


def _slope(points):
    count = len(points)
    first = points[0][0]
    xs = [x - first for x, _ in points]
    ys = [y for _, y in points]
    sum_x = sum(xs)
    sum_y = sum(ys)
    sum_xy = sum(x * y for x, y in zip(xs, ys))
    sum_xx = sum(x * x for x in xs)
    denominator = count * sum_xx - sum_x * sum_x
    if denominator == 0:
        return None
    return fractions.Fraction(count * sum_xy - sum_x * sum_y, denominator)


def _segments(log):
    groups = {}
    for record in _ordered(log.of_kind("clock", "video_presented", "player_state")):
        groups.setdefault(record.ticket, []).append(record)
    for ticket in sorted(groups):
        rate = None
        points = []
        anchor = None
        for record in groups[ticket]:
            if record.kind == "clock":
                if rate is not None:
                    yield ticket, anchor, rate, points
                rate = None
                points = []
                millionths = record.get("rate_millionths")
                if millionths is not None and millionths > 0:
                    rate = fractions.Fraction(millionths, 1_000_000)
                    anchor = record
            if rate is None or record.get("clock_us") is None:
                continue
            points.append(record)
        if rate is not None:
            yield ticket, anchor, rate, points


def clock_rate(log, expectation):
    if not log.of_kind("clock"):
        return evidence.not_evaluated("the log has no clock record")
    tolerance = expectation.allow.clock_rate_ppm
    requested = expectation.clock_rate_millionths
    measured = 0
    problems = []
    for ticket, anchor, rate, points in _segments(log):
        if requested is not None and anchor.get("rate_millionths") != requested:
            problems.append((
                f"ticket {ticket}: the running clock reports "
                f"{anchor.get('rate_millionths')} millionths and the run "
                f"requires {requested}", (anchor.line,)))
            continue
        if len(points) < 2:
            continue
        if points[-1].time - points[0].time < MIN_BASELINE_NS:
            continue
        slope = _slope([(record.time, record.get("clock_us") * 1000)
                        for record in points])
        if slope is None:
            continue
        measured += 1
        if abs(slope - rate) * 1_000_000 > tolerance * rate:
            parts = (slope / rate - 1) * 1_000_000
            problems.append((
                f"ticket {ticket}: the clock advanced at {float(slope):.6f} "
                f"times monotonic time from {points[0].time} to "
                f"{points[-1].time} ns and the clock record at {anchor.time} "
                f"ns says {float(rate):.6f}, {round(parts)} ppm off with "
                f"{tolerance} ppm allowed",
                (anchor.line, points[0].line, points[-1].line)))
    if problems:
        return video_log.collect(problems)
    if not measured:
        return evidence.not_evaluated(
            "no stretch of presenting lasts a second with a clock reading")
    return evidence.passed(f"{measured} stretches of presenting measured")


CHECKS = {
    "C10": state_and_event_grammar,
    "C11": waiting_events,
    "C12": current_time_never_decreases,
    "C13": clock_rate,
}
