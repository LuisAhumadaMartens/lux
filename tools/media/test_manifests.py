import dataclasses
import unittest
import xml.etree.ElementTree as ElementTree
from fractions import Fraction

import manifests


PLAYLIST = """#EXTM3U
#EXT-X-MAP:URI="init.mp4"
#EXTINF:2.002000,
seg_00000.m4s
#EXTINF:2.002000,
seg_00001.m4s
#EXTINF:0.500500,
seg_00002.m4s
#EXT-X-ENDLIST
"""


def box(kind, *payload):
    body = b"".join(payload)
    return (len(body) + 8).to_bytes(4, "big") + kind + body


def init(entry):
    description = box(b"stsd", bytes(4), (1).to_bytes(4, "big"), entry)
    tree = box(b"stbl", description)
    for kind in (b"minf", b"mdia", b"trak", b"moov"):
        tree = box(kind, tree)
    return box(b"ftyp", b"iso6") + tree


def visual(kind, *configs):
    return box(kind, bytes(78), *configs)


HEVC = bytes([1, 0x02, 0x20, 0, 0, 0, 0x90, 0, 0, 0, 0, 0, 153])
AV1 = bytes([0x81, 0x0C, 0x40, 0])
DOLBY = bytes([1, 0, 16, 0x35, 0x40])


def track(name="hevc-pq-2160p60", kind="video", colour_range="pq", dolby_vision="", codec="hevc"):
    return manifests.Track(
        name=name, kind=kind, codec="aac" if kind == "audio" else codec,
        range="" if kind == "audio" else colour_range, width=3840, height=2160,
        fps=Fraction(60000, 1001), codecs="mp4a.40.2" if kind == "audio" else "hvc1.2.4.L153.90",
        dolby_vision=dolby_vision, playlist=manifests.parse_playlist(PLAYLIST),
        sizes=(2002000, 4004000, 250000))


class CodecStringTest(unittest.TestCase):
    def test_hevc(self):
        self.assertEqual(manifests.codec_strings(init(visual(b"hvc1", box(b"hvcC", HEVC)))),
                         ("hvc1.2.4.L153.90", ""))

    def test_dolby_vision_is_supplemental(self):
        entry = visual(b"hvc1", box(b"hvcC", HEVC), box(b"dvvC", DOLBY))
        self.assertEqual(manifests.codec_strings(init(entry))[1], "dvh1.08.06")

    def test_av1_avc_and_aac(self):
        self.assertEqual(manifests.codec_strings(init(visual(b"av01", box(b"av1C", AV1))))[0],
                         "av01.0.12M.10")
        avc = visual(b"avc1", box(b"avcC", bytes([1, 0x64, 0, 0x2A])))
        self.assertEqual(manifests.codec_strings(init(avc))[0], "avc1.64002A")
        self.assertEqual(manifests.codec_strings(init(box(b"mp4a", bytes(28))))[0], "mp4a.40.2")

    def test_rejects_unknown_or_truncated_input(self):
        with self.assertRaises(ValueError):
            manifests.codec_strings(init(visual(b"vp09")))
        with self.assertRaises(ValueError):
            manifests.codec_strings((100).to_bytes(4, "big") + b"moov")


class ManifestTest(unittest.TestCase):
    def test_playlist(self):
        playlist = manifests.parse_playlist(PLAYLIST)
        self.assertEqual(playlist.init, "init.mp4")
        self.assertEqual(len(playlist.segments), 3)
        with self.assertRaises(ValueError):
            manifests.parse_playlist(PLAYLIST.replace("#EXT-X-ENDLIST", ""))
        with self.assertRaises(ValueError):
            manifests.parse_playlist(PLAYLIST.replace("#EXTINF:0.500500,\n", ""))

    def test_timeline_does_not_drift(self):
        self.assertEqual(manifests.timeline((2.002, 2.002, 0.5005), 90000),
                         [[180180, 1], [45045, 0]])
        lengths = manifests.timeline([1 / 3] * 30, 90000)
        self.assertEqual(sum(length * (repeat + 1) for length, repeat in lengths), 900000)

    def test_hls_master(self):
        text = manifests.hls_master(
            [track(colour_range="hlg", dolby_vision="dvh1.08.06")],
            [track("aac", "audio")])
        self.assertIn('URI="audio/aac/index.m3u8"', text)
        self.assertIn("VIDEO-RANGE=HLG", text)
        self.assertIn('CODECS="hvc1.2.4.L153.90,mp4a.40.2"', text)
        self.assertIn('SUPPLEMENTAL-CODECS="dvh1.08.06/db4h"', text)
        self.assertIn("FRAME-RATE=59.940", text)
        self.assertIn("BANDWIDTH=32000000,", text)
        self.assertTrue(text.endswith("video/hevc-pq-2160p60/index.m3u8\n"))
        self.assertNotIn("AUDIO=", manifests.hls_master([track()], []))

    def test_dash_manifest(self):
        text = manifests.dash_mpd(
            [track(), track("av1-sdr-2160p60", colour_range="sdr", codec="av1")],
            [track("aac", "audio")])
        names = {"d": "urn:mpeg:dash:schema:mpd:2011"}
        root = ElementTree.fromstring(text)
        sets = root.findall("d:Period/d:AdaptationSet", names)
        self.assertEqual([item.get("id") for item in sets], ["1", "2", "3"])
        self.assertEqual([item.get("contentType") for item in sets], ["video", "video", "audio"])
        self.assertNotIn("EssentialProperty", text)
        transfer = [item.get("value") for item in sets[0].findall("d:SupplementalProperty", names)]
        self.assertEqual(transfer, ["9", "16", "9"])
        representation = sets[0].find("d:Representation", names)
        self.assertEqual(representation.get("frameRate"), "60000/1001")
        template = representation.find("d:SegmentTemplate", names)
        self.assertEqual(template.get("media"), "video/hevc-pq-2160p60/seg_$Number%05d$.m4s")
        self.assertEqual(root.get("mediaPresentationDuration"), "PT4.504S")

    def test_dash_groups_mixed_frame_rates_by_segment_timeline(self):
        slower = track()
        high_rate = track("hevc-pq-2160p120")
        faster = dataclasses.replace(
            high_rate, fps=Fraction(120),
            playlist=dataclasses.replace(high_rate.playlist, durations=(2.0, 2.0, 0.5)))
        aligned = dataclasses.replace(
            track("hevc-pq-1080p120"), width=1920, height=1080, fps=Fraction(120000, 1001))
        text = manifests.dash_mpd([slower, faster, aligned], [])
        names = {"d": "urn:mpeg:dash:schema:mpd:2011"}
        sets = ElementTree.fromstring(text).findall("d:Period/d:AdaptationSet", names)
        self.assertEqual([item.get("id") for item in sets], ["1", "2"])
        expected_groups = [((slower, aligned), "180180"), ((faster,), "180000")]
        for item, (expected, ticks) in zip(sets, expected_groups):
            self.assertEqual(item.get("segmentAlignment"), "true")
            representations = item.findall("d:Representation", names)
            self.assertEqual([rep.get("id") for rep in representations], [rep.name for rep in expected])
            for rep in representations:
                first_segment = rep.find("d:SegmentTemplate/d:SegmentTimeline/d:S", names)
                self.assertEqual(first_segment.get("d"), ticks)

    def test_needs_video(self):
        with self.assertRaises(ValueError):
            manifests.hls_master([], [])
        with self.assertRaises(ValueError):
            manifests.dash_mpd([], [])


if __name__ == "__main__":
    unittest.main()
