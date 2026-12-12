import os
import pathlib
import subprocess
import sys
import tempfile
import urllib.parse
import urllib.request

from evidence_playback import LoopbackServer

SOURCE = "https://livesim.dashif.org/vod/testpic_2s/Manifest_stpp.mpd"
TEST_FILTER = "DashStppWindowConformance.PlaysAuthoredCaptionsAtTheirMediaTimes"


def fetch(path, limit):
    with urllib.request.urlopen(urllib.parse.urljoin(SOURCE, path), timeout=10) as stream:
        payload = stream.read(limit + 1)
    if not payload or len(payload) > limit:
        raise ValueError(f"Unexpected byte count for {path}: {len(payload)}")
    return payload


def stage_clip(directory):
    manifest = fetch(SOURCE, 64 * 1024)
    duration = b'mediaPresentationDuration="PT1H"'
    if manifest.count(duration) != 1:
        raise ValueError("Unexpected DASH-IF stpp manifest duration")
    (directory / "stream.mpd").write_bytes(
        manifest.replace(duration, b'mediaPresentationDuration="PT6S"'))
    for representation in ("A48", "V300", "S1"):
        (directory / representation).mkdir()
        for name in ("init.mp4", "1.m4s", "2.m4s", "3.m4s"):
            path = f"{representation}/{name}"
            (directory / path).write_bytes(fetch(path, 512 * 1024))


def main(test_binary):
    if os.environ.get("LUX_RUN_REMOTE_DASH_PLAYBACK") != "1":
        print("Set LUX_RUN_REMOTE_DASH_PLAYBACK=1 to play published DASH vectors")
        return 77
    with tempfile.TemporaryDirectory(prefix="lux-dash-stpp-") as temp:
        directory = pathlib.Path(temp)
        stage_clip(directory)
        with LoopbackServer(directory) as server:
            environment = dict(os.environ, LUX_DASH_STPP_TEST_URL=server.url("stream.mpd"))
            if sys.platform == "linux":
                environment.setdefault("SDL_AUDIO_DRIVER", "dummy")
            return subprocess.run(
                [test_binary, f"--gtest_filter={TEST_FILTER}",
                 "--gtest_fail_if_no_test_selected"],
                env=environment, timeout=35, check=False).returncode


if __name__ == "__main__":
    try:
        sys.exit(main(sys.argv[1]))
    except (OSError, ValueError, subprocess.TimeoutExpired) as error:
        sys.exit(str(error))
