import dataclasses
import math

import evidence

VIDEO_KINDS = ("video_presented", "video_dropped")
REFUSED = "refused"


@dataclasses.dataclass(frozen=True)
class Frame:
    ticket: int
    presented: evidence.Record | None
    dropped: evidence.Record | None

    @property
    def record(self):
        return self.presented if self.presented is not None else self.dropped

    @property
    def lines(self):
        return tuple(
            record.line for record in (self.presented, self.dropped)
            if record is not None)

    @property
    def stamp(self):
        stream = self.record.get("stream")
        index = self.record.get("frame")
        if stream is None or index is None:
            return None
        return stream, index

    @property
    def stream(self):
        return self.record.get("stream")

    @property
    def index(self):
        return self.record.get("frame")

    @property
    def pts_us(self):
        return self.record.get("pts_us")

    @property
    def was_dropped(self):
        return self.dropped is not None


@dataclasses.dataclass(frozen=True)
class Selection:
    frames: tuple = ()
    problem: str = ""


def _merge(records):
    frames = []
    pending = {}
    for record in records:
        pts = record.get("pts_us")
        key = (record.ticket, pts)
        if (record.kind == "video_dropped" and pts is not None
                and record.get("reason") == REFUSED and key in pending):
            position = pending.pop(key)
            frames[position] = dataclasses.replace(
                frames[position], dropped=record)
        elif record.kind == "video_presented":
            frames.append(Frame(record.ticket, record, None))
            if pts is not None:
                pending[key] = len(frames) - 1
        else:
            frames.append(Frame(record.ticket, None, record))
    return tuple(frames)


def select(log, expectation):
    records = log.of_kind(*VIDEO_KINDS)
    wanted = expectation.video.track if expectation.video else None
    if wanted is not None:
        records = tuple(
            record for record in records if record.get("track") == wanted)
        if not records:
            return Selection(problem=f"the log has no video records of track {wanted}")
    elif not records:
        return Selection(problem="the log has no video records")
    elif len({record.get("track") for record in records}) > 1:
        return Selection(
            problem="the log has video records of several tracks and the "
                    "expectation names none")
    ordered = sorted(records, key=lambda record: record.time)
    return Selection(frames=_merge(ordered))


def has_stamps(frames):
    return any(frame.stamp is not None for frame in frames)


def first_pts_us(video, stream):
    entry = video.streams.get(stream)
    return entry.first_pts_us if entry is not None else 0


def frame_start_us(video, stream, index):
    return first_pts_us(video, stream) + index * video.frame_duration_us


def frame_index_at(video, stream, time_us):
    return math.floor(
        (time_us - first_pts_us(video, stream)) / video.frame_duration_us)


def by_ticket(frames):
    groups = {}
    for frame in frames:
        groups.setdefault(frame.ticket, []).append(frame)
    return {ticket: tuple(groups[ticket]) for ticket in sorted(groups)}


def collect(problems):
    message = problems[0][0]
    if len(problems) > 1:
        message += f" (and {len(problems) - 1} more)"
    lines = sorted({number for _, numbers in problems for number in numbers})
    return evidence.failed(message, lines)
