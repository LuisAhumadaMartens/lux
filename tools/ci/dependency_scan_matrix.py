import argparse
import json
import os


UNIX = [
    {"id": triplet, "triplet": triplet, "host": "arm64-osx", "runner": "macos-26",
     "features": ""}
    for triplet in ("arm64-ios-lux", "arm64-ios-simulator-lux", "arm64-tvos-lux",
                    "arm64-tvos-simulator-lux")
] + [
    {"id": "x64-linux", "triplet": "x64-linux", "host": "x64-linux",
     "runner": "ubuntu-26.04", "features": "desktop tests"},
    *[{"id": triplet, "triplet": triplet, "host": "x64-linux",
       "runner": "ubuntu-26.04", "features": "tests", "wasm": True}
      for triplet in ("wasm32-emscripten", "wasm32-emscripten-threaded")],
]

EXTENDED_UNIX = [
    {"id": "x64-osx-patent-free", "triplet": "x64-osx", "host": "x64-osx",
     "runner": "macos-26-intel", "features": "desktop tests patent-free-ffmpeg"},
    {"id": "arm64-osx-asan", "triplet": "arm64-osx-asan", "host": "arm64-osx",
     "runner": "macos-26", "features": "desktop tests"},
    {"id": "arm64-linux", "triplet": "arm64-linux", "host": "arm64-linux",
     "runner": "ubuntu-26.04-arm", "features": "desktop tests"},
    {"id": "x64-linux-asan-fuzz", "triplet": "x64-linux-asan", "host": "x64-linux",
     "runner": "ubuntu-26.04", "features": "tests decoder-fuzz", "clang": True},
    {"id": "x64-linux-tsan", "triplet": "x64-linux-tsan", "host": "x64-linux",
     "runner": "ubuntu-26.04", "features": "desktop tests", "clang": True},
]

WINDOWS = [{"id": "x64-windows-clang", "triplet": "x64-windows-clang",
            "features": "tests"}]
EXTENDED_WINDOWS = [{"id": "x64-windows-clang-desktop", "triplet": "x64-windows-clang",
                     "features": "desktop tests"}]


def matrices(extended):
    return ({"include": UNIX + (EXTENDED_UNIX if extended else [])},
            {"include": WINDOWS + (EXTENDED_WINDOWS if extended else [])})


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--extended", action="store_true")
    args = parser.parse_args()
    unix, windows = matrices(args.extended)
    with open(os.environ["GITHUB_OUTPUT"], "a", encoding="utf-8") as output:
        for name, value in (("unix", unix), ("windows", windows)):
            output.write(f"{name}={json.dumps(value, separators=(',', ':'))}\n")


if __name__ == "__main__":
    main()
