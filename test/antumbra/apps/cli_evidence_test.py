import json
import pathlib
import subprocess
import sys
import tempfile


def run(executable, arguments):
    return subprocess.run(
        [executable, *arguments],
        capture_output=True,
        text=True,
        check=False,
        timeout=60,
    )


def read_log(path):
    return [json.loads(line) for line in path.read_text().splitlines()]


def check_log(checker, log, expectation):
    return subprocess.run(
        [sys.executable, str(checker), "--log", str(log), "--expect", str(expectation)],
        capture_output=True,
        text=True,
        check=False,
        timeout=60,
    )


def main():
    executable = str(pathlib.Path(sys.argv[1]).resolve())
    fixture = str(pathlib.Path(sys.argv[2]).resolve())
    checker = pathlib.Path(sys.argv[3]).resolve()
    with tempfile.TemporaryDirectory(prefix="lux-cli-evidence-") as directory:
        root = pathlib.Path(directory)
        expectation = root / "expect.json"
        expectation.write_text(json.dumps({"schema": 1, "require": ["C0"]}))

        log = root / "play.jsonl"
        result = run(executable, ["--headless", "--evidence", str(log), fixture])
        if result.returncode != 0:
            raise SystemExit(f"play: exit {result.returncode}\n{result.stderr}")
        records = read_log(log)
        if records[0] != {"schema": 1, "kind": "header", "producer": "umbra"}:
            raise SystemExit(f"first line is not the header: {records[0]}")
        events = [r["event"] for r in records if r["kind"] == "media_event"]
        for name in ("loadstart", "loadedmetadata", "canplay", "playing", "ended"):
            if name not in events:
                raise SystemExit(f"no {name} record in {events}")
        if events.index("loadstart") > events.index("ended"):
            raise SystemExit("ended comes before loadstart")
        if not any(r["kind"] == "port_attached" for r in records):
            raise SystemExit("the port wrote no record")
        if any(r["kind"] == "lost" for r in records):
            raise SystemExit("the log lost records")
        for text in (fixture, "file://", "http"):
            if text in log.read_text():
                raise SystemExit(f"the log contains {text}")
        verdict = check_log(checker, log, expectation)
        if verdict.returncode != 0:
            raise SystemExit(f"checker: {verdict.stdout}{verdict.stderr}")

        started = root / "start.jsonl"
        result = run(
            executable,
            ["--headless", "--start", "0.5", "--evidence", str(started), fixture],
        )
        if result.returncode != 0:
            raise SystemExit(f"start: exit {result.returncode}\n{result.stderr}")
        seeks = [r for r in read_log(started) if r["kind"] == "seek"]
        if len(seeks) != 1 or seeks[0]["target_us"] != 500000:
            raise SystemExit(f"the start position is not one seek record: {seeks}")
        if seeks[0]["mode"] != "accurate" or seeks[0]["resolved_us"] != 500000:
            raise SystemExit(f"unexpected seek record: {seeks[0]}")

        scenario = root / "seek.json"
        scenario.write_text(
            json.dumps(
                {
                    "schema": 1,
                    "steps": [
                        {"after": {"event": "loadedmetadata"}, "do": "play"},
                        {
                            "after": {"position_us": 300000},
                            "do": "seek",
                            "target_us": 1003000,
                            "mode": "accurate",
                        },
                    ],
                }
            )
        )
        onset_expectation = root / "onset.json"
        onset_expectation.write_text(json.dumps({"schema": 1, "require": ["C0", "C8"]}))
        mid_frame = root / "mid_frame.jsonl"
        result = run(
            executable,
            ["--headless", "--scenario", str(scenario), "--evidence", str(mid_frame), fixture],
        )
        if result.returncode != 0:
            raise SystemExit(f"mid-frame seek: exit {result.returncode}\n{result.stderr}")
        verdict = check_log(checker, mid_frame, onset_expectation)
        if verdict.returncode != 0:
            raise SystemExit(f"audio onset after a mid-frame seek: {verdict.stdout}{verdict.stderr}")

        missing = root / "missing" / "out.jsonl"
        result = run(executable, ["--headless", "--evidence", str(missing), fixture])
        if result.returncode != 2 or "evidence" not in result.stderr:
            raise SystemExit(f"unwritable path: exit {result.returncode}\n{result.stderr}")
        if "load requested" in result.stderr:
            raise SystemExit("playback started before the path was checked")

        failed = root / "failed.jsonl"
        result = run(
            executable,
            ["--headless", "--evidence", str(failed), "custom-scheme://media"],
        )
        if result.returncode != 14:
            raise SystemExit(f"failure: exit {result.returncode}\n{result.stderr}")
        records = read_log(failed)
        if records[0]["kind"] != "header" or not any(
            r["kind"] == "media_event" and r["event"] == "error" for r in records
        ):
            raise SystemExit(f"a failed run left no error record: {records}")
        verdict = check_log(checker, failed, expectation)
        if verdict.returncode != 0:
            raise SystemExit(f"checker on failed run: {verdict.stdout}{verdict.stderr}")


if __name__ == "__main__":
    main()
