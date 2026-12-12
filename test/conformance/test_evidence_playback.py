import contextlib
import io
import json
import os
import pathlib
import shutil
import signal
import stat
import sys
import tempfile
import unittest
from unittest.mock import patch
import urllib.error
import urllib.request

HERE = pathlib.Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))

import evidence_playback
import evidence_testing
import evidence

FRAMES = 40
FRAME_US = evidence_testing.FRAME_US
SPAN_US = 10_000
SPANS = FRAMES * FRAME_US // SPAN_US
REQUIRED = "C0,C1,C2,C7"


def synthetic_log():
    lines = [evidence_testing.HEADER, evidence_testing.attached()]
    lines.append(evidence_testing.state(2, 1, "ready"))
    lines.append(evidence_testing.state(3, 1, "presenting"))
    for frame in range(FRAMES):
        lines.append(evidence_testing.presented(
            10 + frame, 1, frame, clock=frame * FRAME_US))
    for span in range(SPANS):
        lines.append(evidence_testing.audio(
            10 + span, 1, pts=span * SPAN_US, track=2))
    lines.append(evidence_testing.event(10 + FRAMES, "ended"))
    return "\n".join(lines) + "\n"


def clip_expectation():
    return {
        "schema": 1,
        "require": ["C0"],
        "ends": True,
        "video": {
            "frame_rate": [30, 1],
            "frames": FRAMES,
            "streams": {"0": {"first_pts_us": 0}}},
        "audio": {}}


def write_script(path, body):
    path.write_text(f"#!{sys.executable}\n{body}", encoding="utf-8")
    path.chmod(path.stat().st_mode | stat.S_IXUSR)


class Workspace:
    def __init__(self, test):
        self.directory = pathlib.Path(tempfile.mkdtemp()).resolve()
        test.addCleanup(self._remove)
        self.expectations = self.directory / "expectations"
        self.expectations.mkdir()
        (self.expectations / "clip.expect.json").write_text(
            json.dumps(clip_expectation()), encoding="utf-8")
        self.media = self.directory / "clip.mp4"
        self.media.write_bytes(b"media")
        self.assets = self.directory / "assets.py"
        write_script(self.assets, f"print({str(self.media)!r})\n")
        self.output = self.directory / "output"

    def _remove(self):
        shutil.rmtree(self.directory, ignore_errors=True)

    def player(self, body):
        path = self.directory / "lux-cli"
        write_script(path, body)
        return path

    def copying_player(self, log_text, status=0):
        source = self.directory / "source.jsonl"
        source.write_text(log_text, encoding="utf-8")
        return self.player(
            "import shutil, sys\n"
            "arguments = sys.argv\n"
            "shutil.copy(" + repr(str(source)) +
            ", arguments[arguments.index('--evidence') + 1])\n"
            f"sys.exit({status})\n")

    def play(self, player, *extra):
        return invoke([
            "--assets", str(self.assets), "--lux-cli", str(player),
            "--clip", "clip", "--output", str(self.output),
            "--expectations", str(self.expectations),
            "--require", REQUIRED, *extra])

    def report(self):
        return json.loads((self.output / "report.json").read_text(encoding="utf-8"))


def invoke(arguments):
    out = io.StringIO()
    err = io.StringIO()
    with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
        status = evidence_playback.main(arguments)
    return status, out.getvalue(), err.getvalue()


def rule_status(report, identifier):
    for rule in report["rules"]:
        if rule["id"] == identifier:
            return rule["status"]
    raise AssertionError(identifier)


class ExpectationTest(unittest.TestCase):
    def test_the_rules_of_the_test_join_the_rules_of_the_clip(self):
        merged = evidence_playback.merge_expectation(
            {"schema": 1, "require": ["C0", "C1"]}, ["C1", "C7"], {})
        self.assertEqual(merged["require"], ["C0", "C1", "C7"])

    def test_the_allowance_of_the_test_replaces_the_one_of_the_clip(self):
        merged = evidence_playback.merge_expectation(
            {"schema": 1, "require": ["C0"],
             "allow": {"dropped_frames": 1, "lateness_us": 5}},
            [], {"lateness_us": 9})
        self.assertEqual(merged["allow"], {"dropped_frames": 1, "lateness_us": 9})

    def test_a_clip_that_ends_stops_ending_when_the_test_quits(self):
        clip = {"schema": 1, "require": ["C0"], "ends": True}
        self.assertFalse(
            evidence_playback.merge_expectation(clip, [], {}, False)["ends"])
        self.assertTrue(
            evidence_playback.merge_expectation(clip, [], {})["ends"])

    def test_the_merged_expectation_records_the_requested_clock_rate(self):
        merged = evidence_playback.merge_expectation(
            {"schema": 1}, ["C13"], {}, clock_rate_millionths=500_000)
        self.assertEqual(evidence.read_expectation(
            json.dumps(merged)).clock_rate_millionths, 500_000)

    def test_allowances_are_integers_or_pairs(self):
        self.assertEqual(
            evidence_playback.parse_allow(
                ["clock_rate_ppm=70000", "av_offset_us=-5,10"]),
            {"clock_rate_ppm": 70000, "av_offset_us": [-5, 10]})

    def test_a_malformed_allowance_is_a_harness_error(self):
        for item in ("clock_rate_ppm", "=5", "clock_rate_ppm=", "x=1.5"):
            with self.assertRaises(evidence_playback.HarnessError, msg=item):
                evidence_playback.parse_allow([item])


class FaultTest(unittest.TestCase):
    def failed_rules(self, text):
        expectation = evidence.read_expectation(json.dumps(
            evidence_playback.merge_expectation(
                clip_expectation(), REQUIRED.split(","), {})))
        results = evidence_playback.check.check_text(
            text, expectation, evidence_playback.check.load_checks())
        return {info.identifier for info, outcome in results
                if outcome.status == evidence.FAILED}

    def test_the_unedited_log_passes(self):
        self.assertEqual(self.failed_rules(synthetic_log()), set())

    def test_a_dropped_frame_fails_the_coverage_and_the_count(self):
        text = evidence_playback.apply_fault("drop-frame", synthetic_log())
        self.assertEqual(self.failed_rules(text), {"C1", "C2"})

    def test_a_duplicated_frame_fails_the_coverage(self):
        text = evidence_playback.apply_fault("duplicate-frame", synthetic_log())
        self.assertIn("C1", self.failed_rules(text))

    def test_an_audio_gap_fails_the_continuity(self):
        text = evidence_playback.apply_fault("audio-gap", synthetic_log())
        self.assertEqual(self.failed_rules(text), {"C7"})

    def test_a_log_with_too_few_records_cannot_take_the_fault(self):
        short = "\n".join([evidence_testing.HEADER, evidence_testing.attached()]) + "\n"
        for fault in evidence_playback.FAULTS:
            with self.assertRaises(evidence_playback.HarnessError, msg=fault):
                evidence_playback.apply_fault(fault, short)

    def test_a_log_that_is_not_json_cannot_take_the_fault(self):
        with self.assertRaises(evidence_playback.HarnessError):
            evidence_playback.apply_fault("drop-frame", "not json\n")


@unittest.skipIf(sys.platform == "win32", "fake players use a POSIX shebang")
class PlaybackTest(unittest.TestCase):
    def setUp(self):
        self.workspace = Workspace(self)

    def test_a_clean_run_passes_and_leaves_its_files(self):
        player = self.workspace.copying_player(synthetic_log())
        status, output, errors = self.workspace.play(player)
        self.assertEqual((status, errors), (0, ""), output)
        self.assertIn("evidence: passed", output)
        for name in ("log.jsonl", "expect.json", "report.json", "report.txt"):
            self.assertTrue((self.workspace.output / name).is_file(), name)
        self.assertEqual(
            self.workspace.report()["result"], evidence.PASSED)

    def test_a_run_that_never_ends_fails_c10_unless_the_test_quits(self):
        lines = synthetic_log().splitlines()
        unfinished = "\n".join(lines[:-1]) + "\n"
        player = self.workspace.copying_player(unfinished)
        status, _, _ = self.workspace.play(player, "--require", "C10")
        self.assertEqual(status, 1)
        self.assertEqual(rule_status(self.workspace.report(), "C10"), "failed")
        status, output, errors = self.workspace.play(
            player, "--require", "C10", "--no-end")
        self.assertEqual((status, errors), (0, ""), output)

    def test_the_player_gets_software_decoding_settings_and_scenario(self):
        record = self.workspace.directory / "arguments.json"
        player = self.workspace.player(
            "import json, sys\n"
            f"json.dump(sys.argv[1:], open({str(record)!r}, 'w'))\n")
        scenario = self.workspace.directory / "scenario.json"
        scenario.write_text("{}", encoding="utf-8")
        self.workspace.play(
            player, "--set", "buffer.forward_goal_ms=1000",
            "--scenario", str(scenario))
        arguments = json.loads(record.read_text(encoding="utf-8"))
        self.assertEqual(arguments[0], "--headless")
        self.assertIn("decode.prefer_hardware=never", arguments)
        self.assertIn("buffer.forward_goal_ms=1000", arguments)
        self.assertEqual(
            arguments[arguments.index("--scenario") + 1], str(scenario))
        self.assertEqual(arguments[-1], self.workspace.media.as_uri())

    def test_plain_manifest_has_no_extension_and_keeps_segment_urls_relative(self):
        record = self.workspace.directory / "arguments.json"
        self.workspace.media.write_text("#EXTM3U\nsegment.ts\n", encoding="utf-8")
        (self.workspace.media.parent / "segment.ts").write_bytes(b"segment")
        player = self.workspace.player(
            "import json, sys, urllib.parse, urllib.request\n"
            "url = sys.argv[-1]\n"
            "with urllib.request.urlopen(url) as manifest:\n"
            "    response = [manifest.headers['Content-Type'], manifest.read().decode()]\n"
            "segment_url = urllib.parse.urljoin(url, response[1].splitlines()[-1])\n"
            "with urllib.request.urlopen(segment_url) as segment:\n"
            "    response += [segment.headers['Content-Type'], segment.read().decode()]\n"
            f"with open({str(record)!r}, 'w') as output:\n"
            "    json.dump([url, response], output)\n"
            "with open(sys.argv[sys.argv.index('--evidence') + 1], 'w') as log:\n"
            f"    log.write({synthetic_log()!r})\n")
        status, output, errors = self.workspace.play(
            player, "--transport", "http-plain", "--require", "C2")
        self.assertEqual((status, errors), (0, ""), output)
        url, response = json.loads(record.read_text(encoding="utf-8"))
        self.assertRegex(url, r"^http://127\.0\.0\.1:\d+/manifest$")
        self.assertEqual(response, [
            "text/plain", "#EXTM3U\nsegment.ts\n", "application/octet-stream", "segment"])

    def test_player_command_defaults_to_headless_software_decoding(self):
        command = evidence_playback.player_command(
            "lux-cli", "evidence.jsonl", None, (), "http://localhost/manifest")
        self.assertEqual(command, [
            "lux-cli", "--headless", "--evidence", "evidence.jsonl",
            "--set", "decode.prefer_hardware=never", "http://localhost/manifest"])

    def test_headless_playback_forwards_display_size(self):
        command = evidence_playback.player_command(
            "lux-cli", "evidence.jsonl", None, (), "http://localhost/manifest",
            display_size="640x360")
        self.assertEqual(command[command.index("--display-size") + 1], "640x360")

    def test_windowed_playback_opts_in_and_preserves_cli_defaults(self):
        record = self.workspace.directory / "arguments.json"
        player = self.workspace.player(
            "import json, sys\n"
            f"with open({str(record)!r}, 'w') as output:\n"
            "    json.dump(sys.argv[1:], output)\n"
            "with open(sys.argv[sys.argv.index('--evidence') + 1], 'w') as log:\n"
            f"    log.write({synthetic_log()!r})\n")
        with patch.dict(os.environ, {"LUX_RUN_WINDOWED_CONFORMANCE": "0"}):
            status, output, errors = self.workspace.play(player, "--windowed")
        self.assertEqual((status, errors), (77, ""), output)
        self.assertFalse(record.exists())
        with patch.dict(os.environ, {"LUX_RUN_WINDOWED_CONFORMANCE": "1"}):
            status, output, errors = self.workspace.play(player, "--windowed")
        self.assertEqual((status, errors), (0, ""), output)
        arguments = json.loads(record.read_text(encoding="utf-8"))
        self.assertEqual(arguments, ["--evidence",
                                    str(self.workspace.output / "log.jsonl"),
                                    self.workspace.media.as_uri()])

    def test_scenario_seek_validation_rejects_missing_or_wrong_seeks(self):
        scenario = self.workspace.directory / "scenario.json"
        scenario.write_text(json.dumps({
            "schema": 1,
            "steps": [
                {"do": "seek", "target_us": 1000},
                {"do": "seek", "target_us": 2000, "mode": "fast"},
            ],
        }), encoding="utf-8")
        for mode, target, expected, detail in (
                ("all", 2000, 1, "expected 2 seek records, found 1"),
                ("last", 1000, 1, "last seek expected fast to 2000 us"),
                ("last", 2000, 0, "evidence: passed")):
            with self.subTest(mode=mode, target=target):
                player = self.workspace.copying_player(
                    synthetic_log() + evidence_testing.seek(
                        8, 2, target, "fast", 0) + "\n")
                status, output, errors = self.workspace.play(
                    player, "--require", "C0", "--scenario", str(scenario),
                    "--check-seeks", mode)
                self.assertEqual((status, errors), (expected, ""), output)
                self.assertIn(detail, output)

    def test_every_presented_stamp_must_match_the_stream_at_its_segment(self):
        expectation = clip_expectation()
        expectation["video"]["streams"]["0"]["rendition"] = 0
        (self.workspace.expectations / "clip.expect.json").write_text(
            json.dumps(expectation), encoding="utf-8")
        for sequence, expected, detail in (
                ("0", 1, f"frame {FRAMES // 2} lies outside the expected segments"),
                ("0,0", 0, "evidence: passed"),
                ("*,0", 0, "evidence: passed"),
                ("*,1", 1,
                 f"frame {FRAMES // 2} in segment 1 expected stream 1, found 0 (rendition 0)"),
                ("0,0,0", 1, f"expected {FRAMES * 3 // 2} stamped frames, found {FRAMES}")):
            with self.subTest(sequence=sequence):
                player = self.workspace.copying_player(synthetic_log())
                status, output, errors = self.workspace.play(
                    player, "--require", "C0", "--stream-sequence", sequence,
                    "--frames-per-segment", str(FRAMES // 2))
                self.assertEqual((status, errors), (expected, ""), output)
                self.assertIn(detail, output)

    def test_constrained_segment_rejects_a_superseded_video_rendition(self):
        expectation = clip_expectation()
        expectation["video"]["streams"]["0"]["rendition"] = 0
        (self.workspace.expectations / "clip.expect.json").write_text(
            json.dumps(expectation), encoding="utf-8")
        boundary = 333_333
        records = [
            evidence_testing.rendition(4, 1, 2, pts=0, track=1),
            evidence_testing.rendition(5, 1, 2, pts=boundary, track=2),
            evidence_testing.rendition(6, 1, 0, pts=boundary, track=1),
        ]
        cases = (
            (records, 0, "evidence: passed"),
            ([*records[:2], evidence_testing.rendition(5, 1, 2, pts=boundary, track=1), records[2]],
             1, "at 333333 us expected rendition 0, found rendition 2"),
        )
        for rendition_records, expected, detail in cases:
            with self.subTest(expected=expected):
                log = synthetic_log().splitlines()
                log[4:4] = rendition_records
                player = self.workspace.copying_player("\n".join(log) + "\n")
                status, output, errors = self.workspace.play(
                    player, "--require", "C0", "--stream-sequence", "*,0,0,0",
                    "--frames-per-segment", str(FRAMES // 4))
                self.assertEqual((status, errors), (expected, ""), output)
                self.assertIn(detail, output)

    def flaky_player(self, good_runs_after):
        counter = self.workspace.directory / "runs"
        source = self.workspace.directory / "source.jsonl"
        source.write_text(synthetic_log(), encoding="utf-8")
        return self.workspace.player(
            "import pathlib, shutil, sys\n"
            "arguments = sys.argv\n"
            "path = arguments[arguments.index('--evidence') + 1]\n"
            f"counter = pathlib.Path({str(counter)!r})\n"
            "runs = int(counter.read_text()) if counter.exists() else 0\n"
            "counter.write_text(str(runs + 1))\n"
            f"if runs >= {good_runs_after}:\n"
            f"    shutil.copy({str(source)!r}, path)\n"
            "else:\n"
            "    open(path, 'w').write('{\"schema\":1,\"kind\":\"header\","
            "\"producer\":\"umbra\"}\\n')\n"
            "    sys.exit(3)\n")

    def test_a_run_is_repeated_until_it_passes_within_the_attempts(self):
        player = self.flaky_player(2)
        status, output, errors = self.workspace.play(player, "--attempts", "3")
        self.assertEqual((status, errors), (0, ""), output)
        self.assertIn("attempt 1 of 3 failed", output)
        self.assertIn("attempt 2 of 3 failed", output)
        self.assertEqual(self.workspace.report()["result"], evidence.PASSED)
        for number in (1, 2):
            kept = self.workspace.output / f"attempt-{number}"
            self.assertTrue((kept / "log.jsonl").is_file(), number)
            self.assertTrue((kept / "report.json").is_file(), number)

    def test_a_run_that_fails_every_attempt_fails_and_keeps_the_earlier_ones(self):
        player = self.flaky_player(99)
        status, output, errors = self.workspace.play(player, "--attempts", "2")
        self.assertEqual((status, errors), (1, ""))
        self.assertIn("attempt 1 of 2 failed", output)
        self.assertNotIn("attempt 2 of 2 failed", output)
        self.assertTrue((self.workspace.output / "attempt-1" / "log.jsonl").is_file())
        self.assertFalse((self.workspace.output / "attempt-2").exists())
        self.assertEqual(
            rule_status(self.workspace.report(), "C0"), evidence.FAILED)

    def test_one_attempt_is_the_default(self):
        player = self.flaky_player(1)
        status, output, errors = self.workspace.play(player)
        self.assertEqual((status, errors), (1, ""))
        self.assertFalse((self.workspace.output / "attempt-1").exists())

    def test_earlier_attempts_of_a_previous_run_are_removed(self):
        stale = self.workspace.output / "attempt-7"
        stale.mkdir(parents=True)
        (stale / "log.jsonl").write_text("old", encoding="utf-8")
        status, output, errors = self.workspace.play(
            self.workspace.copying_player(synthetic_log()))
        self.assertEqual((status, errors), (0, ""), output)
        self.assertFalse(stale.exists())

    def test_fewer_than_one_attempt_is_a_harness_error(self):
        player = self.workspace.copying_player(synthetic_log())
        status, output, errors = self.workspace.play(player, "--attempts", "0")
        self.assertEqual(status, 2)
        self.assertIn("--attempts", errors)

    def test_a_player_killed_by_a_signal_fails_c0(self):
        player = self.workspace.player(
            "import os, signal, sys\n"
            "arguments = sys.argv\n"
            "path = arguments[arguments.index('--evidence') + 1]\n"
            "open(path, 'w').write('{\"schema\":1,\"kind\":\"header\","
            "\"producer\":\"umbra\"}\\n')\n"
            "os.kill(os.getpid(), signal.SIGKILL)\n")
        status, output, errors = self.workspace.play(player)
        self.assertEqual((status, errors), (1, ""))
        self.assertIn(f"killed by signal {int(signal.SIGKILL)}", output)
        report = self.workspace.report()
        self.assertEqual(rule_status(report, "C0"), evidence.FAILED)
        self.assertEqual(report["result"], evidence.FAILED)

    def test_a_player_that_fails_fails_c0_even_with_a_good_log(self):
        player = self.workspace.copying_player(synthetic_log(), status=3)
        status, output, _ = self.workspace.play(player)
        self.assertEqual(status, 1)
        self.assertIn("exited with status 3", output)
        self.assertEqual(rule_status(self.workspace.report(), "C0"), evidence.FAILED)

    def test_a_player_that_never_finishes_fails_c0(self):
        player = self.workspace.player(
            "import threading\nthreading.Event().wait()\n")
        status, output, _ = self.workspace.play(player, "--timeout", "1")
        self.assertEqual(status, 1)
        self.assertIn("did not finish within 1 seconds", output)
        self.assertEqual(rule_status(self.workspace.report(), "C0"), evidence.FAILED)

    def test_a_player_that_writes_no_log_fails_c0(self):
        player = self.workspace.player("")
        status, output, _ = self.workspace.play(player)
        self.assertEqual(status, 1)
        self.assertIn("C0 failed", output)

    def test_a_failing_run_prints_where_its_files_are(self):
        dropped = evidence_playback.apply_fault("drop-frame", synthetic_log())
        player = self.workspace.copying_player(dropped)
        status, output, _ = self.workspace.play(player)
        self.assertEqual(status, 1)
        self.assertIn("C1 failed", output)
        self.assertIn(str(self.workspace.output), output)

    def test_a_player_that_cannot_be_started_is_a_harness_error(self):
        status, _, errors = self.workspace.play(self.workspace.directory / "missing")
        self.assertEqual(status, 2)
        self.assertIn("cannot be started", errors)

    def test_a_clip_without_an_expectation_is_a_harness_error(self):
        (self.workspace.expectations / "clip.expect.json").unlink()
        status, _, errors = self.workspace.play(
            self.workspace.copying_player(synthetic_log()))
        self.assertEqual(status, 2)
        self.assertIn("no expectation", errors)

    def test_an_unknown_allowance_is_a_harness_error(self):
        status, _, errors = self.workspace.play(
            self.workspace.copying_player(synthetic_log()),
            "--allow", "colour=1")
        self.assertEqual(status, 2)
        self.assertIn("unknown fields", errors)

    def test_a_clean_run_over_loopback_http_is_played_from_a_url(self):
        record = self.workspace.directory / "source.txt"
        player = self.workspace.player(
            "import sys\n"
            f"open({str(record)!r}, 'w').write(sys.argv[-1])\n")
        self.workspace.play(player, "--transport", "http")
        self.assertRegex(
            record.read_text(encoding="utf-8"),
            r"^http://127\.0\.0\.1:\d+/clip\.mp4$")


@unittest.skipIf(sys.platform == "win32", "fake players use a POSIX shebang")
class FromRunTest(unittest.TestCase):
    def setUp(self):
        self.workspace = Workspace(self)
        player = self.workspace.copying_player(synthetic_log())
        self.assertEqual(self.workspace.play(player)[0], 0)
        self.first = self.workspace.directory / "first"
        self.workspace.output.rename(self.first)
        self.workspace.output = self.workspace.directory / "second"

    def run_fault(self, fault, expected, *arguments):
        return invoke([
            "--from-run", str(self.first),
            "--output", str(self.workspace.output),
            "--require", REQUIRED, "--fault", fault,
            "--expect-failed", expected, *arguments])

    def test_each_fault_passes_when_the_named_rule_fails(self):
        for fault, expected in (
                ("drop-frame", "C1,C2"), ("duplicate-frame", "C1"),
                ("audio-gap", "C7")):
            status, output, errors = self.run_fault(fault, expected)
            self.assertEqual((status, errors), (0, ""), f"{fault}: {output}")

    def test_a_fault_that_fails_another_rule_does_not_pass(self):
        status, output, _ = self.run_fault("audio-gap", "C1")
        self.assertEqual(status, 1)
        self.assertIn("expected to fail C1 but failed C7", output)

    def test_a_fault_rejects_a_playback_stream_sequence(self):
        status, _, errors = self.run_fault(
            "drop-frame", "C1,C2", "--stream-sequence", "0", "--frames-per-segment", str(FRAMES))
        self.assertEqual(status, 2)
        self.assertIn("--stream-sequence needs a playback run", errors)

    def test_a_fault_the_checker_misses_does_not_pass(self):
        lenient = Workspace(self)
        player = lenient.copying_player(synthetic_log())
        self.assertEqual(lenient.play(player, "--require", "C0")[0], 0)
        status, output, _ = invoke([
            "--from-run", str(lenient.output),
            "--output", str(lenient.directory / "faulted"),
            "--fault", "audio-gap", "--expect-failed", "C7"])
        self.assertEqual(status, 1)
        self.assertIn("was not detected", output)

    def test_the_earlier_run_is_not_changed(self):
        before = (self.first / "log.jsonl").read_text(encoding="utf-8")
        self.run_fault("drop-frame", "C1")
        self.assertEqual((self.first / "log.jsonl").read_text(encoding="utf-8"), before)

    def test_a_fault_needs_an_earlier_run_and_the_other_way_round(self):
        for arguments in (
                ["--fault", "drop-frame", "--clip", "c", "--lux-cli", "x"],
                ["--from-run", str(self.first)],
                ["--from-run", str(self.first), "--clip", "c", "--lux-cli", "x",
                 "--fault", "drop-frame"],
                ["--expect-failed", "C1", "--clip", "c", "--lux-cli", "x"]):
            status, _, errors = invoke(
                ["--output", str(self.workspace.output), *arguments])
            self.assertEqual(status, 2, arguments)
            self.assertTrue(errors, arguments)

    def test_a_missing_earlier_log_is_a_harness_error(self):
        (self.first / "log.jsonl").unlink()
        status, _, errors = self.run_fault("drop-frame", "C1")
        self.assertEqual(status, 2)
        self.assertIn("left no log", errors)


class LoopbackServerTest(unittest.TestCase):
    def setUp(self):
        self.directory = pathlib.Path(tempfile.mkdtemp())
        self.addCleanup(shutil.rmtree, self.directory)
        (self.directory / "nested").mkdir()
        (self.directory / "nested" / "segment.m4s").write_bytes(b"0123456789")
        (self.directory / "secret.txt").write_bytes(b"x")
        self.root = self.directory / "nested"

    def fetch(self, server, name, headers=None, method="GET"):
        request = urllib.request.Request(
            server.url(name), headers=headers or {}, method=method)
        return urllib.request.urlopen(request, timeout=10)

    def test_a_file_is_served_whole(self):
        with evidence_playback.LoopbackServer(self.root) as server:
            with self.fetch(server, "segment.m4s") as response:
                self.assertEqual(response.status, 200)
                self.assertEqual(response.read(), b"0123456789")

    def test_a_range_is_served_as_partial_content(self):
        with evidence_playback.LoopbackServer(self.root) as server:
            with self.fetch(server, "segment.m4s", {"Range": "bytes=2-4"}) as response:
                self.assertEqual(response.status, 206)
                self.assertEqual(response.headers["Content-Range"], "bytes 2-4/10")
                self.assertEqual(response.read(), b"234")
            with self.fetch(server, "segment.m4s", {"Range": "bytes=7-"}) as response:
                self.assertEqual(response.read(), b"789")

    def test_a_head_request_has_no_body(self):
        with evidence_playback.LoopbackServer(self.root) as server:
            with self.fetch(server, "segment.m4s", method="HEAD") as response:
                self.assertEqual(response.headers["Content-Length"], "10")
                self.assertEqual(response.read(), b"")

    def test_a_missing_file_and_a_path_outside_the_root_are_refused(self):
        with evidence_playback.LoopbackServer(self.root) as server:
            for name, code in (("missing", 404), ("../secret.txt", 404)):
                with self.assertRaises(urllib.error.HTTPError, msg=name) as caught:
                    self.fetch(server, name)
                self.assertEqual(caught.exception.code, code)
                caught.exception.close()

    def test_a_malformed_range_is_refused(self):
        with evidence_playback.LoopbackServer(self.root) as server:
            for value in ("bytes=x-1", "items=0-1", "bytes=5-2"):
                with self.assertRaises(urllib.error.HTTPError, msg=value) as caught:
                    self.fetch(server, "segment.m4s", {"Range": value})
                self.assertEqual(caught.exception.code, 416)
                caught.exception.close()


if __name__ == "__main__":
    unittest.main()
