import json
import pathlib
import sys
import unittest

HERE = pathlib.Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))

import dash_playback
import evidence
import evidence_playback

SPAN_US = 100_000


def log_of(records):
    lines = [{"schema": 1, "kind": "header", "producer": "umbra"}, *records]
    return evidence.read_log("\n".join(json.dumps(line) for line in lines) + "\n")


def spans(kind, first_us, end_us):
    return [
        {"t": 10_000 + pts, "kind": kind, "ticket": 1, "track": 1, "pts_us": pts,
         "duration_us": SPAN_US, "clock_us": pts}
        for pts in range(first_us, end_us, SPAN_US)]


def ended(at_us):
    return {"t": 9_000_000, "kind": "media_event", "event": "ended", "current_time_us": at_us}


def playback(first_us=0, end_us=2_000_000, audio_only=False):
    records = spans("audio_rendered", first_us, end_us)
    if not audio_only:
        records += spans("video_presented", first_us, end_us)
    return records + [ended(end_us)]


class VerifyPlaybackTest(unittest.TestCase):
    def verify(self, records, start_us=0, end_us=2_000_000, audio_only=False):
        dash_playback.verify_playback(log_of(records), start_us, end_us, audio_only)

    def test_accepts_playback_covering_the_presentation(self):
        self.verify(playback())

    def test_accepts_playback_of_a_window_inside_a_published_vector(self):
        self.verify(playback(586_000_000, 594_000_000), 586_000_000, 594_000_000)

    def test_accepts_audio_only_playback_without_video_records(self):
        self.verify(playback(audio_only=True), audio_only=True)

    def test_rejects_a_missing_video_track_unless_audio_only(self):
        with self.assertRaisesRegex(evidence_playback.HarnessError, "video_presented"):
            self.verify(playback(audio_only=True))

    def test_rejects_playback_that_never_ends(self):
        with self.assertRaisesRegex(evidence_playback.HarnessError, "did not end"):
            self.verify(playback()[:-1])

    def test_rejects_playback_that_ends_elsewhere(self):
        with self.assertRaisesRegex(evidence_playback.HarnessError, "did not end"):
            self.verify(playback()[:-1] + [ended(1_000_000)])

    def test_rejects_a_stream_that_stops_early(self):
        records = spans("audio_rendered", 0, 2_000_000) + spans("video_presented", 0, 1_000_000)
        with self.assertRaisesRegex(evidence_playback.HarnessError, "video_presented covered"):
            self.verify(records + [ended(2_000_000)])

    def test_rejects_a_stream_that_starts_late(self):
        records = spans("audio_rendered", 0, 2_000_000) + spans("video_presented", 1_000_000, 2_000_000)
        with self.assertRaisesRegex(evidence_playback.HarnessError, "video_presented covered"):
            self.verify(records + [ended(2_000_000)])

    def test_rejects_a_log_that_lost_records(self):
        lost = {"t": 20_000, "kind": "lost", "count": 3}
        with self.assertRaisesRegex(evidence_playback.HarnessError, "lost records"):
            self.verify(playback() + [lost])


if __name__ == "__main__":
    unittest.main()
