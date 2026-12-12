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


class VerifyLivePlaybackTest(unittest.TestCase):
    def verify(self, audio_periods=5, video_periods=5, events=(), video_edit=None):
        period = dash_playback.LIVE_PERIOD_US
        first = 2 * period - SPAN_US
        audio = spans("audio_rendered", first, first + audio_periods * period)
        video = spans("video_presented", first, first + video_periods * period)
        if video_edit is not None:
            video_edit(video)
        playing = {"t": 2, "kind": "media_event", "event": "playing"}
        waiting = {"t": 1, "kind": "media_event", "event": "waiting"}
        return dash_playback.verify_live_playback(log_of([waiting, playing, *audio, *video, *events]))

    def test_accepts_five_boundaries_after_initial_waiting(self):
        self.assertEqual(self.verify(), 5)

    def test_requires_both_sinks_to_cross_five_boundaries(self):
        with self.assertRaisesRegex(evidence_playback.HarnessError, "both sinks crossed 4"):
            self.verify(audio_periods=4)

    def test_rejects_a_drop_at_the_boundary(self):
        with self.assertRaisesRegex(evidence_playback.HarnessError, "jumped .* across boundary"):
            self.verify(video_edit=lambda video: video.pop(1))

    def test_rejects_incomplete_sink_timing(self):
        for field in ("pts_us", "duration_us"):
            with self.subTest(field=field):
                with self.assertRaisesRegex(evidence_playback.HarnessError, "lacks a timestamp"):
                    self.verify(video_edit=lambda video: video[-1].pop(field))

    def test_rejects_a_frozen_picture(self):
        def delay_video(video):
            for record in video[1:]:
                record["t"] += dash_playback.MAX_OUTPUT_WAIT_NS + 1

        with self.assertRaisesRegex(evidence_playback.HarnessError, "video_presented stalled"):
            self.verify(video_edit=delay_video)

    def test_rejects_waiting_after_playing(self):
        with self.assertRaisesRegex(evidence_playback.HarnessError, "waiting after playing"):
            self.verify(events=[{"t": 999_000_000, "kind": "media_event", "event": "waiting"}])

    def test_rejects_port_starvation(self):
        with self.assertRaisesRegex(evidence_playback.HarnessError, "reported starved"):
            self.verify(events=[{"t": 999_000_000, "kind": "player_state", "state": "starved"}])


if __name__ == "__main__":
    unittest.main()
