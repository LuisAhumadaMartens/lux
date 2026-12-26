import argparse
import contextlib
import io
import json
import pathlib
import shutil
import subprocess
import tempfile
import unittest
from fractions import Fraction

import encode
import ladder


def rendition(codec="hevc", colour_range="pq", kind="video", dolby_vision=False,
              fps=Fraction(60000, 1001)):
    return ladder.Rendition("r", kind, codec, colour_range, 1920, 1080, fps, 5000, 0, 60,
                            dolby_vision)


def probe_data(**video):
    stream = {"codec_type": "video", "width": 3840, "height": 2160, "r_frame_rate": "120/1"}
    stream.update(video)
    return {"streams": [stream, {"codec_type": "audio"}], "format": {"duration": "30.0"}}


def encoders():
    if not shutil.which("ffmpeg") or not shutil.which("ffprobe"):
        return ""
    return subprocess.run(["ffmpeg", "-hide_banner", "-encoders"], check=False,
                          capture_output=True, text=True).stdout


class ProbeTest(unittest.TestCase):
    def test_reads_an_iphone_style_master(self):
        side = [{"side_data_type": "DOVI configuration record", "dv_profile": 8,
                 "dv_bl_signal_compatibility_id": 4},
                {"side_data_type": "Display Matrix", "rotation": -90}]
        master = encode.parse_probe("m.mov", probe_data(color_primaries="bt2020",
                                                        color_transfer="arib-std-b67",
                                                        color_space="bt2020nc", color_range="tv",
                                                        side_data_list=side))
        self.assertEqual((master.width, master.height, master.range), (2160, 3840, "hlg"))
        self.assertTrue(master.dolby_vision and master.audio)
        self.assertEqual(master.fps, 120)

    def test_rejects_unusable_masters(self):
        with self.assertRaisesRegex(encode.MediaError, "no video"):
            encode.parse_probe("m.mov", {"streams": []})
        with self.assertRaisesRegex(encode.MediaError, "frame rate"):
            encode.parse_probe("m.mov", probe_data(r_frame_rate="0/1"))
        with self.assertRaisesRegex(encode.MediaError, "log footage"):
            encode.parse_probe("m.mov", probe_data(color_primaries="bt2020"))
        side = [{"side_data_type": "DOVI configuration record", "dv_profile": 5}]
        with self.assertRaisesRegex(encode.MediaError, "other than 8.4"):
            encode.parse_probe("m.mov", probe_data(side_data_list=side))

    def test_requires_limited_range_bt709_sdr(self):
        tags = dict(color_primaries="bt709", color_transfer="bt709", color_space="bt709",
                    color_range="tv")
        self.assertEqual(encode.parse_probe("m.mov", probe_data(**tags)).range, "sdr")
        for change in (dict(color_primaries="smpte170m"), dict(color_transfer="smpte170m"),
                       dict(color_space="smpte170m"), dict(color_range="pc"),
                       dict(color_space=None)):
            with self.subTest(change=change):
                with self.assertRaisesRegex(encode.MediaError, "limited-range BT.709"):
                    encode.parse_probe("m.mov", probe_data(**(tags | change)))

    def test_requires_limited_range_bt2020_hdr(self):
        for transfer, source_range in (("smpte2084", "pq"), ("arib-std-b67", "hlg")):
            tags = dict(color_primaries="bt2020", color_transfer=transfer,
                        color_space="bt2020nc", color_range="tv")
            self.assertEqual(encode.parse_probe("m.mov", probe_data(**tags)).range, source_range)
            for change in (dict(color_primaries="smpte432"), dict(color_space="bt2020c"),
                           dict(color_range="pc"), dict(color_range=None)):
                with self.subTest(transfer=transfer, change=change):
                    with self.assertRaisesRegex(encode.MediaError, "limited-range BT.2020"):
                        encode.parse_probe("m.mov", probe_data(**(tags | change)))


class CommandTest(unittest.TestCase):
    def command(self, item, audio=True, dolby_vision=False):
        master = ladder.Master("/in.mov", 3840, 2160, Fraction(120), 30, "hlg",
                               dolby_vision=dolby_vision, audio=audio)
        return encode.command("ffmpeg", item, master, "final", "out")

    def test_every_output_drops_metadata(self):
        items = [rendition(), rendition(kind="progressive"), rendition(kind="reference"),
                 rendition("aac", "", "audio")]
        for item in items:
            command = self.command(item)
            self.assertEqual(command[command.index("-map_metadata") + 1], "-1")
            self.assertEqual(command[command.index("-map_chapters") + 1], "-1")

    def test_keyframes_fall_on_segment_boundaries(self):
        for codec in ("hevc", "av1", "h264"):
            command = " ".join(self.command(rendition(codec)))
            self.assertIn("keyint=120" if codec != "av1" else "-g 120", command)

    def test_filters_convert_only_between_ranges(self):
        same = encode.filter_chain(rendition(colour_range="hlg"), "hlg")
        self.assertNotIn("lut3d", same)
        converted = encode.filter_chain(rendition(colour_range="sdr"), "hlg", "../w/")
        self.assertIn("lut3d=file=../w/hlg-sdr.cube", converted)
        self.assertIn("color_trc=bt709", converted)
        self.assertIn("fps=60000/1001", converted)

    def test_hdr_signalling_and_dolby_vision(self):
        pq = " ".join(self.command(rendition(colour_range="pq")))
        self.assertIn("master-display=", pq)
        self.assertNotIn("-dolbyvision", pq)
        for codec in ("hevc", "av1"):
            dropped = " ".join(self.command(rendition(codec), dolby_vision=True))
            self.assertIn("-dolbyvision 0", dropped)
        dolby = " ".join(self.command(rendition(colour_range="hlg", dolby_vision=True),
                                      dolby_vision=True))
        self.assertIn("-dolbyvision 1", dolby)
        self.assertIn("-strict unofficial", dolby)

    def test_files_carry_audio_and_video_renditions_do_not(self):
        self.assertIn("aac", self.command(rendition(kind="progressive")))
        self.assertNotIn("aac", self.command(rendition(kind="progressive"), audio=False))
        self.assertNotIn("aac", self.command(rendition()))


class CatalogueTest(unittest.TestCase):
    def test_only_listed_clips_build(self):
        self.assertEqual(encode.catalogue_entry("alpine-lake")["id"], "alpine-lake")
        for name in ("missing", "../escape", "Upper"):
            with self.assertRaises(encode.MediaError):
                encode.catalogue_entry(name)

    def test_render_commands_agree_on_size_and_rate(self):
        args = argparse.Namespace(renderer=pathlib.Path("r"), out=pathlib.Path("o.mov"),
                                  width=1920, height=1080, fps=240, seconds=30, ffmpeg="ffmpeg")
        renderer, encoder = encode.render_commands(args)
        self.assertEqual(renderer[1:], ["--width", "1920", "--height", "1080", "--fps", "240",
                                        "--seconds", "30"])
        self.assertIn("1920x1080", encoder)
        self.assertEqual(encoder[encoder.index("-r") + 1], "240")


@unittest.skipUnless(all(name in encoders() for name in ("libx265", "libsvtav1", "libx264")),
                     "ffmpeg with libx265, libsvtav1 and libx264 is not installed")
class BuildTest(unittest.TestCase):
    def test_builds_a_small_hdr_clip(self):
        with tempfile.TemporaryDirectory() as directory:
            root = pathlib.Path(directory)
            master = root / "master.mov"
            subprocess.run(
                ["ffmpeg", "-nostdin", "-v", "error", "-f", "lavfi", "-i",
                 "testsrc2=size=128x72:rate=60:duration=2.5", "-f", "lavfi", "-i",
                 "sine=sample_rate=48000:duration=2.5", "-c:v", "prores_ks", "-vf",
                 "setparams=color_primaries=bt2020:color_trc=arib-std-b67:colorspace=bt2020nc:range=tv",
                 "-c:a", "pcm_s16le", "-metadata", "location=+37.8199-122.4783/",
                 str(master)], check=True)
            arguments = ["build", "--clip", "golden-gate", "--master", str(master), "--out",
                         str(root / "out"), "--rungs", "72", "--speed", "draft"]
            with contextlib.redirect_stdout(io.StringIO()):
                self.assertEqual(encode.main(arguments), 0)
            clip = root / "out" / "v1" / "golden-gate"
            summary = json.loads((clip / "clip.json").read_text("utf-8"))
            self.assertIn("master.m3u8", summary["hls"])
            self.assertIn("manifest-av1-pq.mpd", summary["dash"])
            for name, size in summary["objects"]:
                self.assertEqual((clip / name).stat().st_size, size)
            playlist = (clip / "master.m3u8").read_text("utf-8")
            for value in ("VIDEO-RANGE=SDR", "VIDEO-RANGE=PQ", "VIDEO-RANGE=HLG", "av01."):
                self.assertIn(value, playlist)
            for name in summary["files"]:
                self.assertNotIn(b"+37.8199", (clip / name).read_bytes())
            uploads = (root / "out" / "upload.tsv").read_text("utf-8").splitlines()
            self.assertIn("v1/index.json", [line.split("\t")[0] for line in uploads])
            before = (clip / "files" / summary["files"][0].split("/")[1]).stat().st_mtime_ns
            with contextlib.redirect_stdout(io.StringIO()) as again:
                self.assertEqual(encode.main(arguments), 0)
            self.assertNotIn("encoding", again.getvalue())
            self.assertEqual((clip / summary["files"][0]).stat().st_mtime_ns, before)

            video_playlist = next(clip / name for name, _ in summary["objects"]
                                  if name.startswith("video/") and name.endswith("/index.m3u8"))
            media = encode.manifests.parse_playlist(video_playlist.read_text("utf-8"))
            for name in (media.init, media.segments[0]):
                with self.subTest(missing=name):
                    missing = video_playlist.parent / name
                    missing.unlink()
                    with contextlib.redirect_stdout(io.StringIO()) as retry:
                        self.assertEqual(encode.main(arguments), 0)
                    self.assertIn(f"encoding {video_playlist.relative_to(clip)}", retry.getvalue())
                    self.assertGreater(missing.stat().st_size, 0)
                    self.assertEqual((clip / summary["files"][0]).stat().st_mtime_ns, before)

            reference = next(clip / name for name in summary["files"]
                             if name.startswith("files/reference-"))
            with self.assertRaisesRegex(encode.MediaError, "dropped the Dolby Vision metadata"):
                encode.complete_output(reference, rendition(colour_range="hlg", kind="reference",
                                                            dolby_vision=True), "ffprobe")


if __name__ == "__main__":
    unittest.main()
