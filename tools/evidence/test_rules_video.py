import dataclasses
import json
import pathlib
import unittest

import check
import evidence
import rules_video
from evidence_testing import (
    FRAME_US, attached, audio, dropped, event, expectation, line,
    presented, read, rendition, seek, state)

GOLDEN = pathlib.Path(__file__).with_name("testdata") / "golden_log.jsonl"


def run(rule, lines, expected):
    return rule(read(*lines), expected)


def play(count, ticket=1, first=0, start=1000, stream=0):
    return [
        presented(start + number * 10, ticket, first + number, stream=stream,
                  clock=(first + number) * FRAME_US + 100)
        for number in range(count)]


class ManualVideoSwitchLatencyTest(unittest.TestCase):
    TRIGGER_NS = 3_000_000_000
    LIMIT_US = 4_000_000
    STREAMS = {"0": {"rendition": 0}, "6": {"rendition": 1}}

    def expected(self):
        return expectation(
            require=["C15"], video={"frame_rate": [30, 1], "frames": 300,
                                    "streams": self.STREAMS},
            video_switch={"position_us": 3_000_000, "rendition": 1,
                          "max_latency_us": self.LIMIT_US})

    def check(self, *after):
        lines = [attached(), rendition(1, 1, 0), presented(2, 1, 0),
                 event(self.TRIGGER_NS - 1, "timeupdate", 2_999_999),
                 event(self.TRIGGER_NS, "timeupdate", 3_000_000),
                 *after]
        return run(rules_video.manual_video_switch_latency, lines, self.expected())

    def test_exact_limit_passes(self):
        deadline = self.TRIGGER_NS + self.LIMIT_US * 1000
        outcome = self.check(rendition(deadline - 1, 1, 1, pts=6_000_000),
                             presented(deadline, 1, 180, stream=6, pts=6_000_000))
        self.assertEqual(outcome.status, evidence.PASSED)

    def test_presentation_one_nanosecond_after_limit_fails(self):
        deadline = self.TRIGGER_NS + self.LIMIT_US * 1000
        outcome = self.check(rendition(deadline - 1, 1, 1),
                             presented(deadline + 1, 1, 180, stream=6))
        self.assertEqual(outcome.status, evidence.FAILED)
        self.assertIn("limit", outcome.message)

    def test_delivery_and_a_refused_frame_do_not_count_as_presentation(self):
        first = self.TRIGGER_NS + 10
        outcome = self.check(rendition(first, 1, 1),
                             presented(first + 1, 1, 120, stream=6),
                             dropped(first + 2, 1, 120, "refused", stream=6))
        self.assertEqual(outcome.status, evidence.FAILED)
        self.assertIn("never presented", outcome.message)

    def test_target_on_another_ticket_does_not_count(self):
        first = self.TRIGGER_NS + 10
        outcome = self.check(rendition(first, 2, 1),
                             presented(first + 1, 2, 120, stream=6))
        self.assertEqual(outcome.status, evidence.FAILED)
        self.assertIn("same ticket", outcome.message)

    def test_a_stream_number_without_a_frame_index_does_not_count(self):
        first = self.TRIGGER_NS + 10
        outcome = self.check(rendition(first, 1, 1),
                             line("video_presented", first + 1, ticket=1, track=1,
                                  stream=6, pts_us=4_000_000))
        self.assertEqual(outcome.status, evidence.FAILED)
        self.assertIn("never presented", outcome.message)

    def test_stamped_frame_needs_a_matching_rendition(self):
        outcome = self.check(presented(self.TRIGGER_NS + 10, 1, 120, stream=6))
        self.assertEqual(outcome.status, evidence.FAILED)
        self.assertIn("no matching rendition record", outcome.message)

    def test_a_rendition_delivered_before_the_trigger_does_not_count(self):
        outcome = self.check(rendition(self.TRIGGER_NS - 10, 1, 1, pts=4_000_000),
                             presented(self.TRIGGER_NS + 10, 1, 120, stream=6,
                                       pts=4_000_000))
        self.assertEqual(outcome.status, evidence.FAILED)
        self.assertIn("delivered before the switch", outcome.message)

    def test_rendition_already_presented_before_trigger_fails(self):
        outcome = self.check(presented(self.TRIGGER_NS - 10, 1, 89, stream=6))
        self.assertEqual(outcome.status, evidence.FAILED)
        self.assertIn("already presented", outcome.message)

    def test_recorded_selection_without_immediate_restart_fails(self):
        recorded = GOLDEN.with_name("manual-video-switch-without-restart.jsonl")
        expected = expectation(
            require=["C15"], video={"frame_rate": [30, 1], "frames": 300,
                                    "streams": {"0": {"rendition": 0},
                                                "1": {"rendition": 1}}},
            video_switch={"position_us": 3_000_000, "rendition": 1,
                          "max_latency_us": self.LIMIT_US})
        results = check.check_text(recorded.read_text(encoding="utf-8"),
                                   expected, check.load_checks())
        outcomes = {info.identifier: outcome for info, outcome in results}
        self.assertEqual(outcomes["C0"].status, evidence.PASSED)
        self.assertEqual(outcomes["C15"].status, evidence.FAILED)
        self.assertIn("never presented", outcomes["C15"].message)


class EveryFrameOnceTest(unittest.TestCase):
    def check(self, lines, **fields):
        return run(rules_video.every_frame_once, lines, expectation(**fields))

    def test_a_clean_run_passes(self):
        self.assertEqual(
            self.check([attached()] + play(30)).status, evidence.PASSED)

    def test_drops_and_presents_together_cover_every_frame(self):
        lines = play(3) + [dropped(1100, 1, 3), dropped(1110, 1, 4)] + play(
            3, first=5, start=1200)
        self.assertEqual(self.check(lines).status, evidence.PASSED)

    def test_a_refused_frame_counts_once(self):
        lines = play(3) + [
            presented(1100, 1, 3), dropped(1101, 1, 3, reason="refused")] + play(
                2, first=4, start=1200)
        self.assertEqual(self.check(lines).status, evidence.PASSED)

    def test_a_duplicate_frame_fails_and_names_both_lines(self):
        lines = play(3) + [presented(1100, 1, 2)]
        outcome = self.check([attached()] + lines)
        self.assertEqual(outcome.status, evidence.FAILED)
        self.assertIn("frame 2 is accounted for 2 times", outcome.message)
        self.assertEqual(outcome.lines, (5, 6))

    def test_a_frame_that_is_presented_and_dropped_is_a_duplicate(self):
        lines = play(3) + [dropped(1100, 1, 1)]
        outcome = self.check(lines)
        self.assertEqual(outcome.status, evidence.FAILED)
        self.assertIn("frame 1 is accounted for 2 times", outcome.message)

    def test_a_missing_frame_fails_and_names_its_neighbours(self):
        lines = [presented(1000, 1, 0), presented(1010, 1, 1),
                 presented(1020, 1, 3)]
        outcome = self.check([attached()] + lines)
        self.assertEqual(outcome.status, evidence.FAILED)
        self.assertIn("frame 2 is missing", outcome.message)
        self.assertEqual(outcome.lines, (4, 5))

    def test_frames_that_the_platform_counted_are_not_missing(self):
        lines = [presented(1000, 1, 0, counted=10),
                 presented(1010, 1, 3, counted=13),
                 presented(1020, 1, 4, counted=14)]
        self.assertEqual(self.check(lines).status, evidence.PASSED)

    def test_a_gap_larger_than_the_platform_counted_still_fails(self):
        lines = [presented(1000, 1, 0, counted=10),
                 presented(1010, 1, 4, counted=13)]
        outcome = self.check(lines)
        self.assertEqual(outcome.status, evidence.FAILED)
        self.assertIn("frames 1 to 3 are missing", outcome.message)

    def test_a_gap_without_counts_on_both_sides_still_fails(self):
        for lines in (
                [presented(1000, 1, 0), presented(1010, 1, 3, counted=13)],
                [presented(1000, 1, 0, counted=10), presented(1010, 1, 3)]):
            self.assertEqual(self.check(lines).status, evidence.FAILED)

    def test_a_frame_that_was_dropped_is_not_covered_by_the_count(self):
        lines = [presented(1000, 1, 0, counted=10), dropped(1005, 1, 1),
                 presented(1010, 1, 3, counted=12)]
        self.assertEqual(self.check(lines).status, evidence.FAILED)

    def test_a_run_of_missing_frames_is_one_problem(self):
        lines = [presented(1000, 1, 0), presented(1010, 1, 4)]
        outcome = self.check(lines)
        self.assertIn("frames 1 to 3 are missing", outcome.message)
        self.assertNotIn("more", outcome.message)

    def test_a_frame_out_of_order_fails(self):
        lines = [presented(1000, 1, 0), presented(1010, 1, 2),
                 presented(1020, 1, 1), presented(1030, 1, 3)]
        outcome = self.check(lines)
        self.assertEqual(outcome.status, evidence.FAILED)
        self.assertIn("frame 1 was presented after frame 2", outcome.message)
        self.assertEqual(outcome.lines, (3, 4))

    def test_a_frame_of_a_stream_the_expectation_does_not_list_fails(self):
        lines = play(2) + [presented(1100, 1, 2, stream=2)]
        outcome = self.check(lines, video={"streams": {"0": {}, "1": {}}})
        self.assertEqual(outcome.status, evidence.FAILED)
        self.assertIn("stream 2, which the expectation does not list",
                      outcome.message)
        self.assertEqual(outcome.lines, (4,))

    def test_a_switch_between_listed_streams_passes(self):
        lines = play(2) + play(2, first=2, start=1100, stream=1)
        outcome = self.check(
            lines, video={"streams": {"0": {}, "1": {}}})
        self.assertEqual(outcome.status, evidence.PASSED)

    def test_frames_after_the_last_one_of_a_generation_are_not_missing(self):
        lines = play(3) + play(2, ticket=2, first=50, start=2000)
        self.assertEqual(self.check(lines).status, evidence.PASSED)

    def test_a_generation_is_checked_on_its_own(self):
        lines = play(3) + play(3, ticket=2, first=1, start=2000)
        self.assertEqual(self.check(lines).status, evidence.PASSED)

    def test_the_same_frame_in_two_generations_is_not_a_duplicate(self):
        lines = play(2) + play(2, ticket=2, start=2000)
        self.assertEqual(self.check(lines).status, evidence.PASSED)

    def test_records_of_threads_are_read_in_time_order(self):
        lines = [presented(1000, 1, 0), presented(1030, 1, 3),
                 dropped(1020, 1, 2), presented(1010, 1, 1)]
        self.assertEqual(self.check(lines).status, evidence.PASSED)

    def test_a_frame_without_a_stamp_fails_when_others_have_one(self):
        lines = play(2) + [presented(1100, 1, 2, stamped=False)]
        outcome = self.check(lines)
        self.assertEqual(outcome.status, evidence.FAILED)
        self.assertIn("has no stamp", outcome.message)

    def test_a_log_without_stamps_is_not_evaluated(self):
        lines = [presented(1000, 1, 0, stamped=False)]
        outcome = self.check(lines)
        self.assertEqual(outcome.status, evidence.NOT_EVALUATED)
        self.assertIn("no frame carries a stamp", outcome.message)

    def test_a_log_without_video_is_not_evaluated(self):
        outcome = self.check([attached()])
        self.assertEqual(outcome.status, evidence.NOT_EVALUATED)

    def test_the_track_comes_from_the_expectation(self):
        lines = play(2) + [presented(1100, 2, 7, track=2)]
        self.assertEqual(self.check(lines).status, evidence.PASSED)
        other = self.check(lines, video={"track": 2})
        self.assertEqual(other.status, evidence.PASSED)

    def test_several_video_tracks_need_a_named_track(self):
        lines = play(2) + [presented(1100, 1, 0, track=2)]
        outcome = self.check(lines, video=False)
        self.assertEqual(outcome.status, evidence.NOT_EVALUATED)
        self.assertIn("several tracks", outcome.message)

    def test_a_named_track_without_records_is_not_evaluated(self):
        outcome = self.check(play(2), video={"track": 9})
        self.assertEqual(outcome.status, evidence.NOT_EVALUATED)

    def test_the_rule_needs_no_video_in_the_expectation(self):
        self.assertEqual(
            self.check(play(3), video=False).status, evidence.PASSED)

    def test_the_golden_log_is_read_without_error(self):
        outcome = rules_video.every_frame_once(
            evidence.read_log(GOLDEN.read_text(encoding="utf-8")),
            expectation())
        self.assertIn(outcome.status, (evidence.PASSED, evidence.FAILED))


class FrameCountTest(unittest.TestCase):
    def ending(self, lines):
        return [attached()] + lines + [event(5000, "ended")]

    def check(self, lines, video=None, **fields):
        return run(rules_video.frame_count, lines,
                   expectation(video=video, **fields))

    def test_every_frame_to_the_end_passes(self):
        outcome = self.check(self.ending(play(30)))
        self.assertEqual(outcome.status, evidence.PASSED)

    def test_the_end_can_be_a_port_state(self):
        lines = [attached()] + play(30) + [state(5000, 1, "end_of_stream")]
        self.assertEqual(self.check(lines).status, evidence.PASSED)

    def test_a_missing_frame_fails(self):
        outcome = self.check(self.ending(play(29)))
        self.assertEqual(outcome.status, evidence.FAILED)
        self.assertIn("29 frames", outcome.message)
        self.assertIn("the clip has 30", outcome.message)

    def test_an_extra_frame_fails(self):
        outcome = self.check(self.ending(play(31)))
        self.assertEqual(outcome.status, evidence.FAILED)

    def test_exactly_the_allowed_drops_pass(self):
        lines = play(28) + [dropped(1500, 1, 28), dropped(1510, 1, 29)]
        outcome = self.check(
            self.ending(lines), allow={"dropped_frames": 2})
        self.assertEqual(outcome.status, evidence.PASSED)

    def test_one_drop_more_than_allowed_fails(self):
        lines = play(27) + [dropped(1500, 1, 27), dropped(1510, 1, 28),
                            dropped(1520, 1, 29)]
        outcome = self.check(
            self.ending(lines), allow={"dropped_frames": 2})
        self.assertEqual(outcome.status, evidence.FAILED)
        self.assertIn("3 frames were dropped and 2 may be", outcome.message)

    def test_a_drop_with_the_count_short_fails_for_the_count(self):
        lines = play(28) + [dropped(1500, 1, 28)]
        outcome = self.check(
            self.ending(lines), allow={"dropped_frames": 2})
        self.assertEqual(outcome.status, evidence.FAILED)
        self.assertIn("29 frames", outcome.message)

    def test_a_refused_frame_is_one_dropped_frame(self):
        lines = play(29) + [
            presented(1500, 1, 29), dropped(1501, 1, 29, reason="refused")]
        self.assertEqual(
            self.check(self.ending(lines)).status, evidence.FAILED)
        outcome = self.check(
            self.ending(lines), allow={"dropped_frames": 1})
        self.assertEqual(outcome.status, evidence.PASSED)

    def test_frames_without_stamps_count_by_their_records(self):
        lines = [presented(1000 + number, 1, number, stamped=False)
                 for number in range(30)]
        self.assertEqual(
            self.check(self.ending(lines)).status, evidence.PASSED)

    def test_a_run_that_never_ends_fails(self):
        outcome = self.check([attached()] + play(30))
        self.assertEqual(outcome.status, evidence.FAILED)
        self.assertIn("never reaches the end", outcome.message)

    def test_a_log_with_a_seek_is_not_evaluated(self):
        lines = self.ending(play(30)) + [seek(2000, 2, 0)]
        outcome = self.check(lines)
        self.assertEqual(outcome.status, evidence.NOT_EVALUATED)
        self.assertIn("seek", outcome.message)

    def test_a_run_that_does_not_end_is_not_evaluated(self):
        outcome = self.check(play(3), ends=False)
        self.assertEqual(outcome.status, evidence.NOT_EVALUATED)

    def test_an_expectation_without_video_is_not_evaluated(self):
        outcome = self.check(self.ending(play(30)), video=False)
        self.assertEqual(outcome.status, evidence.NOT_EVALUATED)

    def test_a_log_without_video_records_is_not_evaluated(self):
        outcome = self.check([attached(), event(5000, "ended")])
        self.assertEqual(outcome.status, evidence.NOT_EVALUATED)


class FirstFrameAfterSeekTest(unittest.TestCase):
    def check(self, lines, video=None, **fields):
        return run(rules_video.first_frame_after_seek, lines,
                   expectation(video=video, **fields))

    def after(self, ticket, frame, target, mode="accurate", resolved=None):
        return [seek(2000, ticket, target, mode, resolved)] + play(
            2, ticket=ticket, first=frame, start=2100)

    def test_an_accurate_seek_to_a_frame_start_passes(self):
        lines = play(3) + self.after(2, 150, 5_000_000)
        self.assertEqual(self.check(lines, video={"frames": 300}).status,
                         evidence.PASSED)

    def test_an_accurate_seek_inside_a_frame_wants_that_frame(self):
        lines = self.after(2, 150, 5_000_000 + FRAME_US - 100)
        self.assertEqual(self.check(lines, video={"frames": 300}).status,
                         evidence.PASSED)

    def test_the_frame_before_the_target_fails(self):
        lines = self.after(2, 149, 5_000_000)
        outcome = self.check(lines, video={"frames": 300})
        self.assertEqual(outcome.status, evidence.FAILED)
        self.assertIn("the first frame is 149 and the frame at the target is "
                      "150", outcome.message)
        self.assertEqual(outcome.lines, (2, 3))

    def test_the_frame_after_the_target_fails(self):
        lines = self.after(2, 151, 5_000_000)
        outcome = self.check(lines, video={"frames": 300})
        self.assertEqual(outcome.status, evidence.FAILED)

    def counted_after(self, frame, counted, before=10):
        return [presented(1500, 1, 40, counted=before), seek(2000, 2, 5_000_000),
                presented(2100, 2, frame, counted=counted)]

    def test_a_later_frame_that_the_platform_counted_passes(self):
        lines = self.counted_after(151, 12)
        self.assertEqual(self.check(lines, video={"frames": 300}).status,
                         evidence.PASSED)

    def test_a_frame_later_than_the_platform_counted_fails(self):
        lines = self.counted_after(152, 12)
        outcome = self.check(lines, video={"frames": 300})
        self.assertEqual(outcome.status, evidence.FAILED)
        self.assertIn("the first frame is 152", outcome.message)

    def test_a_later_frame_without_counts_fails(self):
        lines = [presented(1500, 1, 40), seek(2000, 2, 5_000_000),
                 presented(2100, 2, 151, counted=12)]
        outcome = self.check(lines, video={"frames": 300})
        self.assertEqual(outcome.status, evidence.FAILED)

    def test_a_count_never_excuses_a_frame_before_the_target(self):
        lines = self.counted_after(149, 14)
        outcome = self.check(lines, video={"frames": 300})
        self.assertEqual(outcome.status, evidence.FAILED)

    def test_a_count_does_not_excuse_a_later_frame_of_a_fast_seek(self):
        lines = [presented(1500, 1, 40, counted=10),
                 seek(2000, 2, 5_000_000, "fast", 5_000_000),
                 presented(2100, 2, 180, counted=20)]
        outcome = self.check(
            lines, video={"frames": 300, "key_frame_interval": 30})
        self.assertEqual(outcome.status, evidence.FAILED)

    def test_the_stream_offset_moves_the_frame_boundaries(self):
        streams = {"0": {"first_pts_us": 100000}}
        lines = self.after(2, 147, 5_000_000)
        outcome = self.check(
            lines, video={"frames": 300, "streams": streams})
        self.assertEqual(outcome.status, evidence.PASSED)

    def test_a_target_past_the_end_wants_the_last_frame(self):
        lines = self.after(2, 29, 9_000_000)
        self.assertEqual(self.check(lines).status, evidence.PASSED)

    def test_only_the_last_of_a_storm_has_to_present(self):
        lines = ([seek(2000, 2, 1_000_000), seek(2010, 3, 2_000_000),
                  seek(2020, 4, 3_000_000)]
                 + play(2, ticket=4, first=90, start=2100))
        outcome = self.check(lines, video={"frames": 300})
        self.assertEqual(outcome.status, evidence.PASSED)

    def test_a_replaced_seek_that_did_present_is_still_checked(self):
        lines = ([seek(2000, 2, 1_000_000)]
                 + play(2, ticket=2, first=31, start=2100)
                 + [seek(2200, 3, 3_000_000)]
                 + play(2, ticket=3, first=90, start=2300))
        outcome = self.check(lines, video={"frames": 300})
        self.assertEqual(outcome.status, evidence.FAILED)
        self.assertIn("ticket 2", outcome.message)

    def browser_seek(self, *after, target=5_000_000):
        return ([presented(1500, 1, 40, counted=10), seek(2000, 2, target),
                 event(2000, "seeking", target)] + list(after))

    def test_a_frame_painted_before_seeked_is_ignored(self):
        lines = self.browser_seek(
            presented(2010, 2, 41, counted=11), event(2020, "seeked", 5_000_000),
            presented(2030, 2, 150, counted=12),
            presented(2040, 2, 151, counted=13))
        outcome = self.check(lines, video={"frames": 300})
        self.assertEqual(outcome.status, evidence.PASSED)

    def test_the_first_frame_painted_after_seeked_is_checked(self):
        lines = self.browser_seek(
            presented(2010, 2, 150, counted=11), event(2020, "seeked", 5_000_000),
            presented(2030, 2, 149, counted=12))
        outcome = self.check(lines, video={"frames": 300})
        self.assertEqual(outcome.status, evidence.FAILED)
        self.assertIn("the first frame is 149", outcome.message)

    def test_a_frame_painted_with_seeked_counts(self):
        lines = self.browser_seek(
            event(2020, "seeked", 5_000_000), presented(2020, 2, 149, counted=11))
        outcome = self.check(lines, video={"frames": 300})
        self.assertEqual(outcome.status, evidence.FAILED)

    def test_the_target_frame_painted_before_seeked_counts(self):
        lines = self.browser_seek(
            presented(2010, 2, 150, counted=11), event(2020, "seeked", 5_000_000),
            presented(2030, 2, 151, counted=12),
            presented(2040, 2, 152, counted=13))
        outcome = self.check(lines, video={"frames": 300})
        self.assertEqual(outcome.status, evidence.PASSED)

    def test_a_frame_past_the_target_before_seeked_does_not_hide_it(self):
        lines = self.browser_seek(
            presented(2005, 2, 151, counted=11),
            presented(2010, 2, 150, counted=12), event(2020, "seeked", 5_000_000),
            presented(2030, 2, 151, counted=13),
            presented(2040, 2, 152, counted=14))
        outcome = self.check(lines, video={"frames": 300})
        self.assertEqual(outcome.status, evidence.PASSED)

    def test_an_old_frame_before_seeked_does_not_excuse_a_late_frame(self):
        lines = self.browser_seek(
            presented(2010, 2, 41, counted=11), event(2020, "seeked", 5_000_000),
            presented(2030, 2, 151, counted=12))
        outcome = self.check(lines, video={"frames": 300})
        self.assertEqual(outcome.status, evidence.FAILED)
        self.assertIn("the first frame is 151", outcome.message)

    def test_a_frame_after_seeked_before_the_target_still_fails(self):
        lines = self.browser_seek(
            presented(2010, 2, 150, counted=11), event(2020, "seeked", 5_000_000),
            presented(2030, 2, 151, counted=12),
            presented(2040, 2, 120, counted=13))
        outcome = self.check(lines, video={"frames": 300})
        self.assertEqual(outcome.status, evidence.FAILED)
        self.assertIn("frame 120 was presented", outcome.message)

    def test_a_later_frame_before_the_target_fails(self):
        lines = self.browser_seek(
            event(2020, "seeked", 5_000_000),
            presented(2030, 2, 150, counted=11),
            presented(2040, 2, 120, counted=12))
        outcome = self.check(lines, video={"frames": 300})
        self.assertEqual(outcome.status, evidence.FAILED)
        self.assertIn("frame 120 was presented and the frame at the target "
                      "is 150", outcome.message)
        self.assertEqual(outcome.lines, (3, 7))

    def test_a_later_frame_without_a_stamp_fails(self):
        lines = self.browser_seek(
            event(2020, "seeked", 5_000_000),
            presented(2030, 2, 150, counted=11),
            presented(2040, 2, 151, counted=12, stamped=False))
        outcome = self.check(lines, video={"frames": 300})
        self.assertEqual(outcome.status, evidence.FAILED)
        self.assertIn("has no stamp", outcome.message)
        self.assertEqual(outcome.lines, (3, 7))

    def test_an_old_frame_after_seeked_fails_by_default(self):
        lines = self.browser_seek(
            event(2020, "seeked", 5_000_000),
            presented(2030, 2, 41, counted=11),
            presented(2040, 2, 150, counted=12))
        outcome = self.check(lines, video={"frames": 300})
        self.assertEqual(outcome.status, evidence.FAILED)
        self.assertIn("the first frame is 41", outcome.message)

    def test_an_allowed_old_frame_after_seeked_does_not_count(self):
        lines = self.browser_seek(
            event(2020, "seeked", 5_000_000),
            presented(2030, 2, 41, counted=11),
            presented(2040, 2, 150, counted=12),
            presented(2050, 2, 151, counted=13))
        outcome = self.check(lines, video={"frames": 300},
                             allow={"old_frames_after_seeked": 1})
        self.assertEqual(outcome.status, evidence.PASSED)
        self.assertIn("1 frames of the old position", outcome.message)

    def test_an_allowed_old_frame_after_a_backward_seek_does_not_count(self):
        lines = self.browser_seek(
            event(2020, "seeked", 1_000_000),
            presented(2030, 2, 41, counted=11),
            presented(2040, 2, 31, counted=13),
            target=1_000_000)
        outcome = self.check(lines, video={"frames": 300},
                             allow={"old_frames_after_seeked": 1})
        self.assertEqual(outcome.status, evidence.PASSED)

    def test_the_allowance_is_only_for_the_frame_after_the_last_old_one(self):
        lines = self.browser_seek(
            event(2020, "seeked", 5_000_000),
            presented(2030, 2, 43, counted=11),
            presented(2040, 2, 150, counted=12))
        outcome = self.check(lines, video={"frames": 300},
                             allow={"old_frames_after_seeked": 1})
        self.assertEqual(outcome.status, evidence.FAILED)
        self.assertIn("the first frame is 43", outcome.message)

    def test_more_old_frames_than_the_allowance_fail(self):
        lines = self.browser_seek(
            event(2020, "seeked", 5_000_000),
            presented(2030, 2, 41, counted=11),
            presented(2040, 2, 42, counted=12),
            presented(2050, 2, 150, counted=13))
        outcome = self.check(lines, video={"frames": 300},
                             allow={"old_frames_after_seeked": 1})
        self.assertEqual(outcome.status, evidence.FAILED)
        self.assertIn("the first frame is 42", outcome.message)

    def test_an_allowed_old_frame_does_not_excuse_a_late_frame(self):
        lines = self.browser_seek(
            event(2020, "seeked", 5_000_000),
            presented(2030, 2, 41, counted=11),
            presented(2040, 2, 152, counted=12))
        outcome = self.check(lines, video={"frames": 300},
                             allow={"old_frames_after_seeked": 1})
        self.assertEqual(outcome.status, evidence.FAILED)
        self.assertIn("the first frame is 152", outcome.message)

    def test_a_seek_that_paints_only_an_allowed_old_frame_presented_none(self):
        lines = self.browser_seek(
            event(2020, "seeked", 5_000_000),
            presented(2030, 2, 41, counted=11))
        outcome = self.check(lines, video={"frames": 300},
                             allow={"old_frames_after_seeked": 1})
        self.assertEqual(outcome.status, evidence.FAILED)
        self.assertIn("presented no frame", outcome.message)

    def test_the_allowance_does_not_apply_without_seeking_events(self):
        lines = [presented(1500, 1, 40, counted=10), seek(2000, 2, 5_000_000),
                 presented(2030, 2, 41, counted=11),
                 presented(2040, 2, 150, counted=12)]
        outcome = self.check(lines, video={"frames": 300},
                             allow={"old_frames_after_seeked": 1})
        self.assertEqual(outcome.status, evidence.FAILED)
        self.assertIn("the first frame is 41", outcome.message)

    def test_a_last_seek_that_paints_only_before_seeked_fails(self):
        lines = self.browser_seek(
            presented(2010, 2, 41, counted=11), event(2020, "seeked", 5_000_000))
        outcome = self.check(lines, video={"frames": 300})
        self.assertEqual(outcome.status, evidence.FAILED)
        self.assertIn("presented no frame", outcome.message)

    def test_a_seek_without_seeked_is_a_replaced_seek(self):
        lines = (self.browser_seek(presented(2010, 2, 41, counted=11))
                 + [seek(2100, 3, 6_000_000), event(2100, "seeking", 6_000_000),
                    event(2120, "seeked", 6_000_000),
                    presented(2130, 3, 180, counted=12)])
        self.assertEqual(self.check(lines, video={"frames": 300}).status,
                         evidence.PASSED)
        outcome = self.check(lines, video={"frames": 300},
                             allow={"replaced_seeks": 0})
        self.assertEqual(outcome.status, evidence.FAILED)

    def test_seeked_of_a_later_seek_does_not_count_for_an_earlier_one(self):
        lines = (self.browser_seek(presented(2010, 2, 150, counted=11))
                 + [seek(2100, 3, 6_000_000), event(2100, "seeking", 6_000_000),
                    event(2120, "seeked", 6_000_000),
                    presented(2130, 3, 180, counted=12)])
        outcome = self.check(lines, video={"frames": 300},
                             allow={"replaced_seeks": 0})
        self.assertIn("1 of 2 seeks were replaced", outcome.message)

    def storm(self, **allow):
        lines = ([seek(2000 + number, number, number * 1_000_000)
                  for number in range(2, 6)]
                 + play(2, ticket=5, first=150, start=2100))
        return self.check(
            lines, video={"frames": 300}, allow=allow)

    def test_a_replaced_seek_is_allowed_unless_the_expectation_bounds_them(self):
        self.assertEqual(self.storm().status, evidence.PASSED)

    def test_replaced_seeks_up_to_the_bound_pass(self):
        self.assertEqual(self.storm(replaced_seeks=3).status,
                         evidence.PASSED)

    def test_more_replaced_seeks_than_the_bound_fail(self):
        outcome = self.storm(replaced_seeks=2)
        self.assertEqual(outcome.status, evidence.FAILED)
        self.assertIn("3 of 4 seeks were replaced before they presented a "
                      "frame and 2 may be", outcome.message)
        self.assertEqual(outcome.lines, (2, 3, 4))

    def test_a_bound_of_zero_requires_every_seek_to_present(self):
        outcome = self.storm(replaced_seeks=0)
        self.assertEqual(outcome.status, evidence.FAILED)

    def test_the_message_counts_the_seeks_that_presented(self):
        lines = self.after(2, 150, 5_000_000)
        outcome = self.check(lines, video={"frames": 300})
        self.assertEqual(outcome.message,
                         "1 of 1 seeks presented the frame that they should")

    def test_the_last_seek_presenting_nothing_fails(self):
        lines = (self.after(2, 150, 5_000_000)
                 + [seek(3000, 3, 6_000_000)])
        outcome = self.check(lines, video={"frames": 300})
        self.assertEqual(outcome.status, evidence.FAILED)
        self.assertIn("the last seek, of ticket 3, presented no frame",
                      outcome.message)

    def test_a_refused_first_frame_is_still_the_first_presented_frame(self):
        lines = [seek(2000, 2, 5_000_000),
                 presented(2100, 2, 150), dropped(2101, 2, 150, "refused"),
                 presented(2200, 2, 151)]
        outcome = self.check(lines, video={"frames": 300})
        self.assertEqual(outcome.status, evidence.PASSED)

    def test_a_frame_dropped_late_is_not_the_first_presented_frame(self):
        lines = [seek(2000, 2, 5_000_000), dropped(2100, 2, 150),
                 presented(2200, 2, 151)]
        outcome = self.check(lines, video={"frames": 300})
        self.assertEqual(outcome.status, evidence.FAILED)
        self.assertIn("the first frame is 151", outcome.message)

    def test_a_fast_seek_lands_on_the_resolved_key_frame(self):
        video = {"frames": 300, "key_frame_interval": 30}
        lines = self.after(2, 120, 4_500_000, "fast", 4_000_000)
        self.assertEqual(self.check(lines, video=video).status, evidence.PASSED)

    def test_a_fast_seek_to_another_frame_than_resolved_fails(self):
        video = {"frames": 300, "key_frame_interval": 30}
        lines = self.after(2, 121, 4_500_000, "fast", 4_000_000)
        outcome = self.check(lines, video=video)
        self.assertEqual(outcome.status, evidence.FAILED)
        self.assertIn("the frame at that position is 120", outcome.message)

    def test_a_fast_seek_to_a_frame_that_is_not_a_key_frame_fails(self):
        video = {"frames": 300, "key_frame_interval": 30}
        lines = self.after(2, 121, 4_500_000, "fast", 4_040_000)
        outcome = self.check(lines, video=video)
        self.assertEqual(outcome.status, evidence.FAILED)
        self.assertIn("not a key frame", outcome.message)

    def test_a_fast_seek_more_than_a_group_away_fails(self):
        video = {"frames": 300, "key_frame_interval": 30}
        lines = self.after(2, 60, 4_500_000, "fast", 2_000_000)
        outcome = self.check(lines, video=video)
        self.assertEqual(outcome.status, evidence.FAILED)
        self.assertIn("more than one group of pictures", outcome.message)

    def test_a_fast_seek_without_a_key_frame_interval_is_not_evaluated(self):
        lines = self.after(2, 120, 4_500_000, "fast", 4_000_000)
        outcome = self.check(lines, video={"frames": 300})
        self.assertEqual(outcome.status, evidence.NOT_EVALUATED)
        self.assertIn("key_frame_interval", outcome.message)

    def test_an_accurate_seek_needs_no_key_frame_interval(self):
        lines = self.after(2, 150, 5_000_000)
        self.assertEqual(
            self.check(lines, video={"frames": 300}).status, evidence.PASSED)

    def test_an_unknown_mode_fails(self):
        lines = self.after(2, 150, 5_000_000, "wide")
        outcome = self.check(lines, video={"frames": 300})
        self.assertEqual(outcome.status, evidence.FAILED)
        self.assertIn("unknown mode", outcome.message)

    def test_a_first_frame_without_a_stamp_fails(self):
        lines = ([presented(1000, 1, 0)] + [seek(2000, 2, 5_000_000)]
                 + [presented(2100, 2, 150, stamped=False)])
        outcome = self.check(lines, video={"frames": 300})
        self.assertEqual(outcome.status, evidence.FAILED)
        self.assertIn("has no stamp", outcome.message)

    def test_a_log_without_a_seek_is_not_evaluated(self):
        outcome = self.check(play(3))
        self.assertEqual(outcome.status, evidence.NOT_EVALUATED)
        self.assertIn("no seek", outcome.message)

    def test_a_log_without_stamps_is_not_evaluated(self):
        lines = [seek(2000, 2, 0), presented(2100, 2, 0, stamped=False)]
        outcome = self.check(lines)
        self.assertEqual(outcome.status, evidence.NOT_EVALUATED)

    def test_an_expectation_without_video_is_not_evaluated(self):
        outcome = self.check(self.after(2, 150, 5_000_000), video=False)
        self.assertEqual(outcome.status, evidence.NOT_EVALUATED)

    def test_frames_of_the_old_ticket_are_not_the_first_frame(self):
        lines = (play(2) + [seek(2000, 2, 5_000_000), presented(2050, 1, 2)]
                 + play(2, ticket=2, first=150, start=2100))
        outcome = self.check(lines, video={"frames": 300})
        self.assertEqual(outcome.status, evidence.PASSED)


class NoOldOutputTest(unittest.TestCase):
    def check(self, lines):
        return run(rules_video.no_old_output, lines, expectation(video=False))

    def test_tickets_that_rise_pass(self):
        lines = play(2) + [state(1100, 2)] + play(2, ticket=2, start=1200)
        self.assertEqual(self.check(lines).status, evidence.PASSED)

    def test_a_frame_of_ticket_3_after_one_of_ticket_4_fails(self):
        lines = [presented(1000, 4, 0), presented(1010, 3, 1)]
        outcome = self.check(lines)
        self.assertEqual(outcome.status, evidence.FAILED)
        self.assertIn("video_presented of ticket 3 follows one of ticket 4",
                      outcome.message)
        self.assertEqual(outcome.lines, (2, 3))

    def test_a_span_of_an_older_ticket_after_a_newer_one_fails(self):
        lines = [audio(1000, 2), audio(1010, 1, pts=10000)]
        outcome = self.check(lines)
        self.assertEqual(outcome.status, evidence.FAILED)
        self.assertIn("audio_rendered of ticket 1", outcome.message)

    def test_the_two_kinds_are_ordered_on_their_own(self):
        lines = [presented(1000, 4, 0), audio(1010, 3), audio(1020, 4),
                 presented(1030, 4, 1)]
        self.assertEqual(self.check(lines).status, evidence.PASSED)

    def test_a_frame_of_ticket_3_after_the_state_of_ticket_4_fails(self):
        lines = [presented(1000, 3, 0), state(1100, 4),
                 presented(1200, 3, 1)]
        outcome = self.check(lines)
        self.assertEqual(outcome.status, evidence.FAILED)
        self.assertIn("follows the first state of ticket 4", outcome.message)
        self.assertEqual(outcome.lines, (3, 4))

    def test_an_old_span_after_the_new_state_fails(self):
        lines = [audio(1000, 1), state(1100, 2), audio(1200, 1, pts=10000)]
        self.assertEqual(self.check(lines).status, evidence.FAILED)

    def test_output_at_the_instant_of_the_state_passes(self):
        lines = [presented(1000, 3, 0), state(1100, 4),
                 presented(1100, 3, 1), audio(1100, 3)]
        self.assertEqual(self.check(lines).status, evidence.PASSED)

    def test_the_first_state_of_a_ticket_is_the_one_that_counts(self):
        lines = [state(1100, 4), state(1500, 4, "ready"),
                 presented(1200, 3, 0)]
        self.assertEqual(self.check(lines).status, evidence.FAILED)

    def test_a_later_state_does_not_hide_output_before_it(self):
        lines = [presented(1000, 3, 0), state(1100, 4)]
        self.assertEqual(self.check(lines).status, evidence.PASSED)

    def test_a_state_of_an_older_ticket_does_not_matter(self):
        lines = [state(1000, 2), presented(1100, 3, 0)]
        self.assertEqual(self.check(lines).status, evidence.PASSED)

    def test_a_log_without_output_is_not_evaluated(self):
        outcome = self.check([attached(), state(1100, 1)])
        self.assertEqual(outcome.status, evidence.NOT_EVALUATED)

    def test_the_rule_needs_no_expectation_of_video(self):
        outcome = run(rules_video.no_old_output, [presented(1000, 1, 0)],
                      expectation(video=False))
        self.assertEqual(outcome.status, evidence.PASSED)


class StampAgreesWithTimeTest(unittest.TestCase):
    def check(self, lines, video=None):
        return run(rules_video.stamp_agrees_with_time, lines,
                   expectation(video=video))

    def test_frames_at_their_stamped_time_pass(self):
        self.assertEqual(self.check(play(10)).status, evidence.PASSED)

    def test_half_a_frame_of_error_passes_and_more_fails(self):
        half = FRAME_US // 2
        within = [presented(1000, 1, 3, pts=3 * FRAME_US + half - 1)]
        beyond = [presented(1000, 1, 3, pts=3 * FRAME_US + half + 2)]
        self.assertEqual(self.check(within).status, evidence.PASSED)
        outcome = self.check(beyond)
        self.assertEqual(outcome.status, evidence.FAILED)
        self.assertIn("frame 3 of stream 0", outcome.message)

    def test_a_time_early_by_a_frame_fails(self):
        outcome = self.check([presented(1000, 1, 3, pts=2 * FRAME_US)])
        self.assertEqual(outcome.status, evidence.FAILED)
        self.assertEqual(outcome.lines, (2,))

    def test_the_stream_offset_is_added(self):
        video = {"streams": {"1": {"first_pts_us": 1_000_000}}}
        good = [presented(1000, 1, 3, stream=1, pts=1_000_000 + 3 * FRAME_US)]
        bad = [presented(1000, 1, 3, stream=1, pts=3 * FRAME_US)]
        self.assertEqual(self.check(good, video).status, evidence.PASSED)
        self.assertEqual(self.check(bad, video).status, evidence.FAILED)

    def test_a_dropped_frame_is_checked_too(self):
        outcome = self.check([dropped(1000, 1, 3, pts=0)])
        self.assertEqual(outcome.status, evidence.FAILED)

    def test_a_frame_rate_that_is_not_whole_is_exact(self):
        video = {"frame_rate": [30000, 1001]}
        lines = [presented(1000, 1, 300, pts=10_010_000)]
        self.assertEqual(self.check(lines, video).status, evidence.PASSED)

    def test_a_stamped_frame_without_a_time_fails(self):
        text = line("video_presented", 1000, ticket=1, track=1, stream=0,
                    frame=3)
        outcome = self.check([text])
        self.assertEqual(outcome.status, evidence.FAILED)
        self.assertIn("no pts_us", outcome.message)

    def test_a_log_without_stamps_is_not_evaluated(self):
        outcome = self.check([presented(1000, 1, 0, stamped=False)])
        self.assertEqual(outcome.status, evidence.NOT_EVALUATED)

    def test_an_expectation_without_video_is_not_evaluated(self):
        outcome = run(rules_video.stamp_agrees_with_time, play(2),
                      expectation(video=False))
        self.assertEqual(outcome.status, evidence.NOT_EVALUATED)


class FramesTakenOnTimeTest(unittest.TestCase):
    def check(self, lines, video=None, **fields):
        return run(rules_video.frames_taken_on_time, lines,
                   expectation(video=video, **fields))

    def taken(self, frame, lateness, **fields):
        return presented(
            1000 + frame, 1, frame, clock=frame * FRAME_US + lateness, **fields)

    def test_frames_taken_inside_their_interval_pass(self):
        lines = [self.taken(1, 0), self.taken(2, FRAME_US // 2)]
        self.assertEqual(self.check(lines).status, evidence.PASSED)

    def test_a_frame_one_duration_late_passes_and_one_microsecond_more_fails(self):
        self.assertEqual(
            self.check([self.taken(1, FRAME_US)]).status, evidence.PASSED)
        outcome = self.check([self.taken(1, FRAME_US + 1)])
        self.assertEqual(outcome.status, evidence.FAILED)
        self.assertIn(f"{FRAME_US + 1} us late", outcome.message)
        self.assertEqual(outcome.lines, (2,))

    def test_a_frame_taken_before_its_time_fails(self):
        outcome = self.check([self.taken(1, -5)])
        self.assertEqual(outcome.status, evidence.FAILED)
        self.assertIn("5 us before its time", outcome.message)

    def test_the_lateness_of_the_expectation_replaces_one_frame(self):
        lines = [self.taken(1, 2 * FRAME_US)]
        self.assertEqual(self.check(lines).status, evidence.FAILED)
        outcome = self.check(
            lines, allow={"lateness_us": 2 * FRAME_US})
        self.assertEqual(outcome.status, evidence.PASSED)

    def test_the_lateness_alone_needs_no_video(self):
        lines = [self.taken(1, 100)]
        outcome = self.check(lines, video=False, allow={"lateness_us": 100})
        self.assertEqual(outcome.status, evidence.PASSED)
        outcome = self.check(lines, video=False)
        self.assertEqual(outcome.status, evidence.NOT_EVALUATED)

    def test_a_refused_frame_was_still_taken(self):
        lines = [self.taken(1, FRAME_US + 5),
                 dropped(2000, 1, 1, reason="refused")]
        self.assertEqual(self.check(lines).status, evidence.FAILED)

    def test_a_dropped_frame_was_not_taken(self):
        lines = [dropped(1000, 1, 1)]
        outcome = self.check(lines)
        self.assertEqual(outcome.status, evidence.NOT_EVALUATED)

    def test_frames_without_a_clock_are_not_evaluated(self):
        outcome = self.check([presented(1000, 1, 1)])
        self.assertEqual(outcome.status, evidence.NOT_EVALUATED)
        self.assertIn("clock_us", outcome.message)

    def test_frames_need_no_stamp(self):
        lines = [self.taken(1, 0, stamped=False)]
        self.assertEqual(self.check(lines).status, evidence.PASSED)


class RenditionOfEachFrameTest(unittest.TestCase):
    STREAMS = {"0": {"rendition": 0}, "1": {"rendition": 1},
               "2": {"rendition": 2}}

    def check(self, lines, streams=None, **fields):
        video = {"streams": self.STREAMS if streams is None else streams}
        return run(rules_video.rendition_of_each_frame, lines,
                   expectation(video=video, **fields))

    def test_frames_of_the_announced_rendition_pass(self):
        lines = ([rendition(900, 1, 0)] + play(3)
                 + [rendition(1100, 1, 2, pts=3 * FRAME_US)]
                 + play(3, first=3, start=1200, stream=2))
        self.assertEqual(self.check(lines).status, evidence.PASSED)

    def test_a_frame_of_another_stream_fails_and_names_the_line(self):
        lines = ([rendition(900, 1, 0)] + play(2)
                 + [presented(1100, 1, 2, stream=1)])
        outcome = self.check(lines)
        self.assertEqual(outcome.status, evidence.FAILED)
        self.assertIn("rendition 1, and the log says rendition 0",
                      outcome.message)
        self.assertEqual(outcome.lines, (2, 5))

    def test_a_switch_that_the_log_does_not_announce_fails(self):
        lines = [rendition(900, 1, 0)] + play(2) + play(
            2, first=2, start=1100, stream=1)
        self.assertEqual(self.check(lines).status, evidence.FAILED)

    def test_the_last_rendition_at_or_before_the_frame_counts(self):
        lines = [rendition(900, 1, 0), rendition(901, 1, 1, pts=2 * FRAME_US)]
        lines += play(2) + play(2, first=2, start=1100, stream=1)
        self.assertEqual(self.check(lines).status, evidence.PASSED)
        later = [rendition(900, 1, 0), rendition(901, 1, 1, pts=3 * FRAME_US)]
        later += play(2) + play(2, first=2, start=1100, stream=1)
        self.assertEqual(self.check(later).status, evidence.FAILED)

    def test_recalled_rendition_uses_log_order(self):
        lines = [rendition(901, 1, 0), rendition(900, 1, 1)]
        self.assertEqual(self.check(lines + play(2, stream=1)).status,
                         evidence.PASSED)

    def test_recalled_rendition_only_applies_to_subsequent_presentations(self):
        lines = [rendition(900, 1, 0), presented(1000, 1, 0),
                 rendition(990, 1, 1), presented(1100, 1, 0, stream=1)]
        self.assertEqual(self.check(lines).status, evidence.PASSED)

    def test_future_announcement_cannot_validate_an_earlier_presentation(self):
        lines = [presented(1000, 1, 0), rendition(990, 1, 0)]
        self.assertEqual(self.check(lines).status, evidence.FAILED)

    def test_rendition_with_unknown_media_time_cannot_validate_a_frame(self):
        lines = [line("rendition", 900, ticket=1, track=1, index=0)] + play(1)
        self.assertEqual(self.check(lines).status, evidence.FAILED)

    def test_each_ticket_has_its_own_renditions(self):
        lines = [rendition(900, 1, 0), rendition(901, 2, 1)]
        lines += play(2) + play(2, ticket=2, first=2, start=1100, stream=1)
        self.assertEqual(self.check(lines).status, evidence.PASSED)

    def test_a_frame_before_any_rendition_record_of_its_ticket_fails(self):
        lines = [rendition(900, 1, 0)] + play(2) + play(
            2, ticket=2, first=2, start=1100)
        outcome = self.check(lines)
        self.assertEqual(outcome.status, evidence.FAILED)
        self.assertIn("no rendition record of ticket 2", outcome.message)

    def test_a_stream_without_a_named_rendition_fails(self):
        lines = [rendition(900, 1, 0)] + play(2)
        outcome = self.check(lines, streams={"1": {"rendition": 1}})
        self.assertEqual(outcome.status, evidence.FAILED)
        self.assertIn("names no rendition", outcome.message)

    def test_another_tracks_rendition_is_not_this_tracks(self):
        lines = [rendition(900, 1, 0), rendition(901, 1, 1, track=2)] + play(2)
        self.assertEqual(self.check(lines).status, evidence.PASSED)

    def test_the_default_video_track_excludes_audio_renditions(self):
        lines = [rendition(900, 1, 0), rendition(901, 1, 1, track=2)] + play(2)
        expected = expectation(video={"streams": self.STREAMS})
        expected = dataclasses.replace(expected, video=dataclasses.replace(expected.video, track=None))
        self.assertEqual(run(rules_video.rendition_of_each_frame, lines, expected).status,
                         evidence.PASSED)

    def test_a_log_without_rendition_records_is_not_evaluated(self):
        outcome = self.check(play(2))
        self.assertEqual(outcome.status, evidence.NOT_EVALUATED)
        self.assertIn("no rendition record", outcome.message)

    def test_streams_without_renditions_are_not_evaluated(self):
        lines = [rendition(900, 1, 0)] + play(2)
        outcome = self.check(lines, streams={"0": {}})
        self.assertEqual(outcome.status, evidence.NOT_EVALUATED)

    def test_a_log_without_stamps_is_not_evaluated(self):
        lines = [rendition(900, 1, 0), presented(1000, 1, 0, stamped=False)]
        self.assertEqual(
            self.check(lines).status, evidence.NOT_EVALUATED)

    def test_an_expectation_without_video_is_not_evaluated(self):
        outcome = run(rules_video.rendition_of_each_frame,
                      [rendition(900, 1, 0)] + play(2),
                      expectation(video=False))
        self.assertEqual(outcome.status, evidence.NOT_EVALUATED)


class RuleTableTest(unittest.TestCase):
    def test_the_module_checks_exactly_the_video_rules(self):
        self.assertEqual(set(rules_video.CHECKS),
                         {"C1", "C2", "C3", "C4", "C5", "C6", "C14", "C15"})
        self.assertLessEqual(set(rules_video.CHECKS), set(evidence.RULE_IDS))

    def test_the_checker_loads_the_module(self):
        self.assertLessEqual(set(rules_video.CHECKS), set(check.load_checks()))

    def test_every_rule_reads_the_golden_log(self):
        log = evidence.read_log(GOLDEN.read_text(encoding="utf-8"))
        for identifier, rule in rules_video.CHECKS.items():
            with self.subTest(rule=identifier):
                for expected in (
                        expectation(video=False),
                        evidence.read_expectation(
                            pathlib.Path(__file__).with_name("testdata")
                            .joinpath("expectation.json")
                            .read_text(encoding="utf-8"))):
                    outcome = rule(log, expected)
                    self.assertIn(outcome.status, (
                        evidence.PASSED, evidence.FAILED,
                        evidence.NOT_EVALUATED))

    def test_a_clean_run_passes_every_video_rule_through_the_tool(self):
        lines = ([attached(), rendition(900, 1, 0)] + play(30)
                 + [event(5000, "ended")])
        expected = expectation(
            require=["C1", "C2", "C4", "C5", "C6", "C14"],
            video={"streams": {"0": {"rendition": 0}}})
        log = read(*lines)
        results = evidence.evaluate(log, expected, check.load_checks())
        statuses = {info.identifier: outcome.status
                    for info, outcome in results}
        for identifier in ("C1", "C2", "C4", "C5", "C6", "C14"):
            self.assertEqual(statuses[identifier], evidence.PASSED, identifier)
        self.assertEqual(statuses["C3"], evidence.NOT_EVALUATED)
        self.assertEqual(json.loads(json.dumps(
            evidence.report(results, expected)))["result"], "passed")


if __name__ == "__main__":
    unittest.main()
