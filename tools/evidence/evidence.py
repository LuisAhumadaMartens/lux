import dataclasses
import fractions
import json

SCHEMA = 1
PASSED = "passed"
FAILED = "failed"
NOT_EVALUATED = "not_evaluated"
INTEGRITY = "C0"
DEFAULT_AV_OFFSET_US = (-60000, 40000)
DEFAULT_CLOCK_RATE_PPM = 2000
MAX_STREAM = 63
INTEGER_FIELDS = frozenset({
    "t", "ticket", "track", "pts_us", "clock_us", "duration_us", "stream",
    "frame", "frames", "sample_rate", "latency_us", "current_time_us",
    "target_us", "resolved_us", "index", "bitrate", "count", "rate_millionths", "port_api",
    "presented_frames"})
TEXT_FIELDS = frozenset({"state", "reason", "event", "mode"})
PORT_KINDS = frozenset({
    "port_attached", "player_state", "clock", "video_presented",
    "video_dropped", "video_displayed", "audio_rendered", "audio_silence",
    "audio_skipped", "audio_latency"})
ELEMENT_KINDS = frozenset({"media_event", "seek", "rendition"})
KINDS = PORT_KINDS | ELEMENT_KINDS | {"lost"}


class EvidenceError(Exception):
    pass


@dataclasses.dataclass(frozen=True)
class RuleInfo:
    identifier: str
    title: str
    port: bool


RULES = (
    RuleInfo("C0", "the log is complete", False),
    RuleInfo("C1", "every frame once and in order", True),
    RuleInfo("C2", "frame count to the end", True),
    RuleInfo("C3", "first frame after a seek", True),
    RuleInfo("C4", "no output of an old generation", True),
    RuleInfo("C5", "presentation time agrees with the stamp", True),
    RuleInfo("C6", "frames taken on time", True),
    RuleInfo("C7", "audio continuity", True),
    RuleInfo("C8", "audio onset after a seek", True),
    RuleInfo("C9", "audio and video offset", True),
    RuleInfo("C10", "state and event grammar", True),
    RuleInfo("C11", "waiting events", False),
    RuleInfo("C12", "currentTime never decreases", False),
    RuleInfo("C13", "clock rate", True),
    RuleInfo("C14", "rendition of each frame", True),
    RuleInfo("C15", "manual video switch latency", True),
    RuleInfo("C16", "manual audio switch latency at the sink", True),
)
RULE_IDS = tuple(info.identifier for info in RULES)


@dataclasses.dataclass(frozen=True)
class Record:
    line: int
    kind: str
    fields: dict

    def get(self, name, default=None):
        return self.fields.get(name, default)

    @property
    def time(self):
        return self.fields.get("t")

    @property
    def ticket(self):
        return self.fields.get("ticket", 0)


@dataclasses.dataclass(frozen=True)
class Log:
    header: dict
    records: tuple

    def of_kind(self, *kinds):
        return tuple(record for record in self.records if record.kind in kinds)


@dataclasses.dataclass(frozen=True)
class Stream:
    first_pts_us: int = 0
    rendition: int | None = None


@dataclasses.dataclass(frozen=True)
class Video:
    frame_rate: fractions.Fraction
    frames: int
    track: int | None = None
    key_frame_interval: int | None = None
    streams: dict = dataclasses.field(default_factory=dict)

    @property
    def frame_duration_us(self):
        return fractions.Fraction(1_000_000) / self.frame_rate


@dataclasses.dataclass(frozen=True)
class Audio:
    track: int | None = None


@dataclasses.dataclass(frozen=True)
class VideoSwitch:
    position_us: int
    rendition: int
    max_latency_us: int


@dataclasses.dataclass(frozen=True)
class AudioSwitch:
    position_us: int
    rendition: int
    max_latency_us: int
    initial_hz: tuple
    selected_hz: tuple


@dataclasses.dataclass(frozen=True)
class Allow:
    dropped_frames: int = 0
    waiting_events: int = 0
    silent_frames: int = 0
    skipped_audio_frames: int = 0
    lateness_us: int | None = None
    replaced_seeks: int | None = None
    old_frames_after_seeked: int = 0
    clock_rate_ppm: int = DEFAULT_CLOCK_RATE_PPM
    av_offset_us: tuple = DEFAULT_AV_OFFSET_US


@dataclasses.dataclass(frozen=True)
class Expectation:
    require: tuple
    ends: bool = True
    video: Video | None = None
    audio: Audio | None = None
    allow: Allow = Allow()
    clock_rate_millionths: int | None = None
    video_switch: VideoSwitch | None = None
    audio_switch: AudioSwitch | None = None

    def needs_port(self):
        return any(info.port for info in RULES if info.identifier in self.require)


@dataclasses.dataclass(frozen=True)
class Outcome:
    status: str
    message: str = ""
    lines: tuple = ()


def passed(message=""):
    return Outcome(PASSED, message)


def failed(message, lines=()):
    return Outcome(FAILED, message, tuple(lines))


def not_evaluated(message):
    return Outcome(NOT_EVALUATED, message)


def _is_integer(value):
    return isinstance(value, int) and not isinstance(value, bool)


def _parse_line(number, text):
    try:
        value = json.loads(text)
    except json.JSONDecodeError as error:
        raise EvidenceError(f"line {number}: not JSON ({error.msg})") from error
    if not isinstance(value, dict):
        raise EvidenceError(f"line {number}: not an object")
    kind = value.get("kind")
    if not isinstance(kind, str) or not kind:
        raise EvidenceError(f"line {number}: no kind")
    return value


def _check_header(header):
    schema = header.get("schema")
    if header.get("kind") != "header":
        raise EvidenceError("line 1: the first line is not a header")
    if not _is_integer(schema):
        raise EvidenceError("line 1: the header has no schema number")
    if schema != SCHEMA:
        raise EvidenceError(f"line 1: schema {schema} is not known")
    if not isinstance(header.get("producer"), str) or not header["producer"]:
        raise EvidenceError("line 1: the header names no producer")


def _check_record(number, value):
    if value["kind"] == "header":
        raise EvidenceError(f"line {number}: a second header")
    for name, field in value.items():
        if name in INTEGER_FIELDS and not _is_integer(field):
            raise EvidenceError(f"line {number}: {name} is not an integer")
        if name in TEXT_FIELDS and not isinstance(field, str):
            raise EvidenceError(f"line {number}: {name} is not text")
    if value["kind"] in KINDS and "t" not in value:
        raise EvidenceError(f"line {number}: no time")
    if value.get("ticket", 0) < 0 or value.get("t", 0) < 0:
        raise EvidenceError(f"line {number}: a negative time or ticket")


def read_log(text):
    lines = text.split("\n")
    if lines and lines[-1] == "":
        lines.pop()
    if not lines:
        raise EvidenceError("the log is empty")
    header = _parse_line(1, lines[0])
    _check_header(header)
    records = []
    for number, line in enumerate(lines[1:], start=2):
        value = _parse_line(number, line)
        _check_record(number, value)
        records.append(Record(number, value["kind"], value))
    return Log(header, tuple(records))


def _object(value, where, known):
    if not isinstance(value, dict):
        raise EvidenceError(f"{where} is not an object")
    unknown = sorted(set(value) - known)
    if unknown:
        raise EvidenceError(f"{where} has unknown fields: {', '.join(unknown)}")
    return value


def _count(value, where, minimum=0):
    if not _is_integer(value) or value < minimum:
        raise EvidenceError(f"{where} is not an integer of at least {minimum}")
    return value


def _optional_count(source, name, where, minimum=0):
    if name not in source:
        return None
    return _count(source[name], f"{where}.{name}", minimum)


def _pair(value, where):
    if (not isinstance(value, list) or len(value) != 2
            or not all(_is_integer(item) for item in value)):
        raise EvidenceError(f"{where} is not a pair of integers")
    return value[0], value[1]


def _streams(value):
    streams = {}
    for name, entry in _object(value, "video.streams", set(value)).items():
        if not name.isascii() or not name.isdigit() or int(name) > MAX_STREAM:
            raise EvidenceError(f"video.streams.{name} is not a stream number")
        where = f"video.streams.{name}"
        entry = _object(entry, where, {"first_pts_us", "rendition"})
        first = entry.get("first_pts_us", 0)
        if not _is_integer(first):
            raise EvidenceError(f"{where}.first_pts_us is not an integer")
        streams[int(name)] = Stream(
            first, _optional_count(entry, "rendition", where))
    return streams


def _video(value):
    value = _object(value, "video", {
        "track", "frame_rate", "frames", "key_frame_interval", "streams"})
    if "frame_rate" not in value or "frames" not in value:
        raise EvidenceError("video needs frame_rate and frames")
    numerator, denominator = _pair(value["frame_rate"], "video.frame_rate")
    if numerator <= 0 or denominator <= 0:
        raise EvidenceError("video.frame_rate is not positive")
    return Video(
        frame_rate=fractions.Fraction(numerator, denominator),
        frames=_count(value["frames"], "video.frames", 1),
        track=_optional_count(value, "track", "video"),
        key_frame_interval=_optional_count(
            value, "key_frame_interval", "video", 1),
        streams=_streams(value.get("streams", {})))


def _audio(value):
    value = _object(value, "audio", {"track"})
    return Audio(track=_optional_count(value, "track", "audio"))


def _video_switch(value):
    fields = {"position_us", "rendition", "max_latency_us"}
    value = _object(value, "video_switch", fields)
    if value.keys() != fields:
        raise EvidenceError("video_switch needs position_us, rendition and max_latency_us")
    return VideoSwitch(
        position_us=_count(value["position_us"], "video_switch.position_us", 1),
        rendition=_count(value["rendition"], "video_switch.rendition"),
        max_latency_us=_count(value["max_latency_us"], "video_switch.max_latency_us", 1))


def _audio_switch(value):
    fields = {"position_us", "rendition", "max_latency_us", "initial_hz", "selected_hz"}
    value = _object(value, "audio_switch", fields)
    if value.keys() != fields:
        raise EvidenceError("audio_switch needs position_us, rendition, max_latency_us, "
                            "initial_hz and selected_hz")
    initial = _pair(value["initial_hz"], "audio_switch.initial_hz")
    selected = _pair(value["selected_hz"], "audio_switch.selected_hz")
    if (any(not 300 <= hz <= 20_000 for hz in (*initial, *selected))
            or not any(abs(before - after) > 200 for before, after in zip(initial, selected))):
        raise EvidenceError("audio_switch needs distinct stereo tone signatures")
    return AudioSwitch(
        position_us=_count(value["position_us"], "audio_switch.position_us", 1),
        rendition=_count(value["rendition"], "audio_switch.rendition"),
        max_latency_us=_count(value["max_latency_us"], "audio_switch.max_latency_us", 1),
        initial_hz=initial,
        selected_hz=selected)


def _allow(value):
    names = {field.name for field in dataclasses.fields(Allow)}
    value = _object(value, "allow", names)
    fields = {}
    for name in names - {"av_offset_us"}:
        found = _optional_count(value, name, "allow")
        if found is not None:
            fields[name] = found
    if "av_offset_us" in value:
        low, high = _pair(value["av_offset_us"], "allow.av_offset_us")
        if low > high:
            raise EvidenceError("allow.av_offset_us is not ordered")
        fields["av_offset_us"] = (low, high)
    return Allow(**fields)


def _require(value):
    if not isinstance(value, list) or not value:
        raise EvidenceError("require is not a list of rules")
    for identifier in value:
        if identifier not in RULE_IDS:
            raise EvidenceError(f"require names an unknown rule: {identifier}")
    if len(set(value)) != len(value):
        raise EvidenceError("require names a rule twice")
    required = set(value) | {INTEGRITY}
    return tuple(identifier for identifier in RULE_IDS if identifier in required)


def read_expectation(text):
    try:
        value = json.loads(text)
    except json.JSONDecodeError as error:
        raise EvidenceError(f"the expectation is not JSON ({error.msg})") from error
    value = _object(value, "the expectation", {
        "schema", "require", "ends", "video", "audio", "allow",
        "clock_rate_millionths", "video_switch", "audio_switch"})
    if value.get("schema") != SCHEMA or not _is_integer(value.get("schema")):
        raise EvidenceError("the expectation has no known schema number")
    if "require" not in value:
        raise EvidenceError("the expectation requires no rule")
    ends = value.get("ends", True)
    if not isinstance(ends, bool):
        raise EvidenceError("ends is not a boolean")
    return Expectation(
        require=_require(value["require"]),
        ends=ends,
        video=_video(value["video"]) if "video" in value else None,
        audio=_audio(value["audio"]) if "audio" in value else None,
        allow=_allow(value.get("allow", {})),
        clock_rate_millionths=_optional_count(
            value, "clock_rate_millionths", "expectation", 1),
        video_switch=_video_switch(value["video_switch"]) if "video_switch" in value else None,
        audio_switch=_audio_switch(value["audio_switch"]) if "audio_switch" in value else None)


def evaluate(log, expectation, checks):
    results = []
    for info in RULES:
        check = checks.get(info.identifier)
        if check is None:
            outcome = not_evaluated("the checker has no check for this rule")
        else:
            outcome = check(log, expectation)
        results.append((info, outcome))
    return results


def unreadable(message):
    results = []
    for info in RULES:
        if info.identifier == INTEGRITY:
            results.append((info, failed(message)))
        else:
            results.append((info, not_evaluated("the log could not be read")))
    return results


def verdict(results, expectation):
    required = set(expectation.require) if expectation else {INTEGRITY}
    for info, outcome in results:
        if info.identifier in required and outcome.status != PASSED:
            return FAILED
    return PASSED


def report(results, expectation):
    required = set(expectation.require) if expectation else {INTEGRITY}
    return {
        "schema": SCHEMA,
        "result": verdict(results, expectation),
        "rules": [{
            "id": info.identifier,
            "title": info.title,
            "required": info.identifier in required,
            "status": outcome.status,
            "message": outcome.message,
            "lines": list(outcome.lines),
        } for info, outcome in results],
    }
