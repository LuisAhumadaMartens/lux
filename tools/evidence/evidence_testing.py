import json

import evidence

HEADER = '{"schema":1,"kind":"header","producer":"umbra"}'
FRAME_RATE = (30, 1)
FRAME_US = 1_000_000 // 30


def line(kind, time, **fields):
    value = {"t": time, "kind": kind}
    value.update(fields)
    return json.dumps(value, separators=(",", ":"))


def attached(time=1, ticket=1):
    return line("port_attached", time, ticket=ticket, port_api=16)


def presented(time, ticket, frame, stream=0, track=1, clock=None, pts=None,
              stamped=True, counted=None):
    fields = {
        "ticket": ticket, "track": track,
        "pts_us": frame * FRAME_US if pts is None else pts,
        "duration_us": FRAME_US}
    if clock is not None:
        fields["clock_us"] = clock
    if stamped:
        fields["stream"] = stream
        fields["frame"] = frame
    if counted is not None:
        fields["presented_frames"] = counted
    return line("video_presented", time, **fields)


def dropped(time, ticket, frame, reason="late", stream=0, track=1, pts=None,
            stamped=True):
    fields = {
        "ticket": ticket, "track": track,
        "pts_us": frame * FRAME_US if pts is None else pts,
        "duration_us": FRAME_US, "reason": reason}
    if stamped:
        fields["stream"] = stream
        fields["frame"] = frame
    return line("video_dropped", time, **fields)


def state(time, ticket, name="presenting", clock=0, track=None):
    fields = {"ticket": ticket, "state": name, "clock_us": clock}
    if track is not None:
        fields["track"] = track
    return line("player_state", time, **fields)


def clock_record(time, ticket, clock, rate=1_000_000):
    return line("clock", time, ticket=ticket, clock_us=clock,
                rate_millionths=rate)


def event(time, name, current=0):
    return line("media_event", time, event=name, current_time_us=current)


def seek(time, ticket, target, mode="accurate", resolved=None):
    return line("seek", time, ticket=ticket, mode=mode, target_us=target,
                resolved_us=target if resolved is None else resolved)


def rendition(time, ticket, index, pts=0, track=1):
    return line("rendition", time, ticket=ticket, track=track, pts_us=pts,
                index=index, bitrate=800000)


def audio(time, ticket, pts=0, frames=480, track=2, duration=None,
          sample_rate=48000):
    if duration is None:
        duration = frames * 1_000_000 // sample_rate
    return line("audio_rendered", time, ticket=ticket, track=track,
                pts_us=pts, duration_us=duration, frames=frames,
                sample_rate=sample_rate)


def silence(time, ticket, pts=0, frames=480, reason="underrun", track=2):
    return line("audio_silence", time, ticket=ticket, track=track,
                pts_us=pts, frames=frames, sample_rate=48000, reason=reason)


def skipped(time, ticket, pts=0, frames=96, track=2):
    return line("audio_skipped", time, ticket=ticket, track=track,
                pts_us=pts, frames=frames, sample_rate=48000)


def latency(time, ticket, microseconds, track=2):
    return line("audio_latency", time, ticket=ticket, track=track,
                latency_us=microseconds)


def log_text(*lines):
    return "\n".join((HEADER,) + lines) + "\n"


def read(*lines):
    return evidence.read_log(log_text(*lines))


def video_expectation(**video):
    fields = {"frame_rate": list(FRAME_RATE), "frames": 30, "track": 1}
    fields.update(video)
    return fields


def expectation(require=("C0",), video=None, **fields):
    value = {"schema": 1, "require": list(require)}
    if video is not False:
        value["video"] = video_expectation(**(video or {}))
    value.update(fields)
    return evidence.read_expectation(json.dumps(value))
