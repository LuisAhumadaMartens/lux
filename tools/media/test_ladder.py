import unittest
from fractions import Fraction

import ladder


def master(width=3840, height=2160, fps=Fraction(120), colour_range="pq", **extra):
    return ladder.Master("m.mov", width, height, fps, 30.0, colour_range, **extra)


def videos(renditions):
    return [item for item in renditions if item.kind == "video"]


class LadderTest(unittest.TestCase):
    def test_full_ladder_covers_codecs_ranges_and_rates(self):
        renditions, dropped, _ = ladder.plan([master()], budget_bytes=10**10)
        self.assertEqual(dropped, [])
        self.assertEqual({(v.codec, v.range, v.tier) for v in videos(renditions)},
                         {(codec, target, tier) for codec in ("hevc", "av1")
                          for target in ("sdr", "pq", "hlg") for tier in (60, 120)})
        heights = [v.height for v in videos(renditions)
                   if (v.codec, v.range, v.tier) == ("hevc", "pq", 60)]
        self.assertEqual(heights, [2160, 1440, 1080, 720, 540, 360])
        self.assertEqual(len({v.name for v in videos(renditions)}), len(videos(renditions)))

    def test_default_budget_drops_the_least_useful_first(self):
        renditions, dropped, total = ladder.plan([master()])
        self.assertLessEqual(total, ladder.DEFAULT_BUDGET_BYTES)
        self.assertEqual(dropped[0], "av1-sdr-120")
        kept = {(v.codec, v.range, v.tier) for v in videos(renditions)}
        for required in (("hevc", "sdr", 60), ("hevc", "pq", 60), ("av1", "sdr", 60),
                         ("hevc", "hlg", 120)):
            self.assertIn(required, kept)

    def test_has_a_near_lossless_reference_and_progressive_files(self):
        renditions, _, _ = ladder.plan([master()])
        files = [item for item in renditions if item.kind in ("progressive", "reference")]
        self.assertEqual([item.name for item in files],
                         ["1080p60-h264-sdr", "1080p60-hevc-pq", "reference-2160p60-pq"])
        self.assertEqual(files[-1].kbps, ladder.REFERENCE_KBPS)

    def test_frame_rates_divide_the_source_rate(self):
        renditions, _, _ = ladder.plan([master(fps=Fraction(120000, 1001))], budget_bytes=10**10)
        self.assertEqual({item.fps for item in videos(renditions)},
                         {Fraction(60000, 1001), Fraction(120000, 1001)})

    def test_a_second_master_supplies_240_fps(self):
        masters = [master(colour_range="hlg", dolby_vision=True),
                   master(1920, 1080, Fraction(240), "hlg", dolby_vision=True)]
        renditions, _, _ = ladder.plan(masters, budget_bytes=10**10)
        fast = [item for item in videos(renditions) if item.tier == 240]
        self.assertEqual([(item.name, item.fps, item.master) for item in fast],
                         [("hevc-hlg-1080p240", Fraction(240), 1)])

    def test_dolby_vision_rides_on_hevc_hlg_only(self):
        renditions, _, _ = ladder.plan([master(colour_range="hlg", dolby_vision=True)],
                                       budget_bytes=10**10)
        carried = {(item.codec, item.range) for item in renditions if item.dolby_vision}
        self.assertEqual(carried, {("hevc", "hlg")})

    def test_sdr_sources_get_no_hdr_renditions(self):
        renditions, _, _ = ladder.plan([master(1920, 1080, Fraction(30), "sdr", audio=True)])
        self.assertEqual({item.range for item in videos(renditions)}, {"sdr"})
        self.assertEqual({item.tier for item in videos(renditions)}, {60})
        self.assertEqual({item.fps for item in videos(renditions)}, {Fraction(30)})
        self.assertEqual(max(item.height for item in videos(renditions)), 1080)
        self.assertEqual([item.name for item in renditions if item.kind == "audio"], ["aac"])

    def test_portrait_sources_scale_by_their_short_side(self):
        renditions, _, _ = ladder.plan([master(2160, 3840, Fraction(60), "sdr")])
        first = videos(renditions)[0]
        self.assertEqual((first.width, first.height), (2160, 3840))

    def test_refuses_an_impossible_budget_and_mixed_ranges(self):
        with self.assertRaisesRegex(ValueError, "over the budget"):
            ladder.plan([master()], budget_bytes=1000)
        with self.assertRaisesRegex(ValueError, "same dynamic range"):
            ladder.plan([master(), master(colour_range="hlg")])
        with self.assertRaisesRegex(ValueError, "at least one master"):
            ladder.plan([])


if __name__ == "__main__":
    unittest.main()
