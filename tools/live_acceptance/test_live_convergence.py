import unittest

from live_acceptance import CheckFailed
from live_convergence import LL_DASH_EDGE_LEAD_MS, SCENARIOS, check_convergence, settings

SECOND = 1_000_000_000


def media(time, name):
    return {"kind": "media_event", "event": name, "t": time}


def clock(time, rate):
    return {"kind": "clock", "rate_millionths": rate, "t": time}


def live(time, target_us):
    return {"kind": "live", "target_latency_us": target_us, "t": time}


def playback(scenario, rate):
    target_us = scenario.target_ms * 1000
    return [media(0, "waiting"), media(SECOND, "playing"), live(SECOND, target_us),
            clock(SECOND, 1_000_000), clock(2 * SECOND, rate),
            clock(60 * SECOND, 1_000_000), live(90 * SECOND, target_us),
            clock(100 * SECOND, 0)]


def frames(join_ns, final_ns, drift_ns=0):
    samples = []
    for second in range(1, 100):
        latency = join_ns if second < 30 else final_ns
        if second >= 95:
            latency += drift_ns
        samples.append({"presentation_ns": second * SECOND, "latency_ns": latency})
    return samples


class ConvergenceTest(unittest.TestCase):
    def setUp(self):
        self.behind = SCENARIOS["hls-behind"]
        self.records = playback(self.behind, 1_030_000)
        self.samples = frames(7 * SECOND, 6 * SECOND)

    def fails(self, records=None, samples=None, scenario=None):
        with self.assertRaises(CheckFailed) as raised:
            check_convergence(scenario or self.behind, records or self.records,
                              samples or self.samples)
        return str(raised.exception)

    def test_a_latency_that_converges_passes(self):
        result = check_convergence(self.behind, self.records, self.samples)
        self.assertEqual(result, {"join_ns": 7 * SECOND, "final_ns": 6 * SECOND,
                                  "converged_after_ns": 59 * SECOND})

    def test_a_start_too_close_to_the_edge_slows_down(self):
        ahead = SCENARIOS["hls-ahead"]
        result = check_convergence(ahead, playback(ahead, 970_000),
                                   frames(4 * SECOND, 5 * SECOND))
        self.assertEqual(result["final_ns"], 5 * SECOND)

    def test_a_stall_or_a_seek_fails(self):
        for name in ("waiting", "seeking"):
            with self.subTest(name=name):
                records = self.records + [media(30 * SECOND, name)]
                self.assertIn(name, self.fails(records=records))

    def test_playback_that_never_starts_fails(self):
        self.assertIn("playing", self.fails(records=[media(0, "waiting")]))

    def test_a_grown_target_fails(self):
        records = self.records + [live(50 * SECOND, 4_500_000)]
        self.assertIn("target", self.fails(records=records))

    def test_a_rate_outside_the_band_fails(self):
        records = playback(self.behind, 1_050_000)
        self.assertIn("band", self.fails(records=records))

    def test_a_correction_in_the_wrong_direction_fails(self):
        records = self.records[:]
        records.insert(-3, clock(30 * SECOND, 990_000))
        self.assertIn("faster", self.fails(records=records))

    def test_no_correction_fails(self):
        records = playback(self.behind, 1_000_000)
        self.assertIn("faster", self.fails(records=records))

    def test_a_rate_that_never_returns_to_normal_fails(self):
        records = [record for record in self.records if record["t"] != 60 * SECOND]
        self.assertIn("still", self.fails(records=records))

    def test_a_rate_that_returns_to_normal_too_late_fails(self):
        records = self.records[:]
        records[5] = clock(95 * SECOND, 1_000_000)
        self.assertIn("lasted only", self.fails(records=records))

    def test_a_latency_that_does_not_move_fails(self):
        samples = frames(7 * SECOND, 7 * SECOND)
        self.assertIn("towards the target", self.fails(samples=samples))

    def test_a_latency_that_moves_away_from_the_target_fails(self):
        samples = frames(6 * SECOND, 7 * SECOND)
        self.assertIn("towards the target", self.fails(samples=samples))

    def test_a_latency_that_drifts_at_normal_speed_fails(self):
        samples = frames(7 * SECOND, 6 * SECOND, drift_ns=SECOND // 2)
        self.assertIn("drifts", self.fails(samples=samples))

    def test_a_clock_measured_latency_must_settle_at_the_target(self):
        behind = SCENARIOS["ll-dash-behind"]
        records = playback(behind, 1_030_000)
        result = check_convergence(behind, records, frames(5 * SECOND, 3 * SECOND + SECOND // 5))
        self.assertEqual(result["final_ns"], 3 * SECOND + SECOND // 5)
        short = frames(3 * SECOND, SECOND + SECOND // 2)
        self.assertIn("within 500 ms of the 3000 ms target",
                      self.fails(records=records, samples=short, scenario=behind))
        late = frames(5 * SECOND, 3 * SECOND + (3 * SECOND) // 5)
        self.assertIn("within 500 ms of the 3000 ms target",
                      self.fails(records=records, samples=late, scenario=behind))

    def test_an_edge_measured_latency_has_no_absolute_check(self):
        for name in ("hls-behind", "hls-ahead"):
            with self.subTest(name=name):
                self.assertIsNone(SCENARIOS[name].tolerance_ms)
                self.assertEqual(SCENARIOS[name].edge_lead_ms, 0)

    def test_a_start_behind_an_early_edge_is_off_target_wherever_the_edge_is(self):
        segment_ms = 2000
        self.assertEqual(LL_DASH_EDGE_LEAD_MS, 1800)
        for name in ("ll-dash-behind", "ll-dash-ahead"):
            with self.subTest(name=name):
                scenario = SCENARIOS[name]
                nearest = scenario.start_ms - scenario.edge_lead_ms
                farthest = nearest + segment_ms
                if scenario.behind:
                    self.assertGreaterEqual(nearest - scenario.target_ms, 500)
                else:
                    self.assertGreaterEqual(scenario.target_ms - farthest, 500)

    def test_each_scenario_starts_off_target_with_its_own_start_setting(self):
        for name, scenario in SCENARIOS.items():
            with self.subTest(name=name):
                values = settings(scenario)
                start = values.get("hls.live.start_offset_ms",
                                   values.get("dash.live.start_delay_ms"))
                self.assertEqual(start, str(scenario.start_ms))
                self.assertNotEqual(start, values["live.target_latency_ms"])
                self.assertEqual(scenario.behind, name.endswith("-behind"))


if __name__ == "__main__":
    unittest.main()
