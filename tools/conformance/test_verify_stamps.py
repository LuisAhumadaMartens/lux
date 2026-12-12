import argparse
import json
import os
import pathlib
import stat
import subprocess
import sys
import tempfile
import unittest

import manifest
import verify_stamps

ROOT = manifest.ROOT
sys.path.insert(0, str(ROOT / "tools" / "evidence"))
import evidence

EVIDENCE = ROOT / "test" / "conformance" / "evidence"

PROGRESSIVE = {
    "id": "clip", "protocol": "progressive",
    "expected": {"tracks": [
        {"type": "video", "codec": "avc1.64001e", "width": 640, "height": 360,
         "frame_rate": 30, "frames": 4},
        {"type": "audio", "codec": "mp4a.40.2", "sample_rate": 48000, "channels": 2}]}}
LADDER = {
    "id": "ladder", "protocol": "hls",
    "expected": {"tracks": [
        {"type": "video", "codec": "avc1.64001e", "width": 320, "height": 180,
         "frame_rate": 30, "frames": 3},
        {"type": "audio", "codec": "mp4a.40.2", "sample_rate": 48000, "channels": 2},
        {"type": "video", "codec": "avc1.64001e", "width": 640, "height": 360,
         "frame_rate": 30, "frames": 3},
        {"type": "audio", "codec": "mp4a.40.2", "sample_rate": 48000, "channels": 2}]}}


class StampProblems(unittest.TestCase):
    def test_every_frame_reading_its_own_stamp_is_accepted(self):
        stamps = {index: (1, index) for index in range(5)}
        self.assertEqual(verify_stamps.stamp_problems(stamps, 1, 5), [])

    def test_a_missing_frame_is_reported_by_its_index(self):
        stamps = {0: (0, 0), 2: (0, 2)}
        self.assertEqual(verify_stamps.stamp_problems(stamps, 0, 3),
                         ["frame 1 carries no readable stamp"])

    def test_a_frame_out_of_order_names_what_it_read(self):
        stamps = {0: (0, 0), 1: (0, 2), 2: (0, 1)}
        problems = verify_stamps.stamp_problems(stamps, 0, 3)
        self.assertEqual(len(problems), 2)
        self.assertIn("frame 1 reads stream 0 frame 2, expected stream 0 frame 1", problems[0])

    def test_a_frame_of_another_stream_is_reported(self):
        problems = verify_stamps.stamp_problems({0: (2, 0)}, 1, 1)
        self.assertIn("reads stream 2 frame 0, expected stream 1 frame 0", problems[0])

    def test_more_frames_than_expected_are_reported(self):
        stamps = {index: (0, index) for index in range(5)}
        problems = verify_stamps.stamp_problems(stamps, 0, 3)
        self.assertEqual(problems, ["2 more frames than the 3 expected, from frame 3"])

    def test_no_frames_at_all_fails_every_frame(self):
        self.assertEqual(len(verify_stamps.stamp_problems({}, 0, 4)), 4)


class ParseStamps(unittest.TestCase):
    def test_reads_one_line_per_frame(self):
        self.assertEqual(verify_stamps.parse_stamps("0 1 0\n1 1 1\n"), {0: (1, 0), 1: (1, 1)})

    def test_an_empty_output_has_no_stamps(self):
        self.assertEqual(verify_stamps.parse_stamps(""), {})

    def test_refuses_lines_that_are_not_three_numbers(self):
        for text in ("0 1\n", "a b c\n", "0 1 2 3\n", "-1 0 0\n"):
            with self.assertRaises(verify_stamps.VerifyError):
                verify_stamps.parse_stamps(text)

    def test_refuses_a_frame_printed_twice(self):
        with self.assertRaises(verify_stamps.VerifyError):
            verify_stamps.parse_stamps("0 0 0\n0 0 0\n")


class DecodeCommand(unittest.TestCase):
    def test_selects_the_video_stream_and_keeps_the_luma_plane_unconverted(self):
        command = verify_stamps.decode_command("ffmpeg", PROGRESSIVE, "clip.mp4", 0, None)
        self.assertEqual(command[:1], ["ffmpeg"])
        self.assertEqual(command[command.index("-map") + 1], "0:v:0")
        self.assertEqual(command[command.index("-vf") + 1], "format=yuv420p,extractplanes=y")
        self.assertEqual(command[command.index("-fps_mode") + 1], "passthrough")
        self.assertNotIn("-allowed_extensions", command)
        self.assertEqual(command[-1], "-")

    def test_scales_before_reading(self):
        command = verify_stamps.decode_command("ffmpeg", PROGRESSIVE, "clip.mp4", 0, (320, 180))
        self.assertEqual(command[command.index("-vf") + 1],
                         "scale=320:180,format=yuv420p,extractplanes=y")

    def test_hls_allows_every_segment_extension_and_maps_the_nth_video_stream(self):
        command = verify_stamps.decode_command("ffmpeg", LADDER, "master.m3u8", 1, None)
        self.assertIn("-allowed_extensions", command)
        self.assertEqual(command[command.index("-map") + 1], "0:v:1")

    def test_a_scale_must_leave_room_for_a_stamp(self):
        self.assertEqual(verify_stamps.parse_scale("320x180"), (320, 180))
        for text in ("320", "axb", "32x32", "320x32"):
            with self.assertRaises(argparse.ArgumentTypeError):
                verify_stamps.parse_scale(text)


class Pipeline(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.addCleanup(self.directory.cleanup)
        self.root = pathlib.Path(self.directory.name)
        self.log = self.root / "log.txt"
        self.decoder = self.script("decoder", f"""\
import sys
with open({str(self.log)!r}, "a") as log:
    log.write(" ".join(sys.argv[1:]) + "\\n")
sys.stdout.buffer.write(bytes(64 * 64 * 3))
""")
        self.reader = self.script("reader", """\
import sys
width, height = int(sys.argv[1]), int(sys.argv[2])
size = width * height
index = 0
while True:
    frame = sys.stdin.buffer.read(size)
    if not frame:
        break
    if index != 1:
        print(index, 0, index)
    index += 1
""")

    def script(self, name, body):
        path = self.root / name
        path.write_text(f"#!{sys.executable}\n{body}")
        path.chmod(path.stat().st_mode | stat.S_IXUSR)
        return str(path)

    def test_reading_back_collects_the_stamps_of_every_frame_the_decoder_wrote(self):
        stamps = verify_stamps.read_back([self.decoder, "-map", "0:v:0"], self.reader, (64, 64))
        self.assertEqual(sorted(stamps), [0, 2])

    def test_a_decoder_that_fails_is_an_error_with_its_message(self):
        failing = self.script("failing", "import sys\nsys.stderr.write('no such stream')\nsys.exit(8)\n")
        with self.assertRaisesRegex(verify_stamps.VerifyError, "exited with 8: no such stream"):
            verify_stamps.read_back([failing], self.reader, (64, 64))

    def test_a_reader_that_cannot_read_its_input_is_an_error(self):
        broken = self.script("broken", "import sys\nsys.stderr.write('bad size')\nsys.exit(2)\n")
        with self.assertRaisesRegex(verify_stamps.VerifyError, "stamp tool exited with 2"):
            verify_stamps.read_back([self.decoder, "-map", "0:v:0"], broken, (64, 64))

    def test_a_clip_whose_frames_do_not_all_read_fails_verification(self):
        entry = {"id": "clip", "protocol": "progressive", "expected": {"tracks": [
            {"type": "video", "codec": "avc1.64001e", "width": 64, "height": 64,
             "frame_rate": 30, "frames": 3}]}}
        problems = verify_stamps.verify_entry(entry, "clip.mp4", self.decoder, self.reader)
        self.assertEqual(problems, ["video track 0: frame 1 carries no readable stamp"])

    def test_every_video_track_is_decoded_and_numbered_by_its_position(self):
        entry = {"id": "ladder", "protocol": "hls", "expected": {"tracks": [
            {"type": "video", "codec": "avc1.64001e", "width": 64, "height": 64,
             "frame_rate": 30, "frames": 3},
            {"type": "audio", "codec": "mp4a.40.2"},
            {"type": "video", "codec": "avc1.64001e", "width": 64, "height": 64,
             "frame_rate": 30, "frames": 3}]}}
        problems = verify_stamps.verify_entry(entry, "master.m3u8", self.decoder, self.reader)
        self.assertEqual(problems, [
            "video track 0: frame 1 carries no readable stamp",
            "video track 1: frame 0 reads stream 0 frame 0, expected stream 1 frame 0",
            "video track 1: frame 1 carries no readable stamp",
            "video track 1: frame 2 reads stream 0 frame 2, expected stream 1 frame 2"])
        lines = self.log.read_text().splitlines()
        self.assertEqual([line.split("-map ")[1].split()[0] for line in lines], ["0:v:0", "0:v:1"])

    def test_an_entry_without_a_frame_count_is_refused(self):
        entry = {"id": "clip", "protocol": "progressive", "expected": {"tracks": [
            {"type": "video", "codec": "avc1.64001e", "width": 64, "height": 64}]}}
        with self.assertRaises(verify_stamps.VerifyError):
            verify_stamps.verify_entry(entry, "clip.mp4", self.decoder, self.reader)

    def test_an_entry_without_video_is_refused(self):
        entry = {"id": "tone", "protocol": "progressive", "expected": {"tracks": [
            {"type": "audio", "codec": "mp4a.40.2"}]}}
        with self.assertRaises(verify_stamps.VerifyError):
            verify_stamps.verify_entry(entry, "tone.m4a", self.decoder, self.reader)


class Demuxers(unittest.TestCase):
    def test_finds_a_demuxer_by_name_in_the_listing(self):
        listing = " D  dash             Dynamic Adaptive Streaming over HTTP\n" \
                  " D  webm_dash_manifest WebM DASH Manifest\n"

        def run(command, **_):
            return subprocess.CompletedProcess(command, 0, stdout=listing, stderr="")

        self.assertTrue(verify_stamps.has_demuxer("ffmpeg", "dash", run))
        self.assertFalse(verify_stamps.has_demuxer("ffmpeg", "hls", run))

    def test_a_manifest_demuxer_with_another_name_is_not_the_dash_demuxer(self):
        def run(command, **_):
            return subprocess.CompletedProcess(
                command, 0, stdout=" D  webm_dash_manifest WebM DASH Manifest\n", stderr="")

        self.assertFalse(verify_stamps.has_demuxer("ffmpeg", "dash", run))

    def test_a_missing_ffmpeg_has_no_demuxers(self):
        def run(command, **_):
            raise FileNotFoundError(command[0])

        self.assertFalse(verify_stamps.has_demuxer("ffmpeg", "dash", run))


class StampedEntries(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.entries = manifest.select(manifest.load()["entries"], ["stamped"])

    def test_the_stamped_clips_cover_the_formats_the_conformance_set_needs(self):
        names = {entry["id"] for entry in self.entries}
        self.assertEqual(names, {
            "stamped-h264-aac-mp4", "stamped-h264-aac-10min-mp4", "stamped-h264-aac-ts",
            "stamped-vp9-opus-webm", "stamped-h264-aac-60fps-mp4", "stamped-h264-aac-bframes-mp4",
            "stamped-ladder-hls-ts", "stamped-ladder-hls-fmp4", "stamped-ladder-dash",
            "stamped-ladder-separate-hls-ts", "stamped-ladder-separate-hls-fmp4",
            "stamped-rebase-hls-ts", "stamped-audio-languages-dash"})

    def test_every_entry_is_generated_by_the_stamped_generator(self):
        for entry in self.entries:
            self.assertEqual(entry["generator"], "test/conformance/generators/stamped.sh")
            self.assertTrue((ROOT / entry["generator"]).is_file())

    def test_every_entry_declares_the_frames_the_verifier_counts(self):
        for entry in self.entries:
            for track in verify_stamps.video_tracks(entry):
                self.assertIn("frames", track, entry["id"])
                self.assertGreaterEqual(track["width"], 320)

    def test_each_entry_has_one_expectation_that_the_checker_accepts(self):
        files = sorted(path.name for path in EVIDENCE.glob("*.json"))
        self.assertEqual(files, sorted(f"{entry['id']}.expect.json" for entry in self.entries))
        for entry in self.entries:
            expectation = evidence.read_expectation(
                (EVIDENCE / f"{entry['id']}.expect.json").read_text(encoding="utf-8"))
            self.assertEqual(expectation.require, (evidence.INTEGRITY,), entry["id"])
            tracks = verify_stamps.video_tracks(entry)
            self.assertEqual(expectation.video.frames, tracks[0]["frames"], entry["id"])
            self.assertEqual(expectation.video.frame_rate, tracks[0]["frame_rate"], entry["id"])
            self.assertEqual(sorted(expectation.video.streams), list(range(len(tracks))),
                             entry["id"])

    def test_a_ladder_names_its_renditions_by_stream_number(self):
        for entry in self.entries:
            if "multi-variant" not in entry["tags"]:
                continue
            expectation = evidence.read_expectation(
                (EVIDENCE / f"{entry['id']}.expect.json").read_text(encoding="utf-8"))
            self.assertEqual({number: stream.rendition
                              for number, stream in expectation.video.streams.items()},
                             {0: 0, 1: 1, 2: 2}, entry["id"])

    def test_key_frame_intervals_match_one_second_of_video(self):
        for entry in self.entries:
            expectation = evidence.read_expectation(
                (EVIDENCE / f"{entry['id']}.expect.json").read_text(encoding="utf-8"))
            self.assertEqual(expectation.video.key_frame_interval,
                             verify_stamps.video_tracks(entry)[0]["frame_rate"], entry["id"])

    def test_expectation_files_are_plain_json_with_a_newline(self):
        for path in EVIDENCE.glob("*.json"):
            text = path.read_text(encoding="utf-8")
            self.assertTrue(text.endswith("\n"))
            json.loads(text)


if __name__ == "__main__":
    unittest.main()
