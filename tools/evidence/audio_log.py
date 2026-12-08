import bisect
import dataclasses
import fractions

AUDIO_KINDS = (
    "audio_rendered", "audio_silence", "audio_skipped", "audio_latency")
NS_PER_US = 1000
US_PER_SECOND = 1_000_000
NS_PER_SECOND = 1_000_000_000


@dataclasses.dataclass(frozen=True)
class Selection:
    spans: tuple = ()
    silences: tuple = ()
    skips: tuple = ()
    latencies: tuple = ()
    problem: str = ""


def select(log, expectation):
    records = log.of_kind(*AUDIO_KINDS)
    wanted = expectation.audio.track if expectation.audio else None
    if wanted is not None:
        records = tuple(
            record for record in records if record.get("track") == wanted)
        if not records:
            return Selection(problem=f"the log has no audio records of track {wanted}")
    elif not records:
        return Selection(problem="the log has no audio records")
    elif len({record.get("track") for record in records}) > 1:
        return Selection(
            problem="the log has audio records of several tracks and the "
                    "expectation names none")
    ordered = sorted(records, key=lambda record: record.time)

    def of(kind):
        return tuple(record for record in ordered if record.kind == kind)

    spans = of("audio_rendered")
    if not spans:
        return Selection(problem="the log has no audio_rendered record")
    return Selection(
        spans=spans, silences=of("audio_silence"), skips=of("audio_skipped"),
        latencies=of("audio_latency"))


def by_ticket(records):
    groups = {}
    for record in records:
        groups.setdefault(record.ticket, []).append(record)
    return {ticket: tuple(groups[ticket]) for ticket in sorted(groups)}


def sample_us(record):
    rate = record.get("sample_rate")
    if rate is None or rate <= 0:
        return None
    return fractions.Fraction(US_PER_SECOND, rate)


def is_timed(span):
    return (span.get("pts_us") is not None
            and span.get("duration_us") is not None
            and sample_us(span) is not None)


def end_us(span):
    return span.get("pts_us") + span.get("duration_us")


def wall_ns(span):
    frames = span.get("frames")
    rate = span.get("sample_rate")
    if not frames or not rate or rate <= 0:
        return None
    return fractions.Fraction(frames * NS_PER_SECOND, rate)


def media_per_wall(span):
    wall = wall_ns(span)
    duration = span.get("duration_us")
    if wall is None or duration is None:
        return None
    return fractions.Fraction(duration * NS_PER_US) / wall


class Timeline:
    def __init__(self, records):
        self.records = tuple(records)
        self.times = [record.time for record in self.records]

    def last_at(self, time_ns):
        index = bisect.bisect_right(self.times, time_ns) - 1
        if index < 0:
            return None
        return self.records[index]

    def position(self, time_ns):
        span = self.last_at(time_ns)
        if span is None:
            return None
        wall = wall_ns(span)
        rate = media_per_wall(span)
        pts = span.get("pts_us")
        if wall is None or rate is None or pts is None or rate <= 0:
            return None
        elapsed = time_ns - span.time
        if elapsed >= wall:
            return None
        return pts + fractions.Fraction(elapsed, NS_PER_US) * rate, rate

    def latency(self, time_ns):
        record = self.last_at(time_ns)
        if record is None:
            return None
        return record.get("latency_us")
