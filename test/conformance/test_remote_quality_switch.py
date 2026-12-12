import json
import unittest

from remote_quality_switch import HarnessError, check_sequence, evidence


class RemoteSwitchSequenceTest(unittest.TestCase):
    def verify(self, frame_times, change_at=2):
        records = [{"schema": 1, "kind": "header", "producer": "umbra"}]
        for index, pts in enumerate(frame_times):
            if index in (0, change_at):
                records.append({"kind": "rendition", "t": len(records), "track": 1, "ticket": 1,
                                "pts_us": pts, "index": int(index != 0)})
            records.append({"kind": "video_presented", "t": len(records), "track": 1,
                            "ticket": 1, "pts_us": pts})
        log = evidence.read_log("\n".join(map(json.dumps, records)) + "\n")
        check_sequence(log, fps=25, first_frame_times=(0, 10_000),
                       frames_per_segment=2, sequence=(0, 1), until_us=160_000)

    def test_checks_every_frame_from_either_known_decode_origin(self):
        for origin in (0, 10_000):
            self.verify([origin + index * 40_000 for index in range(4)])

    def test_rejects_missing_duplicate_and_early_termination(self):
        for times in ([40_000, 80_000, 120_000], [0, 80_000, 120_000],
                      [0, 40_000, 40_000, 120_000], [0, 40_000, 80_000]):
            with self.subTest(times=times), self.assertRaises(HarnessError):
                self.verify(times)

    def test_rejects_a_rendition_that_changes_one_frame_late(self):
        with self.assertRaisesRegex(HarnessError, "rendition"):
            self.verify([0, 40_000, 80_000, 120_000], change_at=3)


if __name__ == "__main__":
    unittest.main()
