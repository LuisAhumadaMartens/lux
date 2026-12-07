import json
import os
import pathlib
import shutil
import subprocess
import sys
import tempfile


def main():
    executable = pathlib.Path(sys.argv[1]).resolve()
    environment = os.environ.copy()
    if sys.platform == "win32":
        environment["PATH"] = str(executable.parent) + os.pathsep + environment.get("PATH", "")
    with open(sys.argv[2], encoding="utf-8") as source:
        settings = json.load(source)["settings"]
    expected = []
    for key, info in sorted(settings.items()):
        value = info["default"]
        if not isinstance(value, str):
            value = json.dumps(value, ensure_ascii=False)
        expected.append(f"{key}={value}")

    with tempfile.TemporaryDirectory(prefix="lux-cli-settings-") as directory:
        relocated = pathlib.Path(directory) / executable.name
        shutil.copy2(executable, relocated)
        result = subprocess.run(
            [str(relocated), "--list-settings"],
            cwd=directory,
            capture_output=True,
            text=True,
            check=True,
            env=environment,
        )
        if result.stdout.splitlines() != expected:
            raise AssertionError("CLI defaults do not match generated metadata")
        for assignment, message in (
            ("network.http.read_timeout_ms=abc",
             "network.http.read_timeout_ms=abc expects a duration"),
            ("unknown.key=1", "unknown setting: unknown.key"),
        ):
            result = subprocess.run(
                [str(relocated), "--headless", "--set", assignment, "movie.mp4"],
                cwd=directory,
                capture_output=True,
                text=True,
                check=False,
                env=environment,
            )
            if result.returncode != 2 or message not in result.stderr:
                raise AssertionError(
                    f"Unexpected validation result for {assignment}: "
                    f"{result.returncode}: {result.stderr}"
                )


if __name__ == "__main__":
    main()
