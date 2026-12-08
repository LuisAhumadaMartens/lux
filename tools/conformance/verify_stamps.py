#!/usr/bin/env python3
import argparse
import os
import subprocess
import sys
import tempfile

import assets
import manifest

STAMPED_TAG = "stamped"
MAX_REPORTED = 5
DEMUXER_FOR = {"dash": "dash"}


class VerifyError(Exception):
    pass


def video_tracks(entry):
    return [track for track in entry["expected"].get("tracks", []) if track["type"] == "video"]


def parse_scale(text):
    try:
        width, height = (int(part) for part in text.lower().split("x"))
    except ValueError as error:
        raise argparse.ArgumentTypeError("expected WIDTHxHEIGHT") from error
    if width < 64 or height < 64:
        raise argparse.ArgumentTypeError("a picture below 64 by 64 has no stamp")
    return width, height


def decode_command(ffmpeg, entry, media, position, scale):
    command = [ffmpeg, "-nostdin", "-v", "error"]
    if entry["protocol"] == "hls":
        command += ["-allowed_extensions", "ALL"]
    filters = []
    if scale is not None:
        filters.append(f"scale={scale[0]}:{scale[1]}")
    filters += ["format=yuv420p", "extractplanes=y"]
    command += ["-i", str(media), "-map", f"0:v:{position}", "-vf", ",".join(filters),
                "-fps_mode", "passthrough", "-f", "rawvideo", "-pix_fmt", "gray", "-"]
    return command


def parse_stamps(text):
    stamps = {}
    for line in text.splitlines():
        parts = line.split()
        if len(parts) != 3 or not all(part.isdigit() for part in parts):
            raise VerifyError(f"the stamp tool printed an unexpected line: {line!r}")
        index, stream, frame = (int(part) for part in parts)
        if index in stamps:
            raise VerifyError(f"the stamp tool printed frame {index} twice")
        stamps[index] = (stream, frame)
    return stamps


def stamp_problems(stamps, stream, frames):
    problems = []
    for index in range(frames):
        if index not in stamps:
            problems.append(f"frame {index} carries no readable stamp")
            continue
        read_stream, read_frame = stamps[index]
        if (read_stream, read_frame) != (stream, index):
            problems.append(f"frame {index} reads stream {read_stream} frame {read_frame}, "
                            f"expected stream {stream} frame {index}")
    extra = sorted(index for index in stamps if index >= frames)
    if extra:
        problems.append(f"{len(extra)} more frames than the {frames} expected, from frame {extra[0]}")
    return problems


def has_demuxer(ffmpeg, name, run=subprocess.run):
    try:
        result = run([ffmpeg, "-hide_banner", "-demuxers"], capture_output=True, text=True,
                     check=False)
    except FileNotFoundError:
        return False
    return any(line.split()[1:2] == [name] for line in result.stdout.splitlines()
               if line[:1] == " ")


def read_back(command, tool, size):
    with tempfile.TemporaryFile() as decoder_errors:
        decoder = subprocess.Popen(command, stdout=subprocess.PIPE, stderr=decoder_errors)
        reader = subprocess.Popen([tool, str(size[0]), str(size[1])], stdin=decoder.stdout,
                                  stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        decoder.stdout.close()
        output, reader_errors = reader.communicate()
        decoded = decoder.wait()
        decoder_errors.seek(0)
        decoder_text = decoder_errors.read().decode("utf-8", "replace").strip()
    if reader.returncode not in (0, 1):
        raise VerifyError(f"the stamp tool exited with {reader.returncode}: "
                          f"{reader_errors.strip()}")
    if decoded != 0:
        raise VerifyError(f"the decoder exited with {decoded}: {decoder_text}")
    return parse_stamps(output)


def verify_entry(entry, media, ffmpeg, tool, scale=None):
    tracks = video_tracks(entry)
    if not tracks:
        raise VerifyError("the entry has no video track")
    problems = []
    for position, track in enumerate(tracks):
        if "frames" not in track:
            raise VerifyError(f"video track {position} declares no frame count")
        size = scale or (track["width"], track["height"])
        stamps = read_back(decode_command(ffmpeg, entry, media, position, scale), tool, size)
        problems += [f"video track {position}: {problem}"
                     for problem in stamp_problems(stamps, position, track["frames"])]
    return problems


def parser():
    result = argparse.ArgumentParser(
        description="Decode stamped conformance clips and read every frame stamp back.")
    result.add_argument("--tool", required=True, help="the frame_stamp_tool executable")
    result.add_argument("--ffmpeg", default=os.environ.get("FFMPEG", "ffmpeg"))
    result.add_argument("--manifest", default=str(manifest.DEFAULT_MANIFEST))
    result.add_argument("--cache", help="cache directory (default: $LUX_ASSET_CACHE)")
    result.add_argument("--ids", help="comma-separated entry ids")
    result.add_argument("--scale", type=parse_scale,
                        help="scale every picture to WIDTHxHEIGHT before reading it")
    return result


def run(argv, environ=None, out=None):
    environ = dict(os.environ if environ is None else environ)
    out = out or (lambda message: print(message))
    args = parser().parse_args(argv)
    ids = [item for item in (args.ids or "").split(",") if item]
    try:
        document = manifest.load(args.manifest)
        selected = manifest.select(document["entries"], [STAMPED_TAG], ids)
    except manifest.ManifestError as error:
        out(str(error))
        return 2
    if not selected:
        out("no stamped entries match the selection")
        return 2
    cache = assets.Cache(args.cache or assets.default_cache(environ))
    fetcher = assets.Fetcher(cache, assets.Network(offline=True), environ, log=out)
    status = 0
    for entry in selected:
        name = DEMUXER_FOR.get(entry["protocol"])
        if name and not has_demuxer(args.ffmpeg, name):
            out(f"{entry['id']}: unavailable: {args.ffmpeg} has no {name} demuxer")
            status = status or assets.UNAVAILABLE
            continue
        try:
            path, _ = fetcher.fetch(entry)
            problems = verify_entry(entry, path, args.ffmpeg, args.tool, args.scale)
        except (assets.AssetError, VerifyError) as error:
            out(f"{entry['id']}: FAILED: {error}")
            status = 1
            continue
        if problems:
            out(f"{entry['id']}: FAILED:")
            for problem in problems[:MAX_REPORTED]:
                out(f"  {problem}")
            if len(problems) > MAX_REPORTED:
                out(f"  and {len(problems) - MAX_REPORTED} more")
            status = 1
            continue
        frames = ", ".join(str(track["frames"]) for track in video_tracks(entry))
        where = f" at {args.scale[0]}x{args.scale[1]}" if args.scale else ""
        out(f"{entry['id']}: every stamp reads back{where} ({frames} frames)")
    return status


if __name__ == "__main__":
    sys.exit(run(sys.argv[1:]))
