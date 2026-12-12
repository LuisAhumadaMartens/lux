import argparse
import contextlib
import functools
import http.server
import json
import os
import pathlib
import shutil
import subprocess
import sys
import threading
import urllib.parse

REPOSITORY = pathlib.Path(__file__).resolve().parents[2]
CHECKER_DIRECTORY = REPOSITORY / "tools" / "evidence"
DEFAULT_EXPECTATIONS = pathlib.Path(__file__).resolve().parent / "evidence"
DEFAULT_TIMEOUT_SECONDS = 120
EXIT_PASSED = 0
EXIT_FAILED = 1
EXIT_HARNESS = 2
EXIT_SKIPPED = 77
MANIFEST_ALIAS = "manifest"
SOFTWARE_DECODING = "decode.prefer_hardware=never"
FAULTS = ("drop-frame", "duplicate-frame", "audio-gap")
FAULT_AFTER_FRAMES = 20
AUDIO_GAP_US = 100_000
LOG_NAME = "log.jsonl"
EXPECTATION_NAME = "expect.json"
REPORT_NAME = "report.json"
SUMMARY_NAME = "report.txt"
PLAYER_OUTPUT_NAME = "lux-cli.log"
ATTEMPT_PREFIX = "attempt-"
AUDIO_CAPTURE_NAME = "audio.f32le"
RUN_FILES = (LOG_NAME, REPORT_NAME, SUMMARY_NAME, PLAYER_OUTPUT_NAME, AUDIO_CAPTURE_NAME)

sys.path.insert(0, str(CHECKER_DIRECTORY))
import check
import evidence
import rules_audio_switch


class HarnessError(Exception):
    pass


def merge_expectation(clip, require, allow, ends=None, clock_rate_millionths=None):
    merged = dict(clip)
    if ends is not None:
        merged["ends"] = ends
    if clock_rate_millionths is not None:
        merged["clock_rate_millionths"] = clock_rate_millionths
    merged["require"] = list(
        dict.fromkeys([*clip.get("require", []), *require]))
    if allow:
        merged["allow"] = {**clip.get("allow", {}), **allow}
    return merged


def parse_allow(items):
    allow = {}
    for item in items:
        name, separator, value = item.partition("=")
        if not separator or not name or not value:
            raise HarnessError(f"--allow {item!r} is not key=value")
        try:
            numbers = [int(part) for part in value.split(",")]
        except ValueError as error:
            raise HarnessError(
                f"--allow {item!r} has a value that is not an integer or a pair") from error
        allow[name] = numbers if len(numbers) > 1 else numbers[0]
    return allow


def split_rules(text):
    return [rule for rule in text.split(",") if rule] if text else []


def apply_fault(fault, log_text):
    lines = log_text.split("\n")
    trailing = lines[-1] == ""
    if trailing:
        lines.pop()
    try:
        kinds = [json.loads(line).get("kind") for line in lines]
    except (ValueError, AttributeError) as error:
        raise HarnessError(f"the earlier log is not JSON lines: {error}") from error
    presented = [n for n, kind in enumerate(kinds) if kind == "video_presented"]
    spans = [n for n, kind in enumerate(kinds) if kind == "audio_rendered"]
    if fault in ("drop-frame", "duplicate-frame"):
        if len(presented) <= FAULT_AFTER_FRAMES:
            raise HarnessError(
                f"the log has {len(presented)} presented frames, too few for {fault}")
        victim = presented[FAULT_AFTER_FRAMES]
        if fault == "drop-frame":
            del lines[victim]
        else:
            lines.insert(victim, lines[victim])
    elif fault == "audio-gap":
        if len(spans) < 2:
            raise HarnessError("the log has too few audio spans for audio-gap")
        for number in spans[len(spans) // 2:]:
            record = json.loads(lines[number])
            record["pts_us"] += AUDIO_GAP_US
            lines[number] = json.dumps(record, separators=(",", ":"))
    else:
        raise HarnessError(f"unknown fault {fault}")
    return "\n".join(lines) + ("\n" if trailing else "")


class RangeHandler(http.server.BaseHTTPRequestHandler):
    def __init__(self, *args, root, manifest, record_get, **kwargs):
        self.manifest = manifest
        self.root = root
        self.record_get = record_get
        super().__init__(*args, **kwargs)

    def log_message(self, format, *arguments):
        return

    def _resource(self):
        relative = urllib.parse.unquote(self.path.split("?", 1)[0]).lstrip("/")
        content_type = "application/octet-stream"
        if relative == MANIFEST_ALIAS and self.manifest is not None:
            relative = self.manifest
            content_type = "text/plain"
        path = (self.root / relative).resolve()
        return path, content_type

    def _send(self, with_body):
        path, content_type = self._resource()
        if not path.is_relative_to(self.root) or not path.is_file():
            self.send_error(404)
            return
        size = path.stat().st_size
        start, end = 0, size - 1
        requested = self.headers.get("Range")
        status = 200
        if requested is not None:
            unit, _, value = requested.partition("=")
            first, separator, last = value.partition("-")
            if unit != "bytes" or not separator or not first.isascii() or not first.isdigit() or (
                    last and (not last.isascii() or not last.isdigit())):
                self.send_error(416)
                return
            start = int(first)
            end = min(int(last), end) if last else end
            if start > end:
                self.send_error(416)
                return
            status = 206
        if with_body:
            self.record_get(path.relative_to(self.root).as_posix())
        self.send_response(status)
        if status == 206:
            self.send_header("Content-Range", f"bytes {start}-{end}/{size}")
        self.send_header("Content-Type", content_type)
        self.send_header("Accept-Ranges", "bytes")
        self.send_header("Content-Length", str(end - start + 1))
        self.end_headers()
        if with_body:
            with path.open("rb") as source:
                source.seek(start)
                remaining = end - start + 1
                while remaining:
                    chunk = source.read(min(remaining, 65536))
                    if not chunk:
                        break
                    self.wfile.write(chunk)
                    remaining -= len(chunk)

    def do_GET(self):
        self._send(True)

    def do_HEAD(self):
        self._send(False)


class LoopbackServer:
    def __init__(self, root, manifest=None):
        self._gets = set()
        self._lock = threading.Lock()
        handler = functools.partial(
            RangeHandler, root=root.resolve(), manifest=manifest, record_get=self._record_get)
        self.server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), handler)
        self.thread = threading.Thread(target=self.server.serve_forever)

    def __enter__(self):
        self.thread.start()
        return self

    def __exit__(self, *exception):
        self.server.shutdown()
        self.server.server_close()
        self.thread.join()

    def url(self, name):
        host, port = self.server.server_address
        return f"http://{host}:{port}/{urllib.parse.quote(name)}"

    def _record_get(self, path):
        with self._lock:
            self._gets.add(path)

    def missing_gets(self, required):
        with self._lock:
            return sorted(set(required) - self._gets)


def resolve_clip(assets, clip):
    result = subprocess.run(
        [sys.executable, str(assets), "path", "--ids", clip],
        stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, check=False)
    if result.returncode != 0:
        raise HarnessError(
            f"the clip {clip} is not available: {result.stderr.strip()}")
    path = pathlib.Path(result.stdout.strip()).resolve()
    if not path.is_file():
        raise HarnessError(f"the clip {clip} does not resolve to a local file")
    return path


def player_command(player, log, scenario, settings, source, *, windowed=False):
    command = [str(player), "--evidence", str(log)]
    if not windowed:
        command.insert(1, "--headless")
    for setting in settings:
        command += ["--set", setting]
    if not windowed:
        command += ["--set", SOFTWARE_DECODING]
    if scenario is not None:
        command += ["--scenario", str(scenario)]
    return [*command, source]


def describe_exit(returncode):
    if returncode < 0:
        return f"lux-cli was killed by signal {-returncode}"
    return f"lux-cli exited with status {returncode}"


def run_player(command, output, timeout, *, audio_capture=None):
    environment = None
    if audio_capture is not None:
        environment = {**os.environ,
                       "SDL_AUDIO_DRIVER": "disk",
                       "SDL_AUDIO_DISK_OUTPUT_FILE": str(audio_capture.resolve()),
                       "SDL_AUDIO_DISK_TIMESCALE": "1",
                       "SDL_AUDIO_CHANNELS": "2",
                       "SDL_AUDIO_FORMAT": "F32LE",
                       "SDL_AUDIO_FREQUENCY": str(rules_audio_switch.SAMPLE_RATE),
                       "SDL_AUDIO_DEVICE_SAMPLE_FRAMES": str(rules_audio_switch.DEVICE_FRAMES)}
    with open(output, "wb") as sink:
        try:
            result = subprocess.run(
                command, stdout=sink, stderr=subprocess.STDOUT,
                timeout=timeout, check=False, env=environment)
        except subprocess.TimeoutExpired:
            return f"lux-cli did not finish within {timeout} seconds"
        except OSError as error:
            raise HarnessError(f"lux-cli cannot be started: {error}") from error
    if result.returncode != 0:
        return describe_exit(result.returncode)
    if audio_capture is not None:
        text = output.read_text(encoding="utf-8", errors="replace")
        rate = rules_audio_switch.SAMPLE_RATE
        frames = rules_audio_switch.DEVICE_FRAMES
        if (f"format=F32LE channels=2 freq={rate}." not in text
                or f"{rate} Hz, 2 channels, {frames} frame buffer" not in text):
            return "SDL did not open the expected 48 kHz stereo disk capture"
    return None


def scenario_seeks(path, mode):
    if path is None:
        raise HarnessError("--check-seeks needs --scenario")
    try:
        scenario = json.loads(path.read_text(encoding="utf-8"))
        seeks = tuple(
            (step["target_us"], step.get("mode", "accurate"))
            for step in scenario["steps"] if step.get("do") == "seek")
    except (ValueError, KeyError, TypeError, AttributeError) as error:
        raise HarnessError(f"invalid seek scenario at {path}: {error}") from error
    if not seeks or any(type(target) is not int for target, _ in seeks):
        raise HarnessError(f"{path} needs seek steps with integer targets")
    return seeks[-1:] if mode == "last" else seeks


def scenario_video_switch(path, max_latency_us):
    if path is None:
        raise HarnessError("--video-switch-max-us needs --scenario")
    return {**scenario_switch(path, "select_quality"), "max_latency_us": max_latency_us}


def scenario_switch(path, action):
    if path is None:
        raise HarnessError(f"{action} evidence needs --scenario")
    try:
        steps = json.loads(path.read_text(encoding="utf-8"))["steps"]
        if len(steps) != 2 or steps[0] != {"do": "play"}:
            raise ValueError(f"expected play followed by one position-triggered {action}")
        selection = steps[1]
        if selection["do"] != action:
            raise ValueError(f"expected {action}")
        return {"position_us": selection["after"]["position_us"],
                "rendition": selection["index"]}
    except (OSError, ValueError, KeyError, TypeError) as error:
        kind = "video" if action == "select_quality" else "audio"
        raise HarnessError(f"invalid {kind} switch scenario at {path}: {error}") from error


def seek_mismatch(log, expected, mode):
    actual = sorted(log.of_kind("seek"), key=lambda record: record.time)
    if mode == "last":
        actual = actual[-1:]
    if len(actual) != len(expected):
        return f"expected {len(expected)} seek records, found {len(actual)}"
    for index, (record, (target, seek_mode)) in enumerate(
            zip(actual, expected), start=1):
        observed = record.get("target_us")
        if (observed is None or abs(observed - target) > 1
                or record.get("mode") != seek_mode):
            position = "last seek" if mode == "last" else f"seek {index}"
            return (f"{position} expected {seek_mode} to {target} us, "
                    f"recorded {record.get('mode')} to {observed} us")
    return None


def stream_mismatch(log, sequence, segment_frames):
    covered = set()
    for record in log.of_kind("video_presented"):
        frame = record.get("frame")
        stream = record.get("stream")
        if frame is None or stream is None:
            return "a presented frame has no stream stamp"
        segment = frame // segment_frames
        if not 0 <= segment < len(sequence):
            return f"frame {frame} lies outside the expected segments"
        if stream != sequence[segment]:
            return (f"frame {frame} in segment {segment} expected stream "
                    f"{sequence[segment]}, found {stream}")
        covered.add(frame)
    if len(covered) != len(sequence) * segment_frames:
        return f"expected {len(sequence) * segment_frames} stamped frames, found {len(covered)}"
    return None


def run_checker(directory, expectation, failure, expected_seeks=(), mode=None,
                stream_sequence=(), frames_per_segment=0):
    if failure is not None:
        results = evidence.unreadable(f"the run did not complete: {failure}")
    else:
        try:
            text = (directory / LOG_NAME).read_text(encoding="utf-8")
            log = evidence.read_log(text)
        except (OSError, UnicodeError, evidence.EvidenceError) as error:
            results = evidence.unreadable(f"the log cannot be read: {error}")
        else:
            mismatch = seek_mismatch(log, expected_seeks, mode) if expected_seeks else None
            if mismatch is None and stream_sequence:
                mismatch = stream_mismatch(log, stream_sequence, frames_per_segment)
            capture = directory / AUDIO_CAPTURE_NAME if expectation.audio_switch else None
            results = (evidence.unreadable(mismatch) if mismatch else evidence.evaluate(
                log, expectation, check.load_checks(audio_capture=capture)))
    report = evidence.report(results, expectation)
    (directory / REPORT_NAME).write_text(
        json.dumps(report, indent=2) + "\n", encoding="utf-8")
    summary = check.render(results, expectation)
    (directory / SUMMARY_NAME).write_text(summary, encoding="utf-8")
    return report, summary


def play_once(options, directory, expectation, media, server, expected_seeks):
    log = directory / LOG_NAME
    output = directory / PLAYER_OUTPUT_NAME
    name = MANIFEST_ALIAS if options.transport == "http-plain" else media.name
    source = server.url(name) if server is not None else media.as_uri()
    command = player_command(
        options.lux_cli, log, options.scenario, options.set, source,
        windowed=options.windowed)
    capture = directory / AUDIO_CAPTURE_NAME if expectation.audio_switch else None
    failure = run_player(command, output, options.timeout, audio_capture=capture)
    if failure is None and options.require_http_get:
        missing = server.missing_gets(options.require_http_get)
        if missing:
            failure = f"missing HTTP GET for {', '.join(missing)}"
    return run_checker(directory, expectation, failure,
                       expected_seeks, options.check_seeks,
                       options.stream_sequence, options.frames_per_segment)


def keep_attempt(directory, number):
    kept = directory / f"{ATTEMPT_PREFIX}{number}"
    kept.mkdir(exist_ok=True)
    for name in RUN_FILES:
        source = directory / name
        if source.exists():
            source.replace(kept / name)


def play_with_attempts(options, directory, expectation, media, expected_seeks):
    manifest = media.name if options.transport == "http-plain" else None
    for number in range(1, options.attempts + 1):
        connection = (contextlib.nullcontext() if options.transport == "file" else
                      LoopbackServer(media.parent, manifest))
        with connection as server:
            report, summary = play_once(
                options, directory, expectation, media, server, expected_seeks)
        if report["result"] == evidence.PASSED or number == options.attempts:
            return report, summary
        sys.stdout.write(f"attempt {number} of {options.attempts} failed:\n{summary}")
        keep_attempt(directory, number)


def prepare_directory(path):
    path.mkdir(parents=True, exist_ok=True)
    for name in (*RUN_FILES, EXPECTATION_NAME):
        (path / name).unlink(missing_ok=True)
    for stale in path.glob(f"{ATTEMPT_PREFIX}*"):
        if stale.is_dir():
            shutil.rmtree(stale)
    return path


def run(options):
    if bool(options.from_run) == bool(options.clip and options.lux_cli):
        raise HarnessError(
            "give --clip and --lux-cli to play a clip, or --from-run to edit an earlier log")
    if options.from_run and (not options.fault or not options.expect_failed):
        raise HarnessError("--from-run needs --fault and --expect-failed")
    if options.fault and not options.from_run:
        raise HarnessError("--fault edits the log of an earlier run, so it needs --from-run")
    if options.expect_failed and not options.fault:
        raise HarnessError("--expect-failed is for a run with --fault")
    if options.check_seeks and options.from_run:
        raise HarnessError("--check-seeks needs a playback run")
    if options.stream_sequence is not None and options.from_run:
        raise HarnessError("--stream-sequence needs a playback run")
    if options.video_switch_max_us is not None and options.from_run:
        raise HarnessError("--video-switch-max-us needs a playback run")
    if options.windowed and options.from_run:
        raise HarnessError("--windowed needs a playback run")
    if options.require_http_get and (options.from_run or options.transport == "file"):
        raise HarnessError("--require-http-get needs an HTTP playback run")
    expected_seeks = (scenario_seeks(options.scenario, options.check_seeks)
                      if options.check_seeks else ())
    if options.timeout < 1:
        raise HarnessError("--timeout must be positive")
    if options.attempts < 1:
        raise HarnessError("--attempts must be at least 1")
    if options.windowed and os.environ.get("LUX_RUN_WINDOWED_CONFORMANCE") != "1":
        print("Set LUX_RUN_WINDOWED_CONFORMANCE=1 to run the windowed playback test")
        return EXIT_SKIPPED
    if options.from_run:
        if options.from_run.resolve() == options.output.resolve():
            raise HarnessError("--from-run and --output must be different directories")
        expectation_source = options.from_run / EXPECTATION_NAME
    else:
        expectation_source = options.expectations / f"{options.clip}.expect.json"
    try:
        clip_text = expectation_source.read_text(encoding="utf-8")
    except OSError as error:
        raise HarnessError(f"no expectation at {expectation_source}: {error}") from error
    evidence.read_expectation(clip_text)
    expectation = merge_expectation(
        json.loads(clip_text), split_rules(options.require),
        parse_allow(options.allow), False if options.no_end else None,
        options.clock_rate_millionths)
    if options.video_switch_max_us is not None:
        expectation["video_switch"] = scenario_video_switch(
            options.scenario, options.video_switch_max_us)
    expectation_text = json.dumps(expectation, indent=2) + "\n"
    expectation = evidence.read_expectation(expectation_text)
    if expectation.audio_switch is not None and not options.from_run:
        if options.windowed:
            raise HarnessError("audio switch PCM capture needs headless playback")
        step = scenario_switch(options.scenario, "select_audio")
        switch = expectation.audio_switch
        if (step["position_us"], step["rendition"]) != (switch.position_us, switch.rendition):
            raise HarnessError("select_audio position and index must match the audio switch expectation")
    directory = prepare_directory(options.output)
    (directory / EXPECTATION_NAME).write_text(expectation_text, encoding="utf-8")
    if options.from_run:
        try:
            log_text = (options.from_run / LOG_NAME).read_text(encoding="utf-8")
        except OSError as error:
            raise HarnessError(f"the earlier run left no log: {error}") from error
        (directory / LOG_NAME).write_text(
            apply_fault(options.fault, log_text), encoding="utf-8")
        original_capture = options.from_run / AUDIO_CAPTURE_NAME
        if expectation.audio_switch is not None and original_capture.is_file():
            shutil.copyfile(original_capture, directory / AUDIO_CAPTURE_NAME)
        report, summary = run_checker(directory, expectation, None)
    else:
        media = resolve_clip(options.assets, options.clip)
        report, summary = play_with_attempts(
            options, directory, expectation, media, expected_seeks)
    passed = report["result"] == evidence.PASSED
    sys.stdout.write(summary)
    if options.expect_failed:
        wanted = set(split_rules(options.expect_failed))
        found = {rule["id"] for rule in report["rules"] if rule["status"] == evidence.FAILED}
        if passed:
            sys.stdout.write(
                f"the fault {options.fault} was not detected: the checker passed the log\n")
            return EXIT_FAILED
        if "C0" in found or not wanted <= found:
            sys.stdout.write(
                f"the fault {options.fault} was expected to fail "
                f"{', '.join(sorted(wanted))} but failed "
                f"{', '.join(sorted(found)) or 'nothing'}\n")
            return EXIT_FAILED
        return EXIT_PASSED
    if not passed:
        sys.stdout.write(f"the log, the report and the player output are in {directory}\n")
        player_output = directory / PLAYER_OUTPUT_NAME
        if player_output.exists():
            sys.stdout.write("--- lux-cli output ---\n")
            sys.stdout.write(player_output.read_text(encoding="utf-8", errors="replace"))
    return EXIT_PASSED if passed else EXIT_FAILED


def parse(arguments):
    parser = argparse.ArgumentParser(
        description="Play a stamped clip with lux-cli and check the evidence log.")
    parser.add_argument("--assets", type=pathlib.Path)
    parser.add_argument("--lux-cli", type=pathlib.Path)
    parser.add_argument("--windowed", action="store_true")
    parser.add_argument("--clip")
    parser.add_argument("--output", type=pathlib.Path, required=True)
    parser.add_argument("--expectations", type=pathlib.Path, default=DEFAULT_EXPECTATIONS)
    parser.add_argument("--require", default="")
    parser.add_argument("--allow", action="append", default=[])
    parser.add_argument("--clock-rate-millionths", type=int)
    parser.add_argument("--no-end", action="store_true")
    parser.add_argument("--check-seeks", choices=("all", "last"))
    parser.add_argument("--stream-sequence")
    parser.add_argument("--frames-per-segment", type=int)
    parser.add_argument("--video-switch-max-us", type=int)
    parser.add_argument("--set", action="append", default=[])
    parser.add_argument("--scenario", type=pathlib.Path)
    parser.add_argument("--transport", choices=("file", "http", "http-plain"), default="file")
    parser.add_argument("--require-http-get", action="append", default=[])
    parser.add_argument("--timeout", type=int, default=DEFAULT_TIMEOUT_SECONDS)
    parser.add_argument("--attempts", type=int, default=1)
    parser.add_argument("--from-run", type=pathlib.Path)
    parser.add_argument("--fault", choices=FAULTS)
    parser.add_argument("--expect-failed", default="")
    options = parser.parse_args(arguments)
    if options.stream_sequence is not None:
        try:
            options.stream_sequence = tuple(map(int, options.stream_sequence.split(",")))
        except ValueError:
            parser.error("--stream-sequence needs comma-separated integers")
        if not options.frames_per_segment or options.frames_per_segment < 0:
            parser.error("--stream-sequence needs a positive --frames-per-segment")
    return options


def main(arguments=None):
    try:
        options = parse(arguments)
    except SystemExit as error:
        return EXIT_HARNESS if error.code else EXIT_PASSED
    if options.clip and options.assets is None:
        sys.stderr.write("evidence_playback.py: --assets is needed to play a clip\n")
        return EXIT_HARNESS
    try:
        return run(options)
    except (HarnessError, evidence.EvidenceError, OSError, UnicodeError) as error:
        sys.stderr.write(f"evidence_playback.py: {error}\n")
        return EXIT_HARNESS


if __name__ == "__main__":
    sys.exit(main())
