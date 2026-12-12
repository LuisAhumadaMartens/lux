import math
import pathlib
import tempfile
import unittest

import evidence
import rules_audio_switch as switch
from evidence_testing import HEADER, audio, event, expectation, rendition


def capture(signatures):
    initial_silence = bytes(switch.DEVICE_FRAMES * switch.FRAME.size)
    output = bytearray(initial_silence)
    for frequencies, windows in signatures:
        for frame in range(windows * switch.WINDOW_FRAMES):
            output.extend(switch.FRAME.pack(*(
                0.1 * math.sin(math.tau * hz * frame / switch.SAMPLE_RATE)
                for hz in frequencies)))
    output.extend(bytes(-len(output) % len(initial_silence)))
    return output


class ManualAudioSwitchTest(unittest.TestCase):
    initial = (1000, 2000)
    selected = (1500, 2500)

    def evaluate(self, signatures, *, limit=200_000, splice_index=1, splice_ticket=1):
        expected = expectation(require=["C16"], audio_switch={
            "position_us": 100_000, "rendition": 1, "max_latency_us": limit,
            "initial_hz": list(self.initial), "selected_hz": list(self.selected)})
        records = [HEADER]
        for index in range(50):
            pts = index * 10_000
            time = (10_000 + pts) * 1000
            if index == 10:
                records.append(event(time - 1, "timeupdate", pts))
            if index == 20:
                records.append(rendition(time - 1, splice_ticket, splice_index, pts, track=2))
            records.append(audio(time, 1, pts=pts))
        log = evidence.read_log("\n".join(records))
        with tempfile.TemporaryDirectory() as temporary:
            path = pathlib.Path(temporary) / "audio.f32le"
            path.write_bytes(capture(signatures))
            return switch.manual_audio_switch_latency(log, expected, capture=path)

    def test_audible_switch_with_matching_splice(self):
        outcome = self.evaluate([(self.initial, 20), (self.selected, 30)])
        self.assertEqual(outcome.status, evidence.PASSED)
        self.assertIn("141335 us", outcome.message)

    def test_old_pcm_fails_despite_matching_rendition_record(self):
        outcome = self.evaluate([(self.initial, 50)])
        self.assertEqual(outcome.status, evidence.FAILED)
        self.assertIn("never audible at the sink", outcome.message)

    def test_the_signature_requires_both_channels(self):
        outcome = self.evaluate([(self.initial, 20), ((1500, 2000), 30)])
        self.assertIn("never audible at the sink", outcome.message)

    def test_delayed_switch_exceeds_deadline(self):
        outcome = self.evaluate([(self.initial, 20), (self.selected, 30)], limit=100_000)
        self.assertEqual(outcome.status, evidence.FAILED)
        self.assertIn("limit 100000 us", outcome.message)

    def test_silence_at_splice_fails_despite_continuous_logged_spans(self):
        outcome = self.evaluate([(self.initial, 20), ((0, 0), 3), (self.selected, 27)])
        self.assertEqual(outcome.status, evidence.FAILED)
        self.assertIn("consecutive silent PCM frames", outcome.message)

    def test_silence_after_confirmation_fails(self):
        outcome = self.evaluate([(self.initial, 20), (self.selected, 3), ((0, 0), 27)])
        self.assertEqual(outcome.status, evidence.FAILED)
        self.assertIn("consecutive silent PCM frames", outcome.message)

    def test_tone_from_start_cannot_count_as_a_switch(self):
        outcome = self.evaluate([(self.selected, 50)])
        self.assertIn("initial language was never audible", outcome.message)

    def test_switch_back_to_old_pcm_fails(self):
        outcome = self.evaluate([(self.initial, 20), (self.selected, 20), (self.initial, 10)])
        self.assertIn("initial language returned", outcome.message)

    def test_splice_from_another_ticket_fails(self):
        outcome = self.evaluate([(self.initial, 20), (self.selected, 30)], splice_ticket=2)
        self.assertIn("no matching audio rendition splice", outcome.message)

    def test_a_different_rendition_cannot_supply_the_splice(self):
        outcome = self.evaluate([(self.initial, 20), (self.selected, 30)], splice_index=0)
        self.assertIn("no matching audio rendition splice", outcome.message)

    def test_short_capture_cannot_be_correlated(self):
        outcome = self.evaluate([(self.initial, 20), (self.selected, 10)])
        self.assertIn("does not align", outcome.message)
