import collections

import evidence
import video_log

FAST = "fast"
ACCURATE = "accurate"


def _selected(log, expectation, needs_stamps=True, needs_video=False):
    if needs_video and expectation.video is None:
        return None, evidence.not_evaluated("the expectation names no video")
    selection = video_log.select(log, expectation)
    if selection.problem:
        return None, evidence.not_evaluated(selection.problem)
    if needs_stamps and not video_log.has_stamps(selection.frames):
        return None, evidence.not_evaluated("no frame carries a stamp")
    return selection.frames, None


def _ranges(numbers):
    runs = []
    for number in numbers:
        if runs and runs[-1][1] + 1 == number:
            runs[-1][1] = number
        else:
            runs.append([number, number])
    return runs


def _describe_run(first, last):
    if first == last:
        return f"frame {first} is missing"
    return f"frames {first} to {last} are missing"


def _stamped_problems(ticket, frames, listed):
    problems = []
    stamped = []
    for frame in frames:
        if frame.stamp is None:
            problems.append((
                f"ticket {ticket}: the frame at {frame.pts_us} us has no stamp",
                frame.lines))
        elif listed and frame.stream not in listed:
            problems.append((
                f"ticket {ticket}: frame {frame.index} is of stream "
                f"{frame.stream}, which the expectation does not list",
                frame.lines))
        else:
            stamped.append(frame)
    return stamped, problems


def _order_problems(ticket, stamped):
    problems = []
    previous = None
    for frame in stamped:
        if frame.presented is None:
            continue
        if previous is not None and frame.index < previous.index:
            problems.append((
                f"ticket {ticket}: frame {frame.index} was presented after "
                f"frame {previous.index}",
                (previous.presented.line, frame.presented.line)))
        if previous is None or frame.index >= previous.index:
            previous = frame
    return problems


def _coverage_problems(ticket, stamped):
    problems = []
    seen = collections.defaultdict(list)
    for frame in stamped:
        seen[frame.index].append(frame)
    for index in sorted(seen):
        if len(seen[index]) > 1:
            lines = [number for frame in seen[index] for number in frame.lines]
            problems.append((
                f"ticket {ticket}: frame {index} is accounted for "
                f"{len(seen[index])} times", lines))
    present = sorted(seen)
    for before, after in zip(present, present[1:]):
        if after > before + 1:
            first, last = before + 1, after - 1
            allowed = _unobserved_frames(seen[before][0], seen[after][0])
            if last - first + 1 <= allowed:
                continue
            lines = seen[before][0].lines + seen[after][0].lines
            problems.append((f"ticket {ticket}: {_describe_run(first, last)}",
                             lines))
    return problems


def _unobserved_frames(before, after):
    if before.presented is None or after.presented is None:
        return 0
    counted_before = before.presented.get("presented_frames")
    counted_after = after.presented.get("presented_frames")
    if counted_before is None or counted_after is None:
        return 0
    return max(counted_after - counted_before - 1, 0)


def every_frame_once(log, expectation):
    frames, outcome = _selected(log, expectation)
    if outcome is not None:
        return outcome
    listed = expectation.video.streams if expectation.video else {}
    problems = []
    for ticket, group in video_log.by_ticket(frames).items():
        stamped, found = _stamped_problems(ticket, group, listed)
        problems += found
        problems += _order_problems(ticket, stamped)
        problems += _coverage_problems(ticket, stamped)
    if problems:
        return video_log.collect(problems)
    return evidence.passed()


def _has_end(log):
    for record in log.of_kind("player_state"):
        if record.get("state") == "end_of_stream":
            return True
    for record in log.of_kind("media_event"):
        if record.get("event") == "ended":
            return True
    return False


def frame_count(log, expectation):
    if expectation.video is None:
        return evidence.not_evaluated("the expectation names no video")
    if log.of_kind("seek"):
        return evidence.not_evaluated("the log has a seek")
    if not expectation.ends:
        return evidence.not_evaluated("the run does not play to the end")
    frames, outcome = _selected(log, expectation, needs_stamps=False)
    if outcome is not None:
        return outcome
    if not _has_end(log):
        return evidence.failed("the log never reaches the end of the stream")
    expected = expectation.video.frames
    dropped = sum(1 for frame in frames if frame.was_dropped)
    allowed = expectation.allow.dropped_frames
    problems = []
    if len(frames) != expected:
        problems.append((
            f"{len(frames)} frames were presented or dropped and the clip has "
            f"{expected}", [frame.record.line for frame in frames[:8]]))
    if dropped > allowed:
        problems.append((
            f"{dropped} frames were dropped and {allowed} may be",
            [frame.dropped.line for frame in frames if frame.was_dropped]))
    if problems:
        return video_log.collect(problems)
    return evidence.passed()


def _expected_index(video, stream, time_us):
    index = video_log.frame_index_at(video, stream, time_us)
    return min(max(index, 0), video.frames - 1)


def _presented_after(frames, ticket, since):
    return [
        frame for frame in frames
        if frame.ticket == ticket and frame.presented is not None
        and (since is None or frame.presented.time >= since)]


def _seeked_times(log, seeks):
    events = sorted(log.of_kind("media_event"), key=lambda record: record.time)
    if not any(record.get("event") == "seeking" for record in events):
        return None
    times = {}
    for position, seek in enumerate(seeks):
        end = seeks[position + 1].time if position + 1 < len(seeks) else None
        times[seek.line] = next(
            (record.time for record in events
             if record.get("event") == "seeked" and record.time >= seek.time
             and (end is None or record.time < end)), None)
    return times


def _old_frames(frames, seek, counted, allowed):
    previous = None
    for frame in frames:
        if (frame.ticket < seek.ticket and frame.presented is not None
                and frame.stamp is not None):
            previous = frame
    if previous is None:
        return 0
    old = 0
    for frame in counted[:allowed]:
        if frame.stamp != (previous.stream, previous.index + old + 1):
            break
        old += 1
    return old


def _unobserved_before(frames, first):
    counted = first.presented.get("presented_frames")
    if counted is None:
        return 0
    previous = None
    for frame in frames:
        if frame is first:
            break
        if (frame.presented is not None
                and frame.presented.get("presented_frames") is not None):
            previous = frame
    if previous is None:
        return 0
    return max(counted - previous.presented.get("presented_frames") - 1, 0)


def _check_seek(video, seek, first, frames):
    mode = seek.get("mode")
    target = seek.get("target_us")
    resolved = seek.get("resolved_us")
    ticket = seek.ticket
    lines = (seek.line,) + first.lines
    if first.stamp is None:
        return (f"the first frame after the seek of ticket {ticket} has no "
                f"stamp", lines)
    if mode == ACCURATE:
        if target is None:
            return (f"the seek of ticket {ticket} has no target_us", lines)
        wanted = _expected_index(video, first.stream, target)
        late = first.index - wanted
        if late < 0 or late > _unobserved_before(frames, first):
            return (f"after the accurate seek of ticket {ticket} to {target} "
                    f"us the first frame is {first.index} and the frame at "
                    f"the target is {wanted}", lines)
        return None
    if target is None or resolved is None:
        return (f"the seek of ticket {ticket} has no target_us or "
                f"resolved_us", lines)
    wanted = _expected_index(video, first.stream, resolved)
    if first.index != wanted:
        return (f"after the fast seek of ticket {ticket} resolved to "
                f"{resolved} us the first frame is {first.index} and the "
                f"frame at that position is {wanted}", lines)
    interval = video.key_frame_interval
    if first.index % interval != 0:
        return (f"after the fast seek of ticket {ticket} the first frame "
                f"{first.index} is not a key frame", lines)
    if abs(resolved - target) > interval * video.frame_duration_us:
        return (f"the fast seek of ticket {ticket} resolved to {resolved} us, "
                f"more than one group of pictures from {target} us", lines)
    return None


def _before_target(video, seek, later):
    target = seek.get("target_us")
    if seek.get("mode") != ACCURATE or target is None:
        return None
    for frame in later:
        if frame.stamp is None:
            return (f"a frame presented after the seek of ticket "
                    f"{seek.ticket} has no stamp", (seek.line,) + frame.lines)
        wanted = _expected_index(video, frame.stream, target)
        if frame.index < wanted:
            return (f"after the accurate seek of ticket {seek.ticket} to "
                    f"{target} us frame {frame.index} was presented and the "
                    f"frame at the target is {wanted}",
                    (seek.line,) + frame.lines)
    return None


def _target_painted_before_seeked(video, seek, frames, first):
    target = seek.get("target_us")
    if seek.get("mode") != ACCURATE or target is None or first.stamp is None:
        return None
    if first.index <= _expected_index(video, first.stream, target):
        return None
    for frame in _presented_after(frames, seek.ticket, None):
        if frame is first:
            return None
        if frame.stamp is None:
            continue
        if (frame.index >= _expected_index(video, frame.stream, target)
                and _check_seek(video, seek, frame, frames) is None):
            return frame
    return None


def first_frame_after_seek(log, expectation):
    seeks = sorted(log.of_kind("seek"), key=lambda record: record.time)
    if not seeks:
        return evidence.not_evaluated("the log has no seek")
    frames, outcome = _selected(log, expectation, needs_video=True)
    if outcome is not None:
        return outcome
    video = expectation.video
    modes = {seek.get("mode") for seek in seeks}
    if FAST in modes and video.key_frame_interval is None:
        return evidence.not_evaluated(
            "a fast seek needs video.key_frame_interval")
    seeked = _seeked_times(log, seeks)
    problems = []
    unpresented = []
    skipped = 0
    for position, seek in enumerate(seeks):
        if seek.get("mode") not in (ACCURATE, FAST):
            problems.append((
                f"the seek of ticket {seek.ticket} has the unknown mode "
                f"{seek.get('mode')}", (seek.line,)))
            continue
        if seeked is None:
            counted = _presented_after(frames, seek.ticket, None)
        elif seeked[seek.line] is None:
            counted = []
        else:
            counted = _presented_after(frames, seek.ticket, seeked[seek.line])
            old = _old_frames(frames, seek, counted,
                              expectation.allow.old_frames_after_seeked)
            counted = counted[old:]
            skipped += old
        first = counted[0] if counted else None
        if first is None:
            if position == len(seeks) - 1:
                problems.append((
                    f"the last seek, of ticket {seek.ticket}, presented no "
                    f"frame", (seek.line,)))
            else:
                unpresented.append(seek)
            continue
        problem = _check_seek(video, seek, first, frames)
        if problem is not None and seeked is not None:
            if _target_painted_before_seeked(video, seek, frames,
                                             first) is not None:
                problem = None
        if problem is None:
            problem = _before_target(video, seek, counted[1:])
        if problem is not None:
            problems.append(problem)
    allowed = expectation.allow.replaced_seeks
    if allowed is not None and len(unpresented) > allowed:
        problems.append((
            f"{len(unpresented)} of {len(seeks)} seeks were replaced before "
            f"they presented a frame and {allowed} may be",
            tuple(seek.line for seek in unpresented)))
    if problems:
        return video_log.collect(problems)
    message = (f"{len(seeks) - len(unpresented)} of {len(seeks)} seeks "
               f"presented the frame that they should")
    if skipped:
        message += (f"; {skipped} frames of the old position painted after "
                    f"seeked did not count")
    return evidence.passed(message)


def _ticket_order_problems(log, kind):
    problems = []
    highest = None
    for record in log.of_kind(kind):
        if highest is not None and record.ticket < highest.ticket:
            problems.append((
                f"{kind} of ticket {record.ticket} follows one of ticket "
                f"{highest.ticket}", (highest.line, record.line)))
        elif highest is None or record.ticket > highest.ticket:
            highest = record
    return problems


def _first_states(log):
    first = {}
    for record in sorted(log.of_kind("player_state"),
                         key=lambda record: record.time):
        first.setdefault(record.ticket, record)
    return first


def _stale_output_problems(log):
    first = _first_states(log)
    newer = sorted(first)
    problems = []
    for record in log.of_kind("video_presented", "audio_rendered"):
        for ticket in newer:
            if ticket <= record.ticket:
                continue
            state = first[ticket]
            if state.time < record.time:
                problems.append((
                    f"{record.kind} of ticket {record.ticket} at {record.time} "
                    f"follows the first state of ticket {ticket} at "
                    f"{state.time}", (state.line, record.line)))
                break
    return problems


def no_old_output(log, expectation):
    if not log.of_kind("video_presented", "audio_rendered"):
        return evidence.not_evaluated(
            "the log has no video_presented or audio_rendered record")
    problems = []
    for kind in ("video_presented", "audio_rendered"):
        problems += _ticket_order_problems(log, kind)
    problems += _stale_output_problems(log)
    if problems:
        return video_log.collect(problems)
    return evidence.passed()


def stamp_agrees_with_time(log, expectation):
    frames, outcome = _selected(log, expectation, needs_video=True)
    if outcome is not None:
        return outcome
    video = expectation.video
    problems = []
    for frame in frames:
        if frame.stamp is None:
            continue
        if frame.pts_us is None:
            problems.append((
                f"frame {frame.index} has no pts_us", frame.lines))
            continue
        expected = video_log.frame_start_us(video, frame.stream, frame.index)
        error = abs(frame.pts_us - expected)
        if error * 2 > video.frame_duration_us:
            problems.append((
                f"frame {frame.index} of stream {frame.stream} is presented "
                f"at {frame.pts_us} us and its stamp says {round(expected)} us",
                frame.lines))
    if problems:
        return video_log.collect(problems)
    return evidence.passed()


def frames_taken_on_time(log, expectation):
    allowed = expectation.allow.lateness_us
    if allowed is None:
        if expectation.video is None:
            return evidence.not_evaluated(
                "the expectation names no video and no lateness")
        allowed = expectation.video.frame_duration_us
    frames, outcome = _selected(log, expectation, needs_stamps=False)
    if outcome is not None:
        return outcome
    taken = [frame for frame in frames
             if frame.presented is not None
             and frame.presented.get("clock_us") is not None
             and frame.presented.get("pts_us") is not None]
    if not taken:
        return evidence.not_evaluated(
            "no presented frame carries clock_us and pts_us")
    problems = []
    for frame in taken:
        record = frame.presented
        lateness = record.get("clock_us") - record.get("pts_us")
        if lateness < 0:
            problems.append((
                f"the frame at {record.get('pts_us')} us was taken "
                f"{-lateness} us before its time", (record.line,)))
        elif lateness > allowed:
            problems.append((
                f"the frame at {record.get('pts_us')} us was taken "
                f"{lateness} us late and {round(allowed)} us is allowed",
                (record.line,)))
    if problems:
        return video_log.collect(problems)
    return evidence.passed()


def _rendition_for(renditions, frame):
    found = None
    for record in renditions:
        if record.line >= frame.presented.line:
            break
        pts = record.get("pts_us")
        if record.ticket == frame.ticket and pts is not None and pts <= frame.pts_us:
            found = record
    return found


def rendition_of_each_frame(log, expectation):
    frames, outcome = _selected(log, expectation, needs_video=True)
    if outcome is not None:
        return outcome
    names = {number: stream.rendition
             for number, stream in expectation.video.streams.items()
             if stream.rendition is not None}
    if not names:
        return evidence.not_evaluated(
            "the expectation names no rendition for any stream")
    track = frames[0].record.get("track")
    renditions = [
        record for record in log.of_kind("rendition")
        if record.get("track") == track]
    if not renditions:
        return evidence.not_evaluated("the log has no rendition record")
    problems = []
    for frame in frames:
        if frame.presented is None or frame.stamp is None:
            continue
        if frame.pts_us is None:
            problems.append((f"frame {frame.index} has no pts_us", frame.lines))
            continue
        if frame.stream not in names:
            problems.append((
                f"frame {frame.index} is of stream {frame.stream}, for which "
                f"the expectation names no rendition", frame.lines))
            continue
        record = _rendition_for(renditions, frame)
        if record is None:
            problems.append((
                f"no rendition record of ticket {frame.ticket} precedes the "
                f"frame at {frame.pts_us} us", frame.lines))
        elif record.get("index") != names[frame.stream]:
            problems.append((
                f"frame {frame.index} is of stream {frame.stream}, which is "
                f"rendition {names[frame.stream]}, and the log says "
                f"rendition {record.get('index')}",
                frame.lines + (record.line,)))
    if problems:
        return video_log.collect(problems)
    return evidence.passed()


def manual_video_switch_latency(log, expectation):
    switch = expectation.video_switch
    if switch is None:
        return evidence.not_evaluated("the expectation names no manual video switch")
    frames, outcome = _selected(log, expectation, needs_video=True)
    if outcome is not None:
        return outcome
    stream_numbers = {number for number, stream in expectation.video.streams.items()
                      if stream.rendition == switch.rendition}
    if not stream_numbers:
        return evidence.not_evaluated("no stream names the selected rendition")
    trigger = next((record for record in log.of_kind("media_event")
                    if record.get("event") == "timeupdate"
                    and record.get("current_time_us", -1) >= switch.position_us), None)
    if trigger is None:
        return evidence.failed(f"no timeupdate reached {switch.position_us} us")
    presented = [frame for frame in frames
                 if frame.presented is not None and not frame.was_dropped]
    previous = next((frame for frame in reversed(presented)
                     if frame.presented.time < trigger.time), None)
    if previous is None or previous.stamp is None:
        return evidence.failed("no stamped presentation before the switch", (trigger.line,))
    if any(frame.stream in stream_numbers for frame in presented
           if frame.presented.time < trigger.time):
        return evidence.failed("the selected rendition was already presented before the switch",
                               (trigger.line,))
    first = next((frame for frame in presented
                  if frame.presented.time >= trigger.time
                  and frame.stamp is not None and frame.stream in stream_numbers
                  and frame.ticket == previous.ticket), None)
    if first is None:
        return evidence.failed("the selected rendition was never presented on the same ticket",
                               (trigger.line,))
    track = first.presented.get("track")
    renditions = [record for record in log.of_kind("rendition")
                  if record.get("track") == track]
    recorded = _rendition_for(renditions, first) if first.pts_us is not None else None
    lines = (trigger.line, first.presented.line)
    if recorded is None or recorded.get("index") != switch.rendition:
        return evidence.failed("no matching rendition record for the first switched frame", lines)
    if recorded.time < trigger.time:
        return evidence.failed("the selected rendition was delivered before the switch",
                               (*lines, recorded.line))
    elapsed_ns = first.presented.time - trigger.time
    message = f"first switched frame after {elapsed_ns / 1000:.3f} us"
    if elapsed_ns > switch.max_latency_us * 1000:
        return evidence.failed(f"{message}, limit {switch.max_latency_us} us", lines)
    return evidence.passed(message)


CHECKS = {
    "C1": every_frame_once,
    "C2": frame_count,
    "C3": first_frame_after_seek,
    "C4": no_old_output,
    "C5": stamp_agrees_with_time,
    "C6": frames_taken_on_time,
    "C14": rendition_of_each_frame,
    "C15": manual_video_switch_latency,
}
