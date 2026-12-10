import ctypes
import re
import subprocess
import sys
from pathlib import Path

VIDEOTOOLBOX = "/System/Library/Frameworks/VideoToolbox.framework/VideoToolbox"
CODECS = {
    "h264": (b"avc1", "h264_high_bframes.mp4"),
    "hevc": (b"hvc1", "hevc_main_bframes.mp4"),
}
SUMMARY = re.compile(
    r"video decoder (?P<decoder>\S+) \(hardware\): "
    r"frames cpu=(?P<cpu>\d+) imported=(?P<imported>\d+) "
    r"mapped=(?P<mapped>\d+) refused=(?P<refused>\d+)"
)
SKIPPED = 77


def hardware_decodes(fourcc):
    library = ctypes.CDLL(VIDEOTOOLBOX)
    library.VTIsHardwareDecodeSupported.argtypes = [ctypes.c_uint32]
    library.VTIsHardwareDecodeSupported.restype = ctypes.c_ubyte
    return library.VTIsHardwareDecodeSupported(int.from_bytes(fourcc, "big")) != 0


def main():
    executable, fixtures, codec = sys.argv[1], Path(sys.argv[2]), sys.argv[3]
    fourcc, clip = CODECS[codec]
    if not hardware_decodes(fourcc):
        print(f"VideoToolbox has no hardware {codec} decoder")
        return SKIPPED
    result = subprocess.run(
        [
            executable,
            "--headless",
            "--stats",
            "--set",
            "decode.prefer_hardware=always",
            str(fixtures / clip),
        ],
        capture_output=True,
        text=True,
        check=False,
        timeout=60,
    )
    sys.stdout.write(result.stdout)
    sys.stderr.write(result.stderr)
    if result.returncode != 0:
        print(f"lux-cli exited with {result.returncode}", file=sys.stderr)
        return 1
    if "duration_seconds=2.000" not in result.stdout or (
        "timeupdate_last_seconds=2.000" not in result.stdout
    ):
        print("the clip did not play to its end", file=sys.stderr)
        return 1
    summary = SUMMARY.search(result.stderr)
    if summary is None:
        print("the run printed no hardware decode summary", file=sys.stderr)
        return 1
    if summary["decoder"] != f"videotoolbox.{codec}":
        print(f"unexpected decoder {summary['decoder']}", file=sys.stderr)
        return 1
    if int(summary["mapped"]) == 0 or int(summary["imported"]) != 0:
        print("a headless run takes the mapped path only", file=sys.stderr)
        return 1
    if int(summary["cpu"]) != 0 or int(summary["refused"]) != 0:
        print("a hardware run presented other frames", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
