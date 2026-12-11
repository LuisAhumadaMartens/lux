import fractions
import pathlib
import unittest

import evidence
import rules_audio
from evidence_testing import (
    FRAME_US, attached, audio, expectation, latency, presented, read, seek,
    silence, skipped)

GOLDEN = pathlib.Path(__file__).with_name("testdata") / "golden_log.jsonl"
MS = 1_000_000
SPAN_US = 10_000


def spans(count, ticket=1, start_ms=1000, pts=0, frames=480, duration=None,
          step_ms=10):
    media = duration if duration is not None else frames * 1_000_000 // 48000
    return [
        audio((start_ms + number * step_ms) * MS, ticket,
              pts=pts + number * media, frames=frames, duration=duration)
        for number in range(count)]


class AudioContinuityTest(unittest.TestCase):
    def check(self, lines, **fields):
        return rules_audio.audio_continuity(
            read(attached(), *lines), expectation(video=False, **fields))

    def test_contiguous_spans_pass(self):
        outcome = self.check(spans(50))
        self.assertEqual(outcome.status, evidence.PASSED)
        self.assertIn("50 spans, 49 joins compared", outcome.message)

    def test_a_jump_with_no_record_between_fails_and_names_both_spans(self):
        lines = spans(3) + [audio(1100 * MS, 1, pts=40_000)]
        outcome = self.check(lines)
        self.assertEqual(outcome.status, evidence.FAILED)
        self.assertIn("skips ahead of the one before it, which ends at "
                      "30000 us, by 10000 us", outcome.message)
        self.assertEqual(outcome.lines, (5, 6))

    def test_an_overlap_fails(self):
        lines = spans(3) + [audio(1100 * MS, 1, pts=29_000)]
        outcome = self.check(lines)
        self.assertEqual(outcome.status, evidence.FAILED)
        self.assertIn("overlaps the one before it", outcome.message)

    def test_one_sample_of_difference_passes_and_two_fail(self):
        one = spans(1) + [audio(1100 * MS, 1, pts=SPAN_US + 20)]
        two = spans(1) + [audio(1100 * MS, 1, pts=SPAN_US + 42)]
        self.assertEqual(self.check(one).status, evidence.PASSED)
        self.assertEqual(self.check(two).status, evidence.FAILED)

    def test_rounded_durations_of_odd_sized_reads_pass(self):
        lines = []
        position = 0
        for number in range(200):
            lines.append(audio((1000 + number * 21) * MS, 1, pts=position,
                               frames=1024))
            position = round((number + 1) * 1024 * 1_000_000 / 48000)
        self.assertEqual(self.check(lines).status, evidence.PASSED)

    def test_silence_between_spans_explains_a_jump_but_is_counted(self):
        lines = spans(3) + [
            silence(1031 * MS, 1, pts=30_000, frames=480, reason="gap"),
            audio(1040 * MS, 1, pts=40_000)]
        self.assertEqual(self.check(lines).status, evidence.FAILED)
        self.assertEqual(
            self.check(lines, allow={"silent_frames": 480}).status,
            evidence.PASSED)

    def test_silence_outside_the_jump_does_not_explain_it(self):
        lines = [silence(900 * MS, 1)] + spans(3) + [
            audio(1100 * MS, 1, pts=40_000)]
        outcome = self.check(lines, allow={"silent_frames": 480})
        self.assertEqual(outcome.status, evidence.FAILED)
        self.assertIn("skips ahead", outcome.message)

    def test_silence_of_another_ticket_does_not_explain_it(self):
        lines = spans(3) + [
            silence(1031 * MS, 2, pts=30_000, reason="gap"),
            audio(1040 * MS, 1, pts=40_000)]
        outcome = self.check(lines, allow={"silent_frames": 480})
        self.assertEqual(outcome.status, evidence.FAILED)
        self.assertIn("skips ahead", outcome.message)

    def test_silence_beyond_the_allowance_fails_with_its_lines(self):
        lines = spans(3) + [silence(1031 * MS, 1, frames=960)]
        outcome = self.check(lines, allow={"silent_frames": 480})
        self.assertEqual(outcome.status, evidence.FAILED)
        self.assertIn("960 audio frames of silence were played and 480 may be",
                      outcome.message)
        self.assertEqual(outcome.lines, (6,))

    def test_an_underrun_that_leaves_no_jump_passes_within_the_allowance(self):
        lines = spans(3) + [silence(1031 * MS, 1, frames=480)] + spans(
            3, start_ms=1050, pts=30_000)
        self.assertEqual(
            self.check(lines, allow={"silent_frames": 480}).status,
            evidence.PASSED)

    def test_a_skip_that_covers_the_jump_explains_it_and_is_counted(self):
        lines = spans(3) + [skipped(1000 * MS, 1, pts=30_000, frames=480),
                            audio(1040 * MS, 1, pts=40_000)]
        self.assertEqual(self.check(lines).status, evidence.FAILED)
        self.assertEqual(
            self.check(lines, allow={"skipped_audio_frames": 480}).status,
            evidence.PASSED)

    def test_a_skip_elsewhere_does_not_explain_a_jump(self):
        lines = spans(3) + [skipped(1000 * MS, 1, pts=900_000, frames=1),
                            audio(1040 * MS, 1, pts=40_000)]
        outcome = self.check(lines, allow={"skipped_audio_frames": 10})
        self.assertEqual(outcome.status, evidence.FAILED)
        self.assertIn("skips ahead", outcome.message)

    def test_frames_skipped_right_after_a_seek_are_not_counted(self):
        lines = spans(2) + [
            seek(1100 * MS, 2, 5_000_000),
            skipped(1101 * MS, 2, pts=5_000_000, frames=960),
            audio(1110 * MS, 2, pts=5_000_000)]
        self.assertEqual(self.check(lines).status, evidence.PASSED)

    def test_frames_skipped_after_the_first_span_of_a_seek_are_counted(self):
        lines = [
            seek(1100 * MS, 2, 5_000_000),
            audio(1110 * MS, 2, pts=5_000_000),
            skipped(1111 * MS, 2, pts=5_010_000, frames=960),
            audio(1120 * MS, 2, pts=5_010_000)]
        outcome = self.check(lines)
        self.assertEqual(outcome.status, evidence.FAILED)
        self.assertIn("960 audio frames were skipped outside a seek",
                      outcome.message)

    def test_skips_without_a_seek_are_counted(self):
        lines = [skipped(900 * MS, 1, frames=96)] + spans(2)
        outcome = self.check(lines, allow={"skipped_audio_frames": 95})
        self.assertEqual(outcome.status, evidence.FAILED)
        self.assertEqual(
            self.check(lines, allow={"skipped_audio_frames": 96}).status,
            evidence.PASSED)

    def test_a_new_ticket_may_start_anywhere(self):
        lines = spans(3) + spans(3, ticket=2, start_ms=1100, pts=7_000_000)
        self.assertEqual(self.check(lines).status, evidence.PASSED)

    def test_half_rate_spans_pass_where_frames_and_duration_differ(self):
        lines = spans(20, frames=480, duration=20_000, step_ms=10)
        self.assertEqual(self.check(lines).status, evidence.PASSED)

    def test_double_rate_spans_pass_where_frames_and_duration_differ(self):
        lines = spans(20, frames=480, duration=5_000, step_ms=10)
        self.assertEqual(self.check(lines).status, evidence.PASSED)

    def test_a_half_rate_jump_is_found_by_media_duration(self):
        lines = spans(2, frames=480, duration=20_000) + [
            audio(1100 * MS, 1, pts=50_000, frames=480, duration=20_000)]
        self.assertEqual(self.check(lines).status, evidence.FAILED)

    def test_an_untimed_span_breaks_the_chain_without_failing_it(self):
        lines = spans(2) + [
            '{"t":1100000000,"kind":"audio_rendered","ticket":1,"track":2,'
            '"frames":480,"sample_rate":48000}',
            audio(1110 * MS, 1, pts=900_000)]
        self.assertEqual(self.check(lines).status, evidence.PASSED)

    def test_a_log_without_audio_is_not_evaluated(self):
        outcome = rules_audio.audio_continuity(
            read(attached(), presented(1000, 1, 0)), expectation())
        self.assertEqual(outcome.status, evidence.NOT_EVALUATED)

    def test_a_log_with_only_silence_is_not_evaluated(self):
        outcome = self.check([silence(1000, 1)])
        self.assertEqual(outcome.status, evidence.NOT_EVALUATED)

    def test_several_tracks_without_a_named_track_are_not_evaluated(self):
        lines = spans(2) + [audio(1100 * MS, 1, pts=0, track=3)]
        self.assertEqual(self.check(lines).status, evidence.NOT_EVALUATED)

    def test_a_named_track_is_the_one_that_is_read(self):
        lines = spans(2) + [audio(1100 * MS, 1, pts=900_000, track=3)]
        outcome = self.check(lines, audio={"track": 2})
        self.assertEqual(outcome.status, evidence.PASSED)
        self.assertEqual(
            self.check(lines, audio={"track": 9}).status,
            evidence.NOT_EVALUATED)

    def test_spans_are_read_in_time_order(self):
        lines = spans(3)
        lines[0], lines[1] = lines[1], lines[0]
        self.assertEqual(self.check(lines).status, evidence.PASSED)

    def test_the_golden_log_is_read_without_error(self):
        log = evidence.read_log(GOLDEN.read_text(encoding="utf-8"))
        for rule in (rules_audio.audio_continuity, rules_audio.audio_onset_after_seek,
                     rules_audio.audio_video_offset):
            self.assertIn(
                rule(log, expectation()).status,
                (evidence.PASSED, evidence.FAILED, evidence.NOT_EVALUATED))


class AudioOnsetAfterSeekTest(unittest.TestCase):
    def check(self, lines, **fields):
        return rules_audio.audio_onset_after_seek(
            read(attached(), *lines), expectation(video=False, **fields))

    def test_a_span_at_the_target_passes(self):
        lines = spans(2) + [seek(1100 * MS, 2, 5_000_000),
                            audio(1110 * MS, 2, pts=5_000_000)]
        self.assertEqual(self.check(lines).status, evidence.PASSED)

    def test_a_span_within_one_sample_of_the_target_passes(self):
        for pts in (4_999_980, 5_000_020):
            lines = [seek(1100 * MS, 2, 5_000_000),
                     audio(1110 * MS, 2, pts=pts)]
            self.assertEqual(self.check(lines).status, evidence.PASSED)

    def test_a_span_that_starts_late_fails_with_the_distance(self):
        lines = [seek(1100 * MS, 2, 5_000_000),
                 audio(1110 * MS, 2, pts=5_010_000)]
        outcome = self.check(lines)
        self.assertEqual(outcome.status, evidence.FAILED)
        self.assertIn("10000 us after the target", outcome.message)
        self.assertEqual(outcome.lines, (3, 4))

    def test_a_span_that_starts_early_fails(self):
        lines = [seek(1100 * MS, 2, 5_000_000),
                 audio(1110 * MS, 2, pts=4_990_000)]
        outcome = self.check(lines)
        self.assertEqual(outcome.status, evidence.FAILED)
        self.assertIn("10000 us before the target", outcome.message)

    def test_only_the_first_span_of_the_ticket_counts(self):
        lines = [seek(1100 * MS, 2, 5_000_000),
                 audio(1110 * MS, 2, pts=5_000_000),
                 audio(1120 * MS, 2, pts=5_010_000)]
        self.assertEqual(self.check(lines).status, evidence.PASSED)

    def test_spans_of_other_tickets_are_ignored(self):
        lines = [audio(1000 * MS, 1, pts=0),
                 seek(1100 * MS, 2, 5_000_000),
                 audio(1105 * MS, 1, pts=10_000),
                 audio(1110 * MS, 2, pts=5_000_000)]
        self.assertEqual(self.check(lines).status, evidence.PASSED)

    def test_each_accurate_seek_is_checked(self):
        lines = [seek(1100 * MS, 2, 5_000_000),
                 audio(1110 * MS, 2, pts=5_000_000),
                 seek(1200 * MS, 3, 2_000_000),
                 audio(1210 * MS, 3, pts=2_500_000)]
        outcome = self.check(lines)
        self.assertEqual(outcome.status, evidence.FAILED)
        self.assertIn("ticket 3", outcome.message)

    def test_a_fast_seek_is_not_checked(self):
        lines = [audio(1000 * MS, 1, pts=0),
                 seek(1100 * MS, 2, 5_000_000, mode="fast",
                      resolved=4_800_000),
                 audio(1110 * MS, 2, pts=4_800_000)]
        self.assertEqual(self.check(lines).status, evidence.NOT_EVALUATED)

    def test_the_last_seek_must_render_audio(self):
        lines = spans(2) + [seek(1100 * MS, 2, 5_000_000)]
        outcome = self.check(lines)
        self.assertEqual(outcome.status, evidence.FAILED)
        self.assertIn("rendered no audio", outcome.message)

    def test_a_seek_that_a_later_seek_replaced_may_render_nothing(self):
        lines = spans(2) + [seek(1100 * MS, 2, 5_000_000),
                            seek(1101 * MS, 3, 6_000_000),
                            audio(1110 * MS, 3, pts=6_000_000)]
        self.assertEqual(self.check(lines).status, evidence.PASSED)

    def storm(self, **allow):
        lines = spans(2) + [seek(1100 * MS, 2, 5_000_000),
                            seek(1101 * MS, 3, 6_000_000),
                            seek(1102 * MS, 4, 7_000_000),
                            audio(1110 * MS, 4, pts=7_000_000)]
        return self.check(lines, allow=allow)

    def test_replaced_seeks_up_to_the_bound_pass(self):
        self.assertEqual(self.storm().status, evidence.PASSED)
        self.assertEqual(self.storm(replaced_seeks=2).status, evidence.PASSED)

    def test_more_replaced_seeks_than_the_bound_fail(self):
        outcome = self.storm(replaced_seeks=1)
        self.assertEqual(outcome.status, evidence.FAILED)
        self.assertIn("2 of 3 accurate seeks were replaced before they "
                      "rendered audio and 1 may be", outcome.message)
        self.assertEqual(outcome.lines, (5, 6))

    def test_the_message_counts_the_seeks_that_rendered_audio(self):
        lines = [seek(1100 * MS, 2, 5_000_000),
                 audio(1110 * MS, 2, pts=5_000_000)]
        self.assertEqual(
            self.check(lines).message,
            "1 of 1 accurate seeks rendered audio at the target")

    def test_a_first_span_without_a_time_fails(self):
        lines = [seek(1100 * MS, 2, 5_000_000),
                 '{"t":1110000000,"kind":"audio_rendered","ticket":2,'
                 '"track":2,"frames":480,"sample_rate":48000}']
        outcome = self.check(lines)
        self.assertEqual(outcome.status, evidence.FAILED)
        self.assertIn("has no time or sample rate", outcome.message)

    def test_a_log_without_a_seek_is_not_evaluated(self):
        self.assertEqual(self.check(spans(2)).status, evidence.NOT_EVALUATED)

    def test_a_log_without_audio_is_not_evaluated(self):
        lines = [seek(1100 * MS, 2, 5_000_000)]
        self.assertEqual(self.check(lines).status, evidence.NOT_EVALUATED)


def stream(offset_us, latency_us=20_000, seconds=3, rate=1):
    bias = 1_000_000
    base_ns = 2000 * MS
    lines = [latency(1000 * MS, 1, latency_us)]
    shift = round(rate * (offset_us + latency_us))
    for number in range(seconds * 100):
        lines.append(audio(
            base_ns + number * SPAN_US * 1000, 1,
            pts=bias + round(rate * number * SPAN_US) + shift,
            duration=round(SPAN_US * rate)))
    for number in range(seconds * 30):
        lines.append(presented(
            base_ns + number * FRAME_US * 1000, 1, number,
            pts=bias + round(rate * number * FRAME_US)))
    return lines


class AudioVideoOffsetTest(unittest.TestCase):
    def check(self, lines, **fields):
        return rules_audio.audio_video_offset(
            read(attached(), *lines), expectation(**fields))

    def test_audio_that_is_in_sync_reports_zero(self):
        outcome = self.check(stream(0))
        self.assertEqual(outcome.status, evidence.PASSED, outcome.message)
        self.assertIn("90 frames measured: median 0 us", outcome.message)
        self.assertIn("minimum 0 us, maximum 0 us", outcome.message)

    def test_audio_thirty_milliseconds_late_is_reported_and_passes(self):
        outcome = self.check(stream(-30_000))
        self.assertEqual(outcome.status, evidence.PASSED, outcome.message)
        self.assertIn("median -30000 us", outcome.message)
        self.assertIn("95th percentile -30000 us", outcome.message)

    def test_audio_seventy_milliseconds_late_fails(self):
        outcome = self.check(stream(-70_000))
        self.assertEqual(outcome.status, evidence.FAILED)
        self.assertIn("outside -60000 to 40000 us", outcome.message)
        self.assertIn("median -70000 us", outcome.message)

    def test_audio_fifty_milliseconds_early_fails_the_default_bound(self):
        outcome = self.check(stream(50_000))
        self.assertEqual(outcome.status, evidence.FAILED)
        self.assertIn("median 50000 us", outcome.message)

    def test_the_bounds_come_from_the_expectation(self):
        outcome = self.check(
            stream(-70_000), allow={"av_offset_us": [-80_000, 80_000]})
        self.assertEqual(outcome.status, evidence.PASSED)
        outcome = self.check(
            stream(-30_000), allow={"av_offset_us": [-20_000, 20_000]})
        self.assertEqual(outcome.status, evidence.FAILED)

    def test_the_bounds_are_inclusive(self):
        self.assertEqual(self.check(stream(-60_000)).status, evidence.PASSED)
        self.assertEqual(self.check(stream(40_000)).status, evidence.PASSED)
        self.assertEqual(self.check(stream(-60_100)).status, evidence.FAILED)

    def test_failing_frames_are_named(self):
        outcome = self.check(stream(-70_000))
        self.assertGreater(len(outcome.lines), 8)

    def test_the_latency_is_subtracted(self):
        lines = [line.replace('"latency_us":20000', '"latency_us":120000')
                 for line in stream(0, latency_us=20_000)]
        outcome = self.check(lines)
        self.assertEqual(outcome.status, evidence.FAILED)
        self.assertIn("median -100000 us", outcome.message)

    def test_the_latest_latency_before_the_frame_is_used(self):
        lines = stream(0)
        lines.insert(1, latency(2500 * MS, 1, 90_000))
        outcome = self.check(lines)
        self.assertEqual(outcome.status, evidence.FAILED)
        self.assertIn("minimum -70000 us, maximum 0 us", outcome.message)

    def test_offsets_are_wall_clock_at_double_rate(self):
        outcome = self.check(stream(-15_000, rate=2))
        self.assertEqual(outcome.status, evidence.PASSED, outcome.message)
        self.assertIn("median -15000 us", outcome.message)

    def test_offsets_are_wall_clock_at_half_rate(self):
        outcome = self.check(stream(25_000, rate=0.5))
        self.assertEqual(outcome.status, evidence.PASSED, outcome.message)
        self.assertIn("median 25000 us", outcome.message)

    def test_a_frame_outside_every_span_is_not_measured(self):
        lines = stream(0)
        lines.append(presented(10_000 * MS, 1, 500, pts=500 * FRAME_US))
        outcome = self.check(lines)
        self.assertEqual(outcome.status, evidence.PASSED)
        self.assertIn("90 frames measured", outcome.message)

    def test_spans_of_another_ticket_are_not_used_for_a_frame(self):
        lines = [latency(1000 * MS, 1, 0)]
        lines += [audio(2000 * MS, 2, pts=0)]
        lines += [presented(2000 * MS, 1, 0)]
        self.assertEqual(self.check(lines).status, evidence.NOT_EVALUATED)

    def test_a_log_without_latency_is_not_evaluated(self):
        lines = [line for line in stream(0)
                 if "audio_latency" not in line]
        outcome = self.check(lines)
        self.assertEqual(outcome.status, evidence.NOT_EVALUATED)
        self.assertIn("audio_latency", outcome.message)

    def test_a_log_without_audio_is_not_evaluated(self):
        lines = [line for line in stream(0)
                 if "audio_rendered" not in line]
        self.assertEqual(self.check(lines).status, evidence.NOT_EVALUATED)

    def test_a_log_without_video_is_not_evaluated(self):
        lines = [line for line in stream(0)
                 if "video_presented" not in line]
        self.assertEqual(self.check(lines).status, evidence.NOT_EVALUATED)

    def test_an_expectation_without_video_still_reads_the_only_track(self):
        outcome = self.check(stream(0), video=False)
        self.assertEqual(outcome.status, evidence.PASSED)

    def test_the_summary_names_the_median_percentile_and_extremes(self):
        offsets = [fractions.Fraction(number) for number in (4, 1, 3, 2)]
        self.assertEqual(
            rules_audio._describe(offsets),
            "median 2 us, 95th percentile 4 us, minimum 1 us, maximum 4 us")
        self.assertEqual(
            rules_audio._describe(offsets[:3]),
            "median 3 us, 95th percentile 4 us, minimum 1 us, maximum 4 us")


if __name__ == "__main__":
    unittest.main()
