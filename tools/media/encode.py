#!/usr/bin/env python3
import argparse
import hashlib
import json
import os
import pathlib
import re
import subprocess
import sys
from fractions import Fraction

import colour
import ladder
import manifests


BASE_URL = "https://media.lux.cat/v1/"
SEGMENT_SECONDS = 2
CATALOGUE = pathlib.Path(__file__).with_name("clips.json")
CLIP_ID = re.compile(r"[a-z0-9]+(-[a-z0-9]+)*")
TRANSFERS = {"smpte2084": "pq", "arib-std-b67": "hlg"}
COLOURS = {"sdr": ("bt709", "bt709", "bt709"),
           "pq": ("bt2020", "smpte2084", "bt2020nc"),
           "hlg": ("bt2020", "arib-std-b67", "bt2020nc")}
SPEEDS = {"final": {"hevc": "slow", "av1": "5", "h264": "slow"},
          "draft": {"hevc": "ultrafast", "av1": "12", "h264": "ultrafast"}}
MASTERING_X265 = ("master-display=G(13250,34500)B(7500,3000)R(34000,16000)"
                  "WP(15635,16450)L(10000000,1)", "max-cll=1000,400")
MASTERING_SVT = ("mastering-display=G(0.265,0.690)B(0.150,0.060)R(0.680,0.320)"
                 "WP(0.3127,0.3290)L(1000,0.0001)", "content-light=1000,400")
CONTENT_TYPES = {".m3u8": "application/vnd.apple.mpegurl", ".mpd": "application/dash+xml",
                 ".m4s": "video/iso.segment", ".mp4": "video/mp4",
                 ".json": "application/json"}


class MediaError(Exception):
    pass


def parse_probe(path, data):
    videos = [s for s in data.get("streams", []) if s.get("codec_type") == "video"]
    if not videos:
        raise MediaError(f"{path} has no video stream")
    video = videos[0]
    width, height = video["width"], video["height"]
    dolby_vision = False
    for side in video.get("side_data_list", []):
        if abs(int(side.get("rotation", 0))) % 180 == 90:
            width, height = height, width
        if side.get("side_data_type") == "DOVI configuration record":
            dolby_vision = (side.get("dv_profile") == 8
                            and side.get("dv_bl_signal_compatibility_id") == 4)
            if not dolby_vision:
                raise MediaError(f"{path} carries a Dolby Vision profile other than 8.4")
    fps = Fraction(video.get("r_frame_rate", "0/1"))
    seconds = float(data.get("format", {}).get("duration", 0))
    if fps <= 0 or seconds <= 0:
        raise MediaError(f"{path} has no frame rate or duration")
    transfer = video.get("color_transfer")
    if transfer not in TRANSFERS and video.get("color_primaries") == "bt2020":
        raise MediaError(f"{path} has BT.2020 colours without a PQ or HLG transfer, "
                         "as log footage does; grade it to HDR or SDR first")
    source_range = TRANSFERS.get(transfer, "sdr")
    profile = tuple(video.get(tag) for tag in ("color_primaries", "color_transfer",
                                               "color_space", "color_range"))
    if profile != (*COLOURS[source_range], "tv"):
        if source_range == "sdr":
            raise MediaError(f"{path} needs an SDR master tagged as limited-range BT.709 "
                             "for primaries, transfer and matrix")
        raise MediaError(f"{path} needs an HDR master tagged as limited-range BT.2020 "
                         "with a non-constant-luminance matrix and PQ or HLG transfer")
    return ladder.Master(
        path=str(path), width=width, height=height, fps=fps, seconds=seconds,
        range=source_range, dolby_vision=dolby_vision,
        audio=any(s.get("codec_type") == "audio" for s in data["streams"]))


def probe(ffprobe, path):
    path = pathlib.Path(path).resolve()
    result = subprocess.run(
        [ffprobe, "-v", "error", "-of", "json", "-show_streams", "-show_format", str(path)],
        check=False, capture_output=True, text=True)
    if result.returncode:
        raise MediaError(f"ffprobe cannot read {path}: {result.stderr.strip()}")
    return parse_probe(path, json.loads(result.stdout))


def filter_chain(rendition, source_range, lut_prefix=""):
    fps = f"fps={rendition.fps.numerator}/{rendition.fps.denominator}"
    size = f"{rendition.width}:{rendition.height}"
    primaries, transfer, matrix = COLOURS[rendition.range]
    pixel = "yuv420p" if rendition.range == "sdr" else "yuv420p10le"
    if rendition.range == source_range:
        chain = [fps, f"scale={size}:flags=lanczos", f"format={pixel}"]
    else:
        exact = "accurate_rnd+full_chroma_int"
        out_matrix = "bt709" if rendition.range == "sdr" else "bt2020"
        chain = [
            fps,
            f"scale={size}:flags=lanczos+{exact}:in_color_matrix=bt2020:out_range=pc",
            "format=gbrp16le",
            f"lut3d=file={lut_prefix}{source_range}-{rendition.range}.cube:interp=tetrahedral",
            f"scale=flags={exact}:in_range=pc:out_color_matrix={out_matrix}:out_range=tv",
            f"format={pixel}",
        ]
    chain.append(f"setparams=color_primaries={primaries}:color_trc={transfer}"
                 f":colorspace={matrix}:range=tv")
    return ",".join(chain)


def gop(rendition):
    return SEGMENT_SECONDS * round(float(rendition.fps))


def rate_options(kbps):
    return ["-maxrate", f"{kbps * 3 // 2}k", "-bufsize", f"{kbps * 2}k"]


def codec_options(rendition, speed, dolby_vision_source=False):
    preset = SPEEDS[speed][rendition.codec]
    length = gop(rendition)
    if rendition.codec == "h264":
        return ["-c:v", "libx264", "-preset", preset, "-profile:v", "high",
                "-b:v", f"{rendition.kbps}k", *rate_options(rendition.kbps),
                "-x264-params", f"keyint={length}:min-keyint={length}:scenecut=0"]
    if rendition.codec == "av1":
        parameters = ["scd=0"]
        if rendition.range == "pq":
            parameters += MASTERING_SVT
        return ["-c:v", "libsvtav1", "-preset", preset, "-crf", "30",
                "-maxrate", f"{rendition.kbps}k", "-bufsize", f"{rendition.kbps * 2}k",
                "-g", str(length), "-svtav1-params", ":".join(parameters),
                *(["-dolbyvision", "0"] if dolby_vision_source else [])]
    parameters = ["log-level=error", f"keyint={length}", f"min-keyint={length}",
                  "scenecut=0", "open-gop=0"]
    if rendition.range == "pq":
        parameters += ["hdr10=1", *MASTERING_X265]
    if rendition.kind == "reference":
        rate = ["-crf", "10", "-maxrate", f"{rendition.kbps}k",
                "-bufsize", f"{rendition.kbps * 2}k"]
    else:
        rate = ["-b:v", f"{rendition.kbps}k", *rate_options(rendition.kbps)]
    options = ["-c:v", "libx265", "-preset", preset, *rate, "-tag:v", "hvc1",
               "-x265-params", ":".join(parameters)]
    if dolby_vision_source:
        options += ["-dolbyvision", "1" if rendition.dolby_vision else "0"]
    if rendition.dolby_vision:
        options += ["-strict", "unofficial"]
    return options


def command(ffmpeg, rendition, master, speed, output, lut_prefix=""):
    result = [ffmpeg, "-nostdin", "-hide_banner", "-loglevel", "error", "-y",
              "-i", master.path]
    audio = ["-c:a", "aac", "-b:a", f"{ladder.AUDIO_KBPS}k", "-ar", "48000", "-ac", "2"]
    if rendition.kind == "audio":
        result += ["-map", "0:a:0", "-vn", *audio]
    else:
        result += ["-map", "0:v:0", "-vf", filter_chain(rendition, master.range, lut_prefix),
                   *codec_options(rendition, speed, master.dolby_vision)]
        if rendition.kind != "video" and master.audio:
            result += ["-map", "0:a:0", *audio]
    result += ["-sn", "-dn", "-map_metadata", "-1", "-map_chapters", "-1",
               "-avoid_negative_ts", "disabled"]
    if rendition.kind in ("video", "audio"):
        result += ["-f", "hls", "-hls_time", str(SEGMENT_SECONDS), "-hls_playlist_type", "vod",
                   "-hls_flags", "independent_segments", "-hls_segment_type", "fmp4",
                   "-hls_fmp4_init_filename", "init.mp4",
                   "-hls_segment_filename", "seg_%05d.m4s"]
    else:
        result += ["-movflags", "+faststart"]
    return result + [output]


def location(rendition):
    if rendition.kind == "video":
        return f"video/{rendition.name}", "index.m3u8"
    if rendition.kind == "audio":
        return f"audio/{rendition.name}", "index.m3u8"
    return "files", f"{rendition.name}.mp4"


def write_luts(work, renditions, masters):
    needed = {(masters[r.master].range, r.range) for r in renditions
              if r.kind != "audio" and r.range != masters[r.master].range}
    for source, target in sorted(needed):
        (work / f"{source}-{target}.cube").write_text(colour.cube(source, target),
                                                      encoding="utf-8")


def complete_output(output, rendition, ffprobe):
    if not output.is_file() or output.stat().st_size == 0:
        return False
    if rendition.kind in ("video", "audio"):
        playlist = manifests.parse_playlist(output.read_text("utf-8"))
        for name in (playlist.init, *playlist.segments):
            path = output.parent / name
            if not path.is_file() or path.stat().st_size == 0:
                return False
    elif rendition.dolby_vision and not probe(ffprobe, output).dolby_vision:
        raise MediaError(f"the encoder dropped the Dolby Vision metadata of {rendition.name}")
    return True


def encode(ffmpeg, ffprobe, rendition, master, speed, clip_directory, work):
    folder, name = location(rendition)
    directory = clip_directory / folder
    directory.mkdir(parents=True, exist_ok=True)
    prefix = pathlib.Path(os.path.relpath(work, directory)).as_posix() + "/"
    invocation = command(ffmpeg, rendition, master, speed, name, prefix)
    source = pathlib.Path(master.path).stat()
    table = work / f"{master.range}-{rendition.range}.cube"
    digest = (hashlib.sha256(table.read_bytes()).hexdigest()
              if rendition.range not in ("", master.range) else "")
    stamp = json.dumps([invocation, source.st_size, source.st_mtime_ns, digest])
    stamp_file = work / f"{rendition.kind}-{rendition.name}.json"
    output = directory / name
    if stamp_file.is_file() and stamp_file.read_text("utf-8") == stamp:
        try:
            if complete_output(output, rendition, ffprobe):
                return
        except (MediaError, OSError, ValueError, IndexError):
            pass
    stamp_file.unlink(missing_ok=True)
    print(f"encoding {folder}/{name}", flush=True)
    environment = dict(os.environ, SVT_LOG="1")
    if subprocess.run(invocation, cwd=directory, env=environment, check=False).returncode:
        raise MediaError(f"ffmpeg failed for {rendition.name}")
    if not complete_output(output, rendition, ffprobe):
        raise MediaError(f"ffmpeg produced incomplete output for {rendition.name}")
    stamp_file.write_text(stamp, encoding="utf-8")


def read_track(clip_directory, rendition):
    folder, name = location(rendition)
    directory = clip_directory / folder
    playlist = manifests.parse_playlist((directory / name).read_text("utf-8"))
    codecs, dolby_vision = manifests.codec_strings((directory / playlist.init).read_bytes())
    if rendition.dolby_vision and not dolby_vision:
        raise MediaError(f"the encoder dropped the Dolby Vision metadata of {rendition.name}")
    return manifests.Track(
        name=rendition.name, kind=rendition.kind, codec=rendition.codec,
        range=rendition.range, width=rendition.width, height=rendition.height,
        fps=rendition.fps, codecs=codecs, dolby_vision=dolby_vision, playlist=playlist,
        sizes=tuple((directory / segment).stat().st_size for segment in playlist.segments))


def manifest_sets(renditions, tracks):
    videos = [(r.tier, track) for r, track in zip(renditions, tracks) if r.kind == "video"]
    sets = {"": [track for tier, track in videos if tier == 60]}
    if any(tier > 60 for tier, _ in videos):
        sets["-hfr"] = [track for _, track in videos]
    for _, track in videos:
        sets.setdefault(f"-{track.codec}-{track.range}", []).append(track)
    return sets


def package(clip_directory, renditions, entry, seconds):
    segmented = [r for r in renditions if r.kind in ("video", "audio")]
    tracks = [read_track(clip_directory, r) for r in segmented]
    audios = [track for track in tracks if track.kind == "audio"]
    written = []
    hls, dash = [], []
    for suffix, videos in manifest_sets(segmented, tracks).items():
        for name, text, names in ((f"master{suffix}.m3u8", manifests.hls_master(videos, audios), hls),
                                  (f"manifest{suffix}.mpd", manifests.dash_mpd(videos, audios), dash)):
            (clip_directory / name).write_text(text, encoding="utf-8")
            names.append(name)
            written.append(name)
    for track in tracks:
        written += [f"{track.directory}/{item}" for item in
                    ("index.m3u8", track.playlist.init, *track.playlist.segments)]
    files = [f"files/{r.name}.mp4" for r in renditions if r.kind in ("progressive", "reference")]
    objects = [[name, (clip_directory / name).stat().st_size] for name in written + files]
    clip = {"id": entry["id"], "title": entry["title"], "credit": entry["credit"],
            "licence": entry["licence"], "seconds": round(seconds, 3),
            "hls": hls, "dash": dash, "files": files,
            "bytes": sum(size for _, size in objects), "objects": objects}
    (clip_directory / "clip.json").write_text(json.dumps(clip, indent=2) + "\n", encoding="utf-8")
    return clip


def write_index(root):
    clips = [json.loads(path.read_text("utf-8")) for path in sorted(root.glob("v1/*/clip.json"))]
    uploads = []
    for clip in clips:
        objects = clip.pop("objects") + [["clip.json",
                                          (root / "v1" / clip["id"] / "clip.json").stat().st_size]]
        uploads += [(f"v1/{clip['id']}/{name}", size) for name, size in objects]
    index = root / "v1" / "index.json"
    index.write_text(json.dumps({"base": BASE_URL, "clips": clips}, indent=2) + "\n",
                     encoding="utf-8")
    uploads.append(("v1/index.json", index.stat().st_size))
    lines = [f"{name}\t{CONTENT_TYPES[pathlib.PurePosixPath(name).suffix]}\t{size}"
             for name, size in uploads]
    (root / "upload.tsv").write_text("\n".join(lines) + "\n", encoding="utf-8")
    return sum(size for _, size in uploads)


def catalogue_entry(clip, path=CATALOGUE):
    if not CLIP_ID.fullmatch(clip):
        raise MediaError("a clip identifier holds lower-case letters, digits and hyphens")
    for entry in json.loads(path.read_text("utf-8"))["clips"]:
        if entry["id"] == clip:
            return entry
    raise MediaError(f"{clip} is not listed in {path.name}")


def build(args):
    entry = catalogue_entry(args.clip)
    masters = [probe(args.ffprobe, path) for path in args.master]
    renditions, dropped, total = ladder.plan(
        masters, round(args.budget_gb * 1e9), tuple(args.rungs))
    for rendition in renditions:
        print(f"{rendition.kind:11} {rendition.name:26} {rendition.width}x{rendition.height} "
              f"{float(rendition.fps):7.3f} fps {rendition.kbps:6} kbit/s")
    if dropped:
        print("left out to fit the budget: " + ", ".join(dropped))
    print(f"estimated size: {total / 1e9:.2f} GB")
    if args.out is None:
        return 0
    root = args.out.resolve()
    clip_directory = root / "v1" / entry["id"]
    work = root / "work" / entry["id"]
    work.mkdir(parents=True, exist_ok=True)
    clip_directory.mkdir(parents=True, exist_ok=True)
    write_luts(work, renditions, masters)
    for rendition in renditions:
        encode(args.ffmpeg, args.ffprobe, rendition, masters[rendition.master], args.speed,
               clip_directory, work)
    clip = package(clip_directory, renditions, entry, masters[0].seconds)
    stored = write_index(root)
    print(f"{entry['id']}: {clip['bytes'] / 1e9:.3f} GB; all clips: {stored / 1e9:.3f} GB")
    return 0


def render_commands(args):
    renderer = [str(args.renderer.resolve()), "--width", str(args.width), "--height",
                str(args.height), "--fps", str(args.fps), "--seconds", str(args.seconds)]
    encoder = [args.ffmpeg, "-nostdin", "-hide_banner", "-loglevel", "error", "-y",
               "-f", "rawvideo", "-pix_fmt", "rgb48le", "-s", f"{args.width}x{args.height}",
               "-r", str(args.fps), "-i", "-", "-vf",
               "scale=out_color_matrix=bt2020:out_range=tv:flags=accurate_rnd+full_chroma_int,"
               "format=yuv422p10le,setparams=color_primaries=bt2020:color_trc=smpte2084"
               ":colorspace=bt2020nc:range=tv",
               "-c:v", "prores_ks", "-profile:v", "3", str(args.out.resolve())]
    return renderer, encoder


def render(args):
    renderer, encoder = render_commands(args)
    with subprocess.Popen(renderer, stdout=subprocess.PIPE) as source:
        sink = subprocess.run(encoder, stdin=source.stdout, check=False)
        source.stdout.close()
    if source.returncode or sink.returncode:
        raise MediaError("the render failed")
    return 0


def parser():
    result = argparse.ArgumentParser(description="Build the sample videos for media.lux.cat")
    result.add_argument("--ffmpeg", default="ffmpeg")
    result.add_argument("--ffprobe", default="ffprobe")
    commands = result.add_subparsers(dest="command", required=True)
    draw = commands.add_parser("render", help="render the code-drawn clip to a ProRes master")
    draw.add_argument("--renderer", type=pathlib.Path, required=True)
    draw.add_argument("--out", type=pathlib.Path, required=True)
    draw.add_argument("--width", type=int, default=3840)
    draw.add_argument("--height", type=int, default=2160)
    draw.add_argument("--fps", type=int, default=120)
    draw.add_argument("--seconds", type=int, default=30)
    draw.set_defaults(run=render)
    for name, help_text in (("plan", "print the ladder and its size"),
                            ("build", "encode and package one clip")):
        sub = commands.add_parser(name, help=help_text)
        sub.add_argument("--clip", required=True)
        sub.add_argument("--master", action="append", required=True,
                         help="repeat for extra frame rates; the first is preferred")
        sub.add_argument("--budget-gb", type=float,
                         default=ladder.DEFAULT_BUDGET_BYTES / 1e9)
        sub.add_argument("--rungs", type=int, nargs="+", default=list(ladder.RUNGS))
        sub.add_argument("--speed", choices=SPEEDS, default="final")
        if name == "build":
            sub.add_argument("--out", type=pathlib.Path, required=True)
        sub.set_defaults(run=build, out=None)
    return result


def main(argv=None):
    args = parser().parse_args(argv)
    try:
        return args.run(args)
    except (MediaError, ValueError, OSError) as error:
        print(f"encode: {error}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
