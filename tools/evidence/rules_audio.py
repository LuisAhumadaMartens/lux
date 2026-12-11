import fractions
import math

import audio_log
import evidence
import video_log

ACCURATE = "accurate"


def _selected(log, expectation):
    selection = audio_log.select(log, expectation)
    if selection.problem:
        return None, evidence.not_evaluated(selection.problem)
    return selection, None


def _explains_jump(selection, ticket, before, after, tolerance):
    for silence in selection.silences:
        if silence.ticket == ticket and before.time <= silence.time <= after.time:
            return True
    low = min(audio_log.end_us(before), after.get("pts_us")) - tolerance
    high = max(audio_log.end_us(before), after.get("pts_us")) + tolerance
    for skip in selection.skips:
        position = skip.get("pts_us")
        if skip.ticket == ticket and position is not None and low <= position <= high:
            return True
    return False


def _jump_problems(selection, ticket, spans):
    problems = []
    compared = 0
    previous = None
    for span in spans:
        if not audio_log.is_timed(span):
            previous = None
            continue
        if previous is not None:
            compared += 1
            tolerance = audio_log.sample_us(previous)
            gap = span.get("pts_us") - audio_log.end_us(previous)
            if abs(gap) > tolerance and not _explains_jump(
                    selection, ticket, previous, span, tolerance):
                what = "skips ahead of" if gap > 0 else "overlaps"
                problems.append((
                    f"ticket {ticket}: the audio span at {span.get('pts_us')} "
                    f"us {what} the one before it, which ends at "
                    f"{audio_log.end_us(previous)} us, by {abs(round(gap))} us "
                    f"with no audio_silence or audio_skipped record between",
                    (previous.line, span.line)))
        previous = span
    return problems, compared


def _skipped_by_seek(selection, skip, seek_tickets):
    if skip.ticket not in seek_tickets:
        return False
    for span in selection.spans:
        if span.ticket == skip.ticket and span.time <= skip.time:
            return False
    return True


def audio_continuity(log, expectation):
    selection, outcome = _selected(log, expectation)
    if outcome is not None:
        return outcome
    problems = []
    compared = 0
    for ticket, spans in audio_log.by_ticket(selection.spans).items():
        found, count = _jump_problems(selection, ticket, spans)
        problems += found
        compared += count
    allow = expectation.allow
    silent = list(selection.silences)
    silent_frames = sum(record.get("frames", 0) for record in silent)
    if silent_frames > allow.silent_frames:
        problems.append((
            f"{silent_frames} audio frames of silence were played and "
            f"{allow.silent_frames} may be",
            [record.line for record in silent]))
    seek_tickets = {seek.ticket for seek in log.of_kind("seek")}
    skipped = [skip for skip in selection.skips
               if not _skipped_by_seek(selection, skip, seek_tickets)]
    skipped_frames = sum(record.get("frames", 0) for record in skipped)
    if skipped_frames > allow.skipped_audio_frames:
        problems.append((
            f"{skipped_frames} audio frames were skipped outside a seek and "
            f"{allow.skipped_audio_frames} may be",
            [record.line for record in skipped]))
    if problems:
        return video_log.collect(problems)
    return evidence.passed(
        f"{len(selection.spans)} spans, {compared} joins compared")


def _first_span(selection, ticket):
    for span in selection.spans:
        if span.ticket == ticket:
            return span
    return None


def audio_onset_after_seek(log, expectation):
    seeks = sorted(log.of_kind("seek"), key=lambda record: record.time)
    accurate = [seek for seek in seeks if seek.get("mode") == ACCURATE]
    if not accurate:
        return evidence.not_evaluated("the log has no accurate seek")
    selection, outcome = _selected(log, expectation)
    if outcome is not None:
        return outcome
    problems = []
    unrendered = []
    for seek in accurate:
        target = seek.get("target_us")
        if target is None:
            problems.append((
                f"the seek of ticket {seek.ticket} has no target_us",
                (seek.line,)))
            continue
        first = _first_span(selection, seek.ticket)
        if first is None:
            if seek is seeks[-1]:
                problems.append((
                    f"the last seek, of ticket {seek.ticket}, rendered no "
                    f"audio", (seek.line,)))
            else:
                unrendered.append(seek)
            continue
        if not audio_log.is_timed(first):
            problems.append((
                f"the first audio span after the seek of ticket "
                f"{seek.ticket} has no time or sample rate",
                (seek.line, first.line)))
            continue
        offset = first.get("pts_us") - target
        if abs(offset) > audio_log.sample_us(first):
            problems.append((
                f"after the accurate seek of ticket {seek.ticket} to {target} "
                f"us the first audio span starts at {first.get('pts_us')} us, "
                f"{abs(offset)} us {'after' if offset > 0 else 'before'} the "
                f"target", (seek.line, first.line)))
    allowed = expectation.allow.replaced_seeks
    if allowed is not None and len(unrendered) > allowed:
        problems.append((
            f"{len(unrendered)} of {len(accurate)} accurate seeks were "
            f"replaced before they rendered audio and {allowed} may be",
            tuple(seek.line for seek in unrendered)))
    if problems:
        return video_log.collect(problems)
    return evidence.passed(
        f"{len(accurate) - len(unrendered)} of {len(accurate)} accurate seeks "
        f"rendered audio at the target")


def _percentile(ordered, fraction):
    rank = math.ceil(fraction * len(ordered))
    return ordered[max(rank, 1) - 1]


def _describe(offsets):
    ordered = sorted(offsets)
    middle = len(ordered) // 2
    if len(ordered) % 2:
        median = ordered[middle]
    else:
        median = (ordered[middle - 1] + ordered[middle]) / 2
    return (
        f"median {round(median)} us, 95th percentile "
        f"{round(_percentile(ordered, fractions.Fraction(95, 100)))} us, "
        f"minimum {round(ordered[0])} us, maximum {round(ordered[-1])} us")


def _heard_offset(frame, spans_of, latencies):
    record = frame.presented
    pts = record.get("pts_us")
    timeline = spans_of.get(frame.ticket)
    if pts is None or timeline is None:
        return None
    found = timeline.position(record.time)
    latency = latencies.latency(record.time)
    if found is None or latency is None:
        return None
    position, rate = found
    heard = position - latency * rate
    return (heard - pts) / rate


def audio_video_offset(log, expectation):
    selection, outcome = _selected(log, expectation)
    if outcome is not None:
        return outcome
    video = video_log.select(log, expectation)
    if video.problem:
        return evidence.not_evaluated(video.problem)
    if not selection.latencies:
        return evidence.not_evaluated("the log has no audio_latency record")
    spans_of = {
        ticket: audio_log.Timeline(spans)
        for ticket, spans in audio_log.by_ticket(selection.spans).items()}
    latencies = audio_log.Timeline(selection.latencies)
    measured = []
    for frame in video.frames:
        if frame.presented is None:
            continue
        offset = _heard_offset(frame, spans_of, latencies)
        if offset is not None:
            measured.append((offset, frame))
    if not measured:
        return evidence.not_evaluated(
            "no presented frame falls inside an audio span with a known "
            "latency")
    low, high = expectation.allow.av_offset_us
    summary = _describe([offset for offset, _ in measured])
    outside = [(offset, frame) for offset, frame in measured
               if offset < low or offset > high]
    if outside:
        worst = max(outside, key=lambda item: max(low - item[0], item[0] - high))
        return evidence.failed(
            f"{len(outside)} of {len(measured)} frames are outside {low} to "
            f"{high} us, the worst at {round(worst[0])} us; {summary}",
            [frame.presented.line for _, frame in outside])
    return evidence.passed(f"{len(measured)} frames measured: {summary}")


CHECKS = {
    "C7": audio_continuity,
    "C8": audio_onset_after_seek,
    "C9": audio_video_offset,
}
