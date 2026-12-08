import pathlib
import subprocess
import sys
import tempfile


def run(executable, arguments, timeout=120):
    try:
        return subprocess.run(
            [executable, "--headless", *arguments],
            capture_output=True,
            text=True,
            check=False,
            timeout=timeout,
        )
    except subprocess.TimeoutExpired:
        raise SystemExit(f"{arguments}: the run did not end") from None


def stats(result):
    values = {}
    for line in result.stdout.splitlines():
        key, _, value = line.partition("=")
        values[key] = value
    return values


def expect(condition, message, result):
    if not condition:
        raise SystemExit(
            f"{message}\nexit {result.returncode}\nstdout:\n{result.stdout}\n"
            f"stderr:\n{result.stderr}")


def write(directory, name, text):
    path = pathlib.Path(directory) / name
    path.write_text(text, encoding="utf-8")
    return str(path)


def main():
    executable = str(pathlib.Path(sys.argv[1]).resolve())
    clip = str(pathlib.Path(sys.argv[2]).resolve())
    generator = str(pathlib.Path(sys.argv[3]).resolve())
    with tempfile.TemporaryDirectory(prefix="lux-cli-scenario-") as directory:
        mixed = write(directory, "mixed.json", """{"schema":1,"steps":[
  {"do":"play"},
  {"after":{"event":"playing"},"do":"seek","target_us":1500000},
  {"after":{"event":"seeked"},"do":"rate","rate":2.0},
  {"after":{"ms":100},"do":"pause"},
  {"after":{"ms":100},"do":"play"}
]}""")
        result = run(executable, ["--stats", "--scenario", mixed, clip])
        expect(result.returncode == 0, "seek, rate and pause scenario", result)
        expect(float(stats(result)["timeupdate_last_seconds"]) > 1.9,
               "the scenario did not play to the end", result)

        backwards = write(directory, "backwards.json", """{"schema":1,"steps":[
  {"do":"play"},
  {"after":{"position_us":1000000},"do":"seek","target_us":100000}
]}""")
        result = run(executable, ["--stats", "--scenario", backwards, clip])
        expect(result.returncode == 0, "backwards seek scenario", result)
        expect(stats(result)["timeupdate_monotonic"] == "false",
               "the seek back did not move the position back", result)

        early = write(directory, "quit.json", """{"schema":1,"steps":[
  {"do":"play"},
  {"after":{"position_us":500000},"do":"quit"}
]}""")
        result = run(executable, ["--stats", "--scenario", early, clip])
        expect(result.returncode == 0, "quit scenario", result)
        values = stats(result)
        expect(0.5 <= float(values["timeupdate_last_seconds"])
               < float(values["duration_seconds"]) - 0.2,
               "quit did not end playback early", result)

        unknown = write(directory, "unknown.json", """{"schema":1,"steps":[
  {"do":"play"},
  {"do":"jump"}
]}""")
        result = run(executable, ["--stats", "--scenario", unknown, clip])
        expect(result.returncode == 2, "an unknown action is a usage error", result)
        expect('unknown action "jump"' in result.stderr,
               "the error does not name the action", result)
        expect(result.stdout == "", "playback started", result)

        result = run(executable, ["--scenario", str(pathlib.Path(directory) / "none.json"), clip])
        expect(result.returncode == 2, "a missing scenario file", result)

        result = run(executable, ["--start", "1", "--scenario", mixed, clip])
        expect(result.returncode == 2, "--start with --scenario", result)

        unreached = write(directory, "unreached.json", """{"schema":1,"steps":[
  {"do":"play"},
  {"after":{"position_us":99000000},"do":"quit"}
]}""")
        result = run(executable, ["--scenario", unreached, clip])
        expect(result.returncode == 3, "an unreached step fails", result)
        expect("ended before scenario step 2 of 2" in result.stderr,
               "the failure does not name the step", result)

        refused = write(directory, "refused.json", """{"schema":1,"steps":[
  {"do":"play"},
  {"do":"select_audio","index":9}
]}""")
        result = run(executable, ["--scenario", refused, clip])
        expect(result.returncode == 3, "a missing track fails", result)
        expect("no audio track 9" in result.stderr, "the missing track is not named", result)

        for variant in ([], ["--storm"], ["--mode", "fast"]):
            command = [sys.executable, generator, "--seed", "1", "--count", "200",
                       "--duration-us", "1000000", *variant]
            first = subprocess.run(command, capture_output=True, text=True, check=True)
            second = subprocess.run(command, capture_output=True, text=True, check=True)
            expect(first.stdout == second.stdout, "the generator is not deterministic", first)
            seeks = write(directory, "seeks.json", first.stdout)
            result = run(executable, ["--scenario", seeks, clip])
            expect(result.returncode == 0, f"generated scenario {variant}", result)


if __name__ == "__main__":
    main()
