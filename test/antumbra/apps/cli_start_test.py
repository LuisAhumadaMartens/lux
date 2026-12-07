import pathlib
import shutil
import subprocess
import sys
import tempfile


def test_colon_slash_paths(executable, fixtures):
    if sys.platform == "win32":
        return
    with tempfile.TemporaryDirectory(prefix="lux-cli-colon-path-", dir=".") as directory:
        root = pathlib.Path(directory).resolve()
        for component in ("nested:", "1invalid:", "+invalid:", "in_valid:", ":", "Z9+.-:"):
            (root / component).mkdir()
            shutil.copyfile(
                fixtures / "progressive_faststart.mp4",
                root / component / "fixture.mp4",
            )
        sources = (
            f"{root}/nested://fixture.mp4",
            "./nested://fixture.mp4",
            "1invalid://fixture.mp4",
            "+invalid://fixture.mp4",
            "in_valid://fixture.mp4",
            "://fixture.mp4",
        )
        for source in sources:
            result = subprocess.run(
                [executable, "--headless", source],
                cwd=root,
                capture_output=True,
                text=True,
                check=False,
                timeout=30,
            )
            if result.returncode != 0:
                raise SystemExit(
                    f"{source}: exit {result.returncode}\n{result.stderr}"
                )
        result = subprocess.run(
            [executable, "--headless", "Z9+.-://fixture.mp4"],
            cwd=root,
            capture_output=True,
            text=True,
            check=False,
            timeout=30,
        )
        if result.returncode != 14 or "LUX-4001" not in result.stderr:
            raise SystemExit(
                f"unsupported scheme: exit {result.returncode}\n{result.stderr}"
            )


def main():
    executable = str(pathlib.Path(sys.argv[1]).resolve())
    fixtures = pathlib.Path(sys.argv[2]).resolve()
    for name in (
        "progressive_faststart.mp4",
        "progressive_moov_end.mp4",
        "h264_aac.ts",
        "webm_vp8_vorbis.webm",
    ):
        fixture = str(fixtures / name)
        for options in ([], ["--start", "0.5"]):
            try:
                result = subprocess.run(
                    [executable, "--headless", *options, fixture],
                    capture_output=True,
                    text=True,
                    check=False,
                    timeout=30,
                )
            except subprocess.TimeoutExpired:
                raise SystemExit(f"{name} {options}: playback did not end") from None
            if result.returncode != 0:
                raise SystemExit(
                    f"{name} {options}: exit {result.returncode}\n{result.stderr}"
                )

    with tempfile.TemporaryDirectory(prefix="lux-cli-dash-path-") as directory:
        shutil.copyfile(
            fixtures / "progressive_faststart.mp4",
            pathlib.Path(directory) / "-fixture.mp4",
        )
        try:
            result = subprocess.run(
                [executable, "--headless", "--start", "0.5", "--", "-fixture.mp4"],
                cwd=directory,
                capture_output=True,
                text=True,
                check=False,
                timeout=30,
            )
        except subprocess.TimeoutExpired:
            raise SystemExit("dash-prefixed path: playback did not end") from None
        if result.returncode != 0:
            raise SystemExit(
                f"dash-prefixed path: exit {result.returncode}\n{result.stderr}"
            )

    test_colon_slash_paths(executable, fixtures)


if __name__ == "__main__":
    main()
