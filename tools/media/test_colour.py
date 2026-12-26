import unittest

import colour


class ColourTest(unittest.TestCase):
    def test_pq_reference_points(self):
        self.assertAlmostEqual(colour.pq_encode(203), 0.5807, places=4)
        self.assertAlmostEqual(colour.pq_encode(10000), 1.0)
        self.assertAlmostEqual(colour.pq_decode(colour.pq_encode(48)), 48)

    def test_hlg_round_trip(self):
        for scene in (0.0, 0.02, 1 / 12, 0.5, 1.0):
            self.assertAlmostEqual(colour.hlg_decode(colour.hlg_encode(scene)), scene, places=6)

    def test_hlg_reference_white_is_203_nits_in_pq(self):
        converted = colour.convert([0.75] * 3, "hlg", "pq")
        for channel in converted:
            self.assertAlmostEqual(channel, colour.pq_encode(203), places=3)

    def test_pq_to_hlg_inverts_hlg_to_pq(self):
        signal = (0.6, 0.4, 0.2)
        back = colour.convert(colour.convert(signal, "hlg", "pq"), "pq", "hlg")
        for actual, expected in zip(back, signal):
            self.assertAlmostEqual(actual, expected, places=5)

    def test_sdr_keeps_black_white_and_order(self):
        levels = [colour.convert([colour.pq_encode(nits)] * 3, "pq", "sdr")[1]
                  for nits in (0, 20, 100, 203, 500, 1000, 4000)]
        self.assertEqual(levels[0], 0.0)
        self.assertEqual(levels, sorted(levels))
        self.assertAlmostEqual(levels[-2], 1.0, places=4)
        self.assertGreater(levels[3], 0.9)
        self.assertLess(levels[-1], 1.0001)

    def test_sdr_primaries_stay_neutral_for_grey(self):
        red, green, blue = colour.convert([0.5] * 3, "hlg", "sdr")
        self.assertAlmostEqual(red, green, places=4)
        self.assertAlmostEqual(blue, green, places=4)

    def test_cube_lists_red_fastest(self):
        lines = colour.cube("hlg", "pq", size=2).splitlines()
        self.assertEqual(lines[0], "LUT_3D_SIZE 2")
        self.assertEqual(len(lines), 9)
        red = [float(value) for value in lines[2].split()]
        self.assertGreater(red[0], red[1])
        self.assertGreater(red[0], red[2])

    def test_rejects_conversions_it_does_not_have(self):
        with self.assertRaises(ValueError):
            colour.convert([0.5] * 3, "sdr", "pq")
        with self.assertRaises(ValueError):
            colour.convert([0.5] * 3, "pq", "pq")


if __name__ == "__main__":
    unittest.main()
