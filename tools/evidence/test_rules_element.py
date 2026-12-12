import pathlib
import unittest

import evidence
import rules_element
from evidence_testing import (
    FRAME_US, attached, clock_record, event, expectation, presented, read,
    seek, state)

GOLDEN = pathlib.Path(__file__).with_name("testdata") / "golden_log.jsonl"
MS = 1_000_000
SECOND = 1_000_000_000


class StateAndEventGrammarTest(unittest.TestCase):
    def check(self, lines, require=("C10",), **fields):
        return rules_element.state_and_event_grammar(
            read(attached(), *lines),
            expectation(require=require, video=False, **fields))

    def session(self):
        return [
            event(2, "loadstart"), state(3, 1, "ready"), event(4, "canplay"),
            event(5, "play"), state(6, 1, "presenting"),
            event(7, "playing"), presented(8, 1, 0),
            state(9, 1, "end_of_stream", track=1),
            state(10, 1, "end_of_stream"), event(11, "ended", 1000)]

    def test_a_clean_session_passes(self):
        self.assertEqual(self.check(self.session()).status, evidence.PASSED)

    def test_ready_then_presenting_after_a_seek_passes(self):
        lines = self.session()[:7] + [
            seek(20, 2, 5000), event(21, "seeking", 5000),
            state(22, 2, "ready"), state(23, 2, "presenting"),
            event(24, "seeked", 5000), state(25, 2, "end_of_stream"),
            event(26, "ended", 6000)]
        self.assertEqual(self.check(lines).status, evidence.PASSED)

    def test_presenting_before_ready_after_a_seek_fails(self):
        lines = self.session()[:7] + [
            seek(20, 2, 5000), event(21, "seeking", 5000),
            state(22, 2, "presenting"), event(24, "seeked", 5000),
            state(25, 2, "end_of_stream"), event(26, "ended", 6000)]
        outcome = self.check(lines)
        self.assertEqual(outcome.status, evidence.FAILED)
        self.assertIn("ticket 2: presenting cannot follow the start of the "
                      "generation", outcome.message)

    def test_presenting_twice_fails(self):
        lines = [state(3, 1, "ready"), state(6, 1, "presenting"),
                 state(7, 1, "presenting"), event(11, "ended")]
        outcome = self.check(lines + [state(10, 1, "end_of_stream")])
        self.assertEqual(outcome.status, evidence.FAILED)
        self.assertIn("presenting cannot follow presenting", outcome.message)
        self.assertEqual(outcome.lines, (4, 5))

    def test_ready_twice_fails(self):
        lines = [state(3, 1, "ready"), state(4, 1, "ready"),
                 state(10, 1, "end_of_stream"), event(11, "ended")]
        self.assertEqual(self.check(lines).status, evidence.FAILED)

    def test_starved_before_presenting_fails(self):
        lines = [state(3, 1, "ready"), state(4, 1, "starved"),
                 state(10, 1, "end_of_stream"), event(11, "ended")]
        outcome = self.check(lines)
        self.assertEqual(outcome.status, evidence.FAILED)
        self.assertIn("starved cannot follow ready", outcome.message)

    def test_starving_and_recovering_passes(self):
        lines = [
            state(3, 1, "ready"), state(4, 1, "presenting"),
            state(5, 1, "starved"), state(6, 1, "ready"),
            state(7, 1, "presenting"), state(10, 1, "end_of_stream"),
            event(11, "ended")]
        self.assertEqual(self.check(lines).status, evidence.PASSED)

    def test_presenting_straight_after_starving_fails(self):
        lines = [
            state(3, 1, "ready"), state(4, 1, "presenting"),
            state(5, 1, "starved"), state(7, 1, "presenting"),
            state(10, 1, "end_of_stream"), event(11, "ended")]
        outcome = self.check(lines)
        self.assertEqual(outcome.status, evidence.FAILED)
        self.assertIn("presenting cannot follow starved", outcome.message)

    def test_pausing_and_resuming_passes(self):
        lines = [
            state(3, 1, "ready"), state(4, 1, "presenting"),
            state(5, 1, "ready"), state(7, 1, "presenting"),
            state(10, 1, "end_of_stream"), event(11, "ended")]
        self.assertEqual(self.check(lines).status, evidence.PASSED)

    def test_an_unknown_state_fails(self):
        lines = [state(3, 1, "buffering"), state(10, 1, "end_of_stream"),
                 event(11, "ended")]
        outcome = self.check(lines)
        self.assertEqual(outcome.status, evidence.FAILED)
        self.assertIn("the state buffering is not known", outcome.message)

    def test_a_track_that_ends_can_leave_the_other_to_starve(self):
        lines = [
            state(3, 1, "ready"), state(4, 1, "presenting"),
            state(5, 1, "end_of_stream", track=2), state(6, 1, "starved"),
            state(7, 1, "ready"), state(8, 1, "presenting"),
            state(9, 1, "end_of_stream", track=1),
            state(10, 1, "end_of_stream"), event(11, "ended")]
        self.assertEqual(self.check(lines).status, evidence.PASSED)

    def test_a_track_that_ends_twice_fails(self):
        lines = [
            state(3, 1, "ready"), state(5, 1, "end_of_stream", track=2),
            state(6, 1, "end_of_stream", track=2),
            state(10, 1, "end_of_stream"), event(11, "ended")]
        outcome = self.check(lines)
        self.assertEqual(outcome.status, evidence.FAILED)
        self.assertIn("track 2 ends twice", outcome.message)

    def test_a_second_end_of_stream_fails(self):
        lines = [
            state(3, 1, "ready"), state(10, 1, "end_of_stream"),
            state(11, 1, "end_of_stream"), event(12, "ended")]
        outcome = self.check(lines)
        self.assertEqual(outcome.status, evidence.FAILED)
        self.assertIn("end_of_stream follows the end of the stream",
                      outcome.message)

    def test_a_state_after_the_end_fails(self):
        lines = [
            state(3, 1, "ready"), state(10, 1, "end_of_stream"),
            state(11, 1, "presenting"), event(12, "ended")]
        self.assertEqual(self.check(lines).status, evidence.FAILED)

    def test_a_second_ended_event_fails(self):
        lines = self.session() + [event(30, "ended", 1000)]
        outcome = self.check(lines)
        self.assertEqual(outcome.status, evidence.FAILED)
        self.assertIn("ended fires twice with no seek or load between",
                      outcome.message)

    def test_ended_again_after_a_seek_passes(self):
        lines = self.session() + [
            seek(20, 2, 0), event(21, "seeking", 0), state(22, 2, "ready"),
            event(23, "seeked", 0), state(24, 2, "end_of_stream"),
            event(25, "ended", 1000)]
        self.assertEqual(self.check(lines).status, evidence.PASSED)

    def test_a_frame_presented_after_ended_fails(self):
        lines = self.session() + [presented(40, 1, 1)]
        outcome = self.check(lines)
        self.assertEqual(outcome.status, evidence.FAILED)
        self.assertIn("is presented after the stream ended", outcome.message)

    def test_a_frame_after_the_end_of_stream_state_fails_before_ended(self):
        lines = [state(3, 1, "ready"), state(10, 1, "end_of_stream"),
                 presented(11, 1, 5), event(12, "ended")]
        self.assertEqual(self.check(lines).status, evidence.FAILED)

    def test_a_frame_of_the_next_generation_after_ended_passes(self):
        lines = self.session() + [
            seek(20, 2, 0), event(21, "seeking", 0), state(22, 2, "ready"),
            presented(23, 2, 0), event(24, "seeked", 0)]
        self.assertEqual(
            self.check(lines, ends=False).status, evidence.PASSED)

    def test_seeking_must_be_followed_by_seeked(self):
        lines = [state(3, 1, "ready"), event(4, "seeking", 100),
                 event(10, "ended")]
        outcome = self.check(lines)
        self.assertEqual(outcome.status, evidence.FAILED)
        self.assertIn("never followed by seeked", outcome.message)

    def test_seeked_without_seeking_fails(self):
        lines = [state(3, 1, "ready"), event(4, "seeked", 100),
                 event(10, "ended")]
        outcome = self.check(lines)
        self.assertEqual(outcome.status, evidence.FAILED)
        self.assertIn("seeked has no seeking before it", outcome.message)

    def test_a_seek_that_a_later_seek_replaced_needs_no_seeked(self):
        lines = [state(3, 1, "ready"), event(4, "seeking", 100),
                 event(5, "seeking", 200), event(6, "seeked", 200),
                 event(10, "ended")]
        self.assertEqual(self.check(lines).status, evidence.PASSED)

    def test_a_log_without_ended_fails_when_the_run_ends(self):
        lines = [state(3, 1, "ready"), event(4, "canplay")]
        outcome = self.check(lines)
        self.assertEqual(outcome.status, evidence.FAILED)
        self.assertIn("never reaches ended", outcome.message)

    def test_a_log_without_ended_passes_when_the_run_does_not_end(self):
        lines = [state(3, 1, "ready"), event(4, "canplay")]
        self.assertEqual(self.check(lines, ends=False).status, evidence.PASSED)

    def test_a_port_only_log_ends_with_the_state(self):
        lines = [state(3, 1, "ready"), state(4, 1, "presenting"),
                 state(10, 1, "end_of_stream")]
        self.assertEqual(self.check(lines).status, evidence.PASSED)

    def test_a_track_level_end_alone_is_not_the_end_of_a_port_only_log(self):
        lines = [state(3, 1, "ready"), state(4, 1, "presenting"),
                 state(10, 1, "end_of_stream", track=1)]
        self.assertEqual(self.check(lines).status, evidence.FAILED)

    def test_ended_must_come_from_the_element_when_the_log_has_events(self):
        lines = [event(1, "canplay"), state(3, 1, "ready"),
                 state(10, 1, "end_of_stream")]
        self.assertEqual(self.check(lines).status, evidence.FAILED)

    def test_an_element_only_log_is_read(self):
        lines = [event(1, "play"), event(2, "playing"), event(3, "ended")]
        self.assertEqual(self.check(lines).status, evidence.PASSED)

    def test_every_problem_is_counted_in_the_message(self):
        lines = [state(3, 1, "presenting"), state(4, 1, "starved")]
        outcome = self.check(lines)
        self.assertEqual(outcome.status, evidence.FAILED)
        self.assertIn("(and 2 more)", outcome.message)

    def test_states_are_read_in_time_order(self):
        lines = [state(6, 1, "presenting"), state(3, 1, "ready"),
                 state(10, 1, "end_of_stream"), event(11, "ended")]
        self.assertEqual(self.check(lines).status, evidence.PASSED)

    def test_a_log_without_states_or_events_is_not_evaluated(self):
        outcome = self.check([presented(3, 1, 0)])
        self.assertEqual(outcome.status, evidence.NOT_EVALUATED)

    def test_the_golden_log_is_read_without_error(self):
        log = evidence.read_log(GOLDEN.read_text(encoding="utf-8"))
        for rule in (
                rules_element.state_and_event_grammar,
                rules_element.waiting_events,
                rules_element.current_time_never_decreases,
                rules_element.clock_rate):
            self.assertIn(
                rule(log, expectation()).status,
                (evidence.PASSED, evidence.FAILED, evidence.NOT_EVALUATED))


class WaitingEventsTest(unittest.TestCase):
    def check(self, lines, **fields):
        return rules_element.waiting_events(
            read(attached(), *lines), expectation(video=False, **fields))

    def test_no_waiting_event_passes_by_default(self):
        outcome = self.check([event(2, "playing"), event(3, "ended")])
        self.assertEqual(outcome.status, evidence.PASSED)

    def test_a_waiting_event_fails_by_default_and_is_named(self):
        outcome = self.check([event(2, "playing"), event(3, "waiting")])
        self.assertEqual(outcome.status, evidence.FAILED)
        self.assertIn("1 waiting events occurred and 0 may", outcome.message)
        self.assertEqual(outcome.lines, (4,))

    def test_the_allowance_is_inclusive(self):
        lines = [event(2, "playing"), event(3, "waiting"),
                 event(4, "waiting")]
        self.assertEqual(
            self.check(lines, allow={"waiting_events": 2}).status,
            evidence.PASSED)
        self.assertEqual(
            self.check(lines, allow={"waiting_events": 1}).status,
            evidence.FAILED)

    def test_play_before_canplay_passes_with_none_allowed(self):
        lines = [event(2, "play"), event(3, "waiting"),
                 event(4, "loadeddata"), event(5, "canplay"),
                 event(6, "playing")]
        outcome = self.check(lines)
        self.assertEqual(outcome.status, evidence.PASSED)
        self.assertIn("1 start waits and 0 seek waits skipped",
                      outcome.message)

    def test_a_seek_while_playing_passes_with_none_allowed(self):
        lines = [event(2, "playing"), event(3, "seeking"),
                 event(4, "waiting"), event(5, "seeked"),
                 event(6, "playing")]
        outcome = self.check(lines)
        self.assertEqual(outcome.status, evidence.PASSED)
        self.assertIn("0 start waits and 1 seek waits skipped",
                      outcome.message)

    def test_a_waiting_after_playing_with_no_seek_fails(self):
        lines = [event(2, "play"), event(3, "playing"), event(4, "waiting")]
        outcome = self.check(lines)
        self.assertEqual(outcome.status, evidence.FAILED)
        self.assertEqual(outcome.lines, (5,))

    def test_a_waiting_after_seeked_and_playing_fails(self):
        lines = [event(2, "playing"), event(3, "seeking"),
                 event(4, "waiting"), event(5, "seeked"),
                 event(6, "playing"), event(7, "waiting")]
        outcome = self.check(lines)
        self.assertEqual(outcome.status, evidence.FAILED)
        self.assertEqual(outcome.lines, (8,))
        self.assertIn("1 waiting events occurred and 0 may", outcome.message)
        self.assertIn("1 seek waits skipped", outcome.message)

    def test_a_waiting_after_a_new_load_is_a_start_wait(self):
        lines = [event(2, "playing"), event(3, "emptied"),
                 event(4, "waiting")]
        self.assertEqual(self.check(lines).status, evidence.PASSED)

    def test_a_pause_does_not_make_a_wait_count(self):
        lines = [event(2, "playing"), event(3, "pause"), event(4, "waiting")]
        self.assertEqual(self.check(lines).status, evidence.FAILED)

    def test_events_are_read_in_time_order(self):
        lines = [event(4, "waiting"), event(2, "play")]
        self.assertEqual(self.check(lines).status, evidence.PASSED)

    def test_other_events_are_not_counted(self):
        lines = [event(2, "stalled"), event(3, "seeking"), event(4, "seeked")]
        self.assertEqual(self.check(lines).status, evidence.PASSED)

    def test_a_log_without_element_events_is_not_evaluated(self):
        outcome = self.check([presented(2, 1, 0)])
        self.assertEqual(outcome.status, evidence.NOT_EVALUATED)


class CurrentTimeTest(unittest.TestCase):
    def check(self, lines):
        return rules_element.current_time_never_decreases(
            read(attached(), *lines), expectation(video=False))

    def test_a_rising_current_time_passes(self):
        lines = [event(2, "playing", 0), event(3, "timeupdate", 250),
                 event(4, "timeupdate", 250), event(5, "ended", 500)]
        self.assertEqual(self.check(lines).status, evidence.PASSED)

    def test_a_decrease_fails_and_names_both_events(self):
        lines = [event(2, "playing", 0), event(3, "timeupdate", 250),
                 event(4, "timeupdate", 200)]
        outcome = self.check(lines)
        self.assertEqual(outcome.status, evidence.FAILED)
        self.assertIn("currentTime went back from 250 us to 200 us",
                      outcome.message)
        self.assertEqual(outcome.lines, (4, 5))

    def test_a_backward_seek_between_two_seek_records_passes(self):
        lines = [event(2, "timeupdate", 5000), seek(3, 2, 1000),
                 event(4, "seeking", 1000), event(5, "timeupdate", 1000),
                 event(6, "timeupdate", 1200)]
        self.assertEqual(self.check(lines).status, evidence.PASSED)

    def test_a_decrease_after_a_seek_still_fails(self):
        lines = [seek(3, 2, 1000), event(4, "seeking", 1000),
                 event(5, "timeupdate", 1500), event(6, "timeupdate", 1200)]
        self.assertEqual(self.check(lines).status, evidence.FAILED)

    def test_a_seeking_event_that_precedes_its_seek_record_passes(self):
        lines = [event(2, "timeupdate", 5000), event(3, "seeking", 1000),
                 seek(4, 2, 1000), event(5, "timeupdate", 1000)]
        self.assertEqual(self.check(lines).status, evidence.PASSED)

    def test_a_fast_seek_may_land_before_the_position_it_announced(self):
        lines = [event(2, "timeupdate", 5000),
                 seek(3, 2, 3_139_053, "fast", 3_000_000),
                 event(4, "seeking", 3_139_053),
                 event(5, "timeupdate", 3_000_000),
                 event(6, "seeked", 3_000_000),
                 event(7, "timeupdate", 3_250_000)]
        self.assertEqual(self.check(lines).status, evidence.PASSED)

    def test_an_event_fired_at_the_target_while_a_fast_seek_waited_passes(self):
        lines = [event(2, "timeupdate", 5000),
                 event(3, "seeking", 3_139_053),
                 seek(4, 2, 3_139_053, "fast", 3_000_000),
                 event(5, "progress", 3_139_053),
                 event(6, "timeupdate", 3_000_000),
                 event(7, "seeked", 3_000_000)]
        self.assertEqual(self.check(lines).status, evidence.PASSED)

    def test_progress_at_a_coalesced_seek_target_may_precede_the_snap(self):
        for resolved in (3_000_000, 2_999_999):
            with self.subTest(resolved=resolved):
                lines = [event(2, "seeking", 1_139_053),
                         seek(3, 2, 1_139_053, "fast", 1_000_000),
                         seek(4, 3, 3_139_053, "fast", 3_000_000),
                         event(5, "progress", 3_139_053),
                         event(6, "timeupdate", resolved)]
                expected = evidence.PASSED if resolved == 3_000_000 else evidence.FAILED
                self.assertEqual(self.check(lines).status, expected)

    def test_an_event_at_the_target_after_the_resolved_position_fails(self):
        lines = [event(3, "seeking", 3_139_053),
                 seek(4, 2, 3_139_053, "fast", 3_000_000),
                 event(5, "timeupdate", 3_000_000),
                 event(6, "progress", 3_139_053),
                 event(7, "timeupdate", 3_000_000)]
        self.assertEqual(self.check(lines).status, evidence.FAILED)

    def test_a_decrease_after_seeked_at_the_target_fails(self):
        lines = [event(3, "seeking", 3_139_053),
                 seek(4, 2, 3_139_053, "fast", 3_000_000),
                 event(5, "seeked", 3_139_053),
                 event(6, "timeupdate", 3_000_000)]
        self.assertEqual(self.check(lines).status, evidence.FAILED)

    def test_a_target_event_does_not_excuse_a_resolution_before_the_key_frame(self):
        lines = [event(3, "seeking", 3_139_053),
                 seek(4, 2, 3_139_053, "fast", 3_000_000),
                 event(5, "progress", 3_139_053),
                 event(6, "timeupdate", 2_900_000)]
        self.assertEqual(self.check(lines).status, evidence.FAILED)

    def test_a_fast_seek_does_not_excuse_a_later_decrease(self):
        lines = [seek(3, 2, 3_139_053, "fast", 3_000_000),
                 event(4, "seeking", 3_139_053),
                 event(5, "timeupdate", 3_000_000),
                 event(6, "timeupdate", 3_250_000),
                 event(7, "timeupdate", 3_100_000)]
        self.assertEqual(self.check(lines).status, evidence.FAILED)

    def test_fast_seek_may_not_move_time_before_the_resolved_position(self):
        for seeking_first in (False, True):
            with self.subTest(seeking_first=seeking_first):
                lines = [
                    seek(3 + seeking_first, 2, 3_139_053, "fast", 3_000_000),
                    event(4 - seeking_first, "seeking", 3_139_053),
                    event(5, "seeked", 2_900_000),
                ]
                self.assertEqual(self.check(lines).status, evidence.FAILED)

    def test_an_accurate_seek_does_not_excuse_a_decrease_after_seeking(self):
        lines = [seek(3, 2, 3_139_053), event(4, "seeking", 3_139_053),
                 event(5, "timeupdate", 3_000_000)]
        self.assertEqual(self.check(lines).status, evidence.FAILED)

    def test_a_new_load_starts_from_zero(self):
        lines = [event(2, "timeupdate", 5000), event(3, "emptied", 0),
                 event(4, "loadstart", 0), event(5, "timeupdate", 100)]
        self.assertEqual(self.check(lines).status, evidence.PASSED)

    def test_events_are_read_in_time_order(self):
        lines = [event(4, "timeupdate", 300), event(2, "timeupdate", 100),
                 event(3, "timeupdate", 200)]
        self.assertEqual(self.check(lines).status, evidence.PASSED)

    def test_every_decrease_is_counted(self):
        lines = [event(2, "timeupdate", 300), event(3, "timeupdate", 200),
                 event(4, "timeupdate", 100)]
        outcome = self.check(lines)
        self.assertEqual(outcome.status, evidence.FAILED)
        self.assertIn("(and 1 more)", outcome.message)

    def test_a_log_without_element_events_is_not_evaluated(self):
        outcome = self.check([seek(2, 2, 1000)])
        self.assertEqual(outcome.status, evidence.NOT_EVALUATED)


def running(drift_ppm=0, rate=1_000_000, seconds=10, ticket=1, start=SECOND,
            clock_start=0):
    scale = rate / 1_000_000 * (1 + drift_ppm / 1_000_000)
    lines = [clock_record(start, ticket, clock_start, rate)]
    for number in range(1, seconds * 30 + 1):
        elapsed = number * FRAME_US * 1000
        lines.append(presented(
            start + elapsed, ticket, number,
            clock=clock_start + round(elapsed * scale / 1000)))
    return lines


class ClockRateTest(unittest.TestCase):
    def check(self, lines, **fields):
        return rules_element.clock_rate(
            read(attached(), *lines), expectation(video=False, **fields))

    def test_a_clock_at_the_right_rate_passes(self):
        outcome = self.check(running())
        self.assertEqual(outcome.status, evidence.PASSED)
        self.assertIn("1 stretches of presenting measured", outcome.message)

    def test_a_thousand_ppm_of_drift_passes_the_default_tolerance(self):
        for drift in (1000, -1000):
            self.assertEqual(
                self.check(running(drift_ppm=drift)).status, evidence.PASSED)

    def test_five_thousand_ppm_of_drift_fails_the_default_tolerance(self):
        for drift in (5000, -5000):
            outcome = self.check(running(drift_ppm=drift))
            self.assertEqual(outcome.status, evidence.FAILED)
            self.assertIn(f"{drift} ppm off with 2000 ppm allowed",
                          outcome.message)

    def test_the_tolerance_comes_from_the_expectation(self):
        lines = running(drift_ppm=5000)
        self.assertEqual(
            self.check(lines, allow={"clock_rate_ppm": 6000}).status,
            evidence.PASSED)
        self.assertEqual(
            self.check(running(drift_ppm=1000),
                       allow={"clock_rate_ppm": 500}).status,
            evidence.FAILED)

    def test_the_rate_of_the_last_clock_record_is_the_reference(self):
        self.assertEqual(
            self.check(running(rate=2_000_000)).status, evidence.PASSED)
        self.assertEqual(
            self.check(running(rate=500_000)).status, evidence.PASSED)
        slow = running(rate=1_000_000)
        slow[0] = clock_record(SECOND, 1, 0, 2_000_000)
        self.assertEqual(self.check(slow).status, evidence.FAILED)

    def test_a_fixed_rate_run_must_measure_the_requested_rate(self):
        for rate in (500_000, 2_000_000):
            with self.subTest(rate=rate):
                self.assertEqual(self.check(
                    running(rate=rate), clock_rate_millionths=rate
                ).status, evidence.PASSED)
                outcome = self.check(running(), clock_rate_millionths=rate)
                self.assertEqual(outcome.status, evidence.FAILED)
                self.assertIn(f"requires {rate}", outcome.message)

    def test_a_fixed_rate_run_must_still_have_a_measurable_stretch(self):
        outcome = self.check(
            [clock_record(SECOND, 1, 0, 500_000)], clock_rate_millionths=500_000)
        self.assertEqual(outcome.status, evidence.NOT_EVALUATED)

    def test_a_held_clock_is_not_measured(self):
        lines = [clock_record(SECOND, 1, 0, 0)] + [
            presented(SECOND + number * 100 * MS, 1, number, clock=0)
            for number in range(1, 40)]
        outcome = self.check(lines)
        self.assertEqual(outcome.status, evidence.NOT_EVALUATED)

    def test_a_pause_splits_the_run_and_the_held_part_is_skipped(self):
        first = running(seconds=3)
        pause = clock_record(5 * SECOND, 1, 3_000_000, 0)
        held = [presented(5 * SECOND + number * 100 * MS, 1, 100 + number,
                          clock=3_000_000) for number in range(1, 30)]
        resume = running(seconds=3, start=9 * SECOND, clock_start=3_000_000)
        outcome = self.check(first + [pause] + held + resume)
        self.assertEqual(outcome.status, evidence.PASSED)
        self.assertIn("2 stretches of presenting measured", outcome.message)

    def test_a_jump_recorded_by_a_clock_record_starts_a_new_stretch(self):
        first = running(seconds=3)
        second = running(seconds=3, start=5 * SECOND, clock_start=900_000_000)
        outcome = self.check(first + second)
        self.assertEqual(outcome.status, evidence.PASSED)
        self.assertIn("2 stretches of presenting measured", outcome.message)

    def test_a_jump_that_no_record_explains_fails(self):
        lines = running(seconds=3)
        lines += [presented(5 * SECOND + number * 33 * MS, 1, 200 + number,
                            clock=500_000_000 + number * 33_000)
                  for number in range(30)]
        self.assertEqual(self.check(lines).status, evidence.FAILED)

    def test_stretches_of_each_ticket_are_measured_on_their_own(self):
        lines = running(seconds=3) + running(
            seconds=3, ticket=2, start=6 * SECOND, clock_start=5_000_000)
        outcome = self.check(lines)
        self.assertEqual(outcome.status, evidence.PASSED)
        self.assertIn("2 stretches", outcome.message)

    def test_a_drift_in_the_second_ticket_is_named(self):
        lines = running(seconds=3) + running(
            seconds=3, ticket=2, start=6 * SECOND, drift_ppm=9000)
        outcome = self.check(lines)
        self.assertEqual(outcome.status, evidence.FAILED)
        self.assertIn("ticket 2:", outcome.message)

    def test_player_state_records_with_a_clock_are_measured(self):
        lines = [clock_record(SECOND, 1, 0)]
        lines += [state(SECOND + number * SECOND, 1, "presenting",
                        clock=number * 1_000_000 * 2) for number in range(1, 6)]
        self.assertEqual(self.check(lines).status, evidence.FAILED)

    def test_noise_in_the_record_times_averages_out(self):
        lines = [clock_record(SECOND, 1, 0)]
        for number in range(1, 301):
            jitter = (number * 7919 % 2001 - 1000) * 1000
            elapsed = number * FRAME_US * 1000
            lines.append(presented(
                SECOND + elapsed + jitter, 1, number, clock=elapsed // 1000))
        self.assertEqual(self.check(lines).status, evidence.PASSED)

    def test_a_stretch_shorter_than_a_second_is_not_measured(self):
        outcome = self.check(running(seconds=0)[:1] + [
            presented(SECOND + 100 * MS, 1, 1, clock=100_000),
            presented(SECOND + 200 * MS, 1, 2, clock=200_000)])
        self.assertEqual(outcome.status, evidence.NOT_EVALUATED)

    def test_frames_without_a_clock_are_not_measured(self):
        lines = [clock_record(SECOND, 1, 0)] + [
            presented(SECOND + number * SECOND, 1, number)
            for number in range(1, 5)]
        self.assertEqual(self.check(lines).status, evidence.NOT_EVALUATED)

    def test_a_log_without_clock_records_is_not_evaluated(self):
        lines = [presented(SECOND + number * 100 * MS, 1, number,
                           clock=number * 100_000) for number in range(40)]
        outcome = self.check(lines)
        self.assertEqual(outcome.status, evidence.NOT_EVALUATED)
        self.assertIn("no clock record", outcome.message)


if __name__ == "__main__":
    unittest.main()
