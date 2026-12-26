import dataclasses
from fractions import Fraction
from xml.sax.saxutils import quoteattr


CONTAINERS = (b"moov", b"trak", b"mdia", b"minf", b"stbl")
VISUAL_ENTRIES = (b"avc1", b"hvc1", b"hev1", b"av01", b"dvh1")
VISUAL_ENTRY_HEADER = 78
CICP = {"sdr": (1, 1, 1), "pq": (9, 16, 9), "hlg": (9, 18, 9)}
VIDEO_RANGE = {"sdr": "SDR", "pq": "PQ", "hlg": "HLG"}
VIDEO_TIMESCALE = 90000
AUDIO_TIMESCALE = 48000


@dataclasses.dataclass(frozen=True)
class Playlist:
    init: str
    segments: tuple
    durations: tuple


@dataclasses.dataclass(frozen=True)
class Track:
    name: str
    kind: str
    codec: str
    range: str
    width: int
    height: int
    fps: Fraction
    codecs: str
    dolby_vision: str
    playlist: Playlist
    sizes: tuple

    @property
    def directory(self):
        return f"{'audio' if self.kind == 'audio' else 'video'}/{self.name}"

    @property
    def peak_bandwidth(self):
        return max(round(size * 8 / duration)
                   for size, duration in zip(self.sizes, self.playlist.durations))

    @property
    def average_bandwidth(self):
        return round(sum(self.sizes) * 8 / sum(self.playlist.durations))


def parse_playlist(text):
    init = None
    segments = []
    durations = []
    pending = None
    for line in text.splitlines():
        if line.startswith("#EXT-X-MAP:URI="):
            init = line.split('"')[1]
        elif line.startswith("#EXTINF:"):
            pending = float(line[len("#EXTINF:"):].split(",")[0])
        elif line and not line.startswith("#"):
            if pending is None:
                raise ValueError(f"segment {line} has no duration")
            segments.append(line)
            durations.append(pending)
            pending = None
    if init is None or not segments or "#EXT-X-ENDLIST" not in text:
        raise ValueError("not a complete fragmented MP4 media playlist")
    return Playlist(init, tuple(segments), tuple(durations))


def boxes(data):
    offset = 0
    while offset + 8 <= len(data):
        size = int.from_bytes(data[offset:offset + 4], "big")
        kind = data[offset + 4:offset + 8]
        header = 8
        if size == 1:
            size = int.from_bytes(data[offset + 8:offset + 16], "big")
            header = 16
        elif size == 0:
            size = len(data) - offset
        if size < header or offset + size > len(data):
            raise ValueError("truncated MP4 box")
        yield kind, data[offset + header:offset + size]
        offset += size


def sample_entries(data):
    for kind, payload in boxes(data):
        if kind in CONTAINERS:
            yield from sample_entries(payload)
        elif kind == b"stsd":
            yield from boxes(payload[8:])


def hevc_codec(config):
    space = ("", "A", "B", "C")[config[1] >> 6]
    tier = "H" if config[1] & 0x20 else "L"
    profile = config[1] & 0x1F
    compatibility = int(f"{int.from_bytes(config[2:6], 'big'):032b}"[::-1], 2)
    constraints = list(config[6:12])
    while constraints and constraints[-1] == 0:
        constraints.pop()
    parts = ["hvc1", f"{space}{profile}", f"{compatibility:X}", f"{tier}{config[12]}"]
    return ".".join(parts + [f"{value:X}" for value in constraints])


def av1_codec(config):
    profile = config[1] >> 5
    level = config[1] & 0x1F
    tier = "H" if config[2] & 0x80 else "M"
    depth = 12 if config[2] & 0x20 else 10 if config[2] & 0x40 else 8
    return f"av01.{profile}.{level:02d}{tier}.{depth:02d}"


def dolby_vision_codec(config):
    profile = config[2] >> 1
    level = ((config[2] & 1) << 5) | (config[3] >> 3)
    return f"dvh1.{profile:02d}.{level:02d}"


def codec_strings(init):
    for kind, payload in sample_entries(init):
        if kind == b"mp4a":
            return "mp4a.40.2", ""
        if kind not in VISUAL_ENTRIES:
            continue
        configs = dict(boxes(payload[VISUAL_ENTRY_HEADER:]))
        dolby = configs.get(b"dvvC") or configs.get(b"dvcC")
        dolby_vision = dolby_vision_codec(dolby) if dolby else ""
        if b"hvcC" in configs:
            return hevc_codec(configs[b"hvcC"]), dolby_vision
        if b"av1C" in configs:
            return av1_codec(configs[b"av1C"]), dolby_vision
        if b"avcC" in configs:
            return "avc1." + configs[b"avcC"][1:4].hex().upper(), dolby_vision
    raise ValueError("no supported sample entry in the initialisation segment")


def rate_text(fps):
    return f"{float(fps):.3f}"


def hls_master(videos, audios):
    if not videos:
        raise ValueError("a master playlist needs at least one video track")
    lines = ["#EXTM3U", "#EXT-X-VERSION:7", "#EXT-X-INDEPENDENT-SEGMENTS"]
    for audio in audios:
        lines.append(
            '#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID="audio",NAME="Original",DEFAULT=YES,'
            f'AUTOSELECT=YES,CHANNELS="2",URI="{audio.directory}/index.m3u8"')
    for video in videos:
        codecs = [video.codecs] + [audio.codecs for audio in audios]
        extra_peak = sum(audio.peak_bandwidth for audio in audios)
        extra_average = sum(audio.average_bandwidth for audio in audios)
        attributes = [
            f"BANDWIDTH={video.peak_bandwidth + extra_peak}",
            f"AVERAGE-BANDWIDTH={video.average_bandwidth + extra_average}",
            f'CODECS="{",".join(codecs)}"',
            f"RESOLUTION={video.width}x{video.height}",
            f"FRAME-RATE={rate_text(video.fps)}",
            f"VIDEO-RANGE={VIDEO_RANGE[video.range]}",
        ]
        if video.dolby_vision:
            attributes.append(f'SUPPLEMENTAL-CODECS="{video.dolby_vision}/db4h"')
        if audios:
            attributes.append('AUDIO="audio"')
        lines.append("#EXT-X-STREAM-INF:" + ",".join(attributes))
        lines.append(f"{video.directory}/index.m3u8")
    return "\n".join(lines) + "\n"


def timeline(durations, timescale):
    result = []
    elapsed = 0.0
    start = 0
    for duration in durations:
        elapsed += duration
        end = round(elapsed * timescale)
        length = end - start
        if result and result[-1][0] == length:
            result[-1][1] += 1
        else:
            result.append([length, 0])
        start = end
    return result


def representation(track, timescale):
    attributes = [f"id={quoteattr(track.name)}", f"bandwidth=\"{track.peak_bandwidth}\"",
                  f"codecs={quoteattr(track.codecs)}"]
    if track.kind == "video":
        rate = Fraction(track.fps).limit_denominator(1001)
        attributes += [f'width="{track.width}"', f'height="{track.height}"',
                       f'frameRate="{rate.numerator}/{rate.denominator}"']
    if track.dolby_vision:
        attributes += [f'scte214:supplementalCodecs="{track.dolby_vision}"',
                       'scte214:supplementalProfiles="db4h"']
    directory = track.directory
    lines = [
        f"      <Representation {' '.join(attributes)}>",
        f'        <SegmentTemplate timescale="{timescale}" startNumber="0" '
        f'initialization="{directory}/{track.playlist.init}" '
        f'media="{directory}/seg_$Number%05d$.m4s">',
        "          <SegmentTimeline>",
    ]
    for length, repeat in timeline(track.playlist.durations, timescale):
        repeats = f' r="{repeat}"' if repeat else ""
        lines.append(f'            <S d="{length}"{repeats}/>')
    lines += ["          </SegmentTimeline>", "        </SegmentTemplate>",
              "      </Representation>"]
    return lines


def dash_mpd(videos, audios):
    if not videos:
        raise ValueError("a manifest needs at least one video track")
    duration = max(sum(track.playlist.durations) for track in videos + audios)
    target = max(max(track.playlist.durations) for track in videos + audios)
    lines = [
        '<?xml version="1.0" encoding="UTF-8"?>',
        '<MPD xmlns="urn:mpeg:dash:schema:mpd:2011" '
        'xmlns:scte214="urn:scte:dash:scte214-extensions" '
        'profiles="urn:mpeg:dash:profile:isoff-live:2011" type="static" '
        f'mediaPresentationDuration="PT{duration:.3f}S" '
        f'minBufferTime="PT{target:.3f}S">',
        "  <Period>",
    ]
    groups = {}
    for video in videos:
        segments = tuple(tuple(run) for run in timeline(video.playlist.durations, VIDEO_TIMESCALE))
        groups.setdefault((video.codec, video.range, segments), []).append(video)
    for index, ((_, colour_range, _), tracks) in enumerate(groups.items(), start=1):
        primaries, transfer, matrix = CICP[colour_range]
        lines.append(
            f'    <AdaptationSet id="{index}" contentType="video" '
            'mimeType="video/mp4" segmentAlignment="true" startWithSAP="1">')
        for scheme, value in (("ColourPrimaries", primaries),
                              ("TransferCharacteristics", transfer),
                              ("MatrixCoefficients", matrix)):
            lines.append(
                f'      <SupplementalProperty schemeIdUri="urn:mpeg:mpegB:cicp:{scheme}" '
                f'value="{value}"/>')
        for track in tracks:
            lines += representation(track, VIDEO_TIMESCALE)
        lines.append("    </AdaptationSet>")
    if audios:
        lines.append(f'    <AdaptationSet id="{len(groups) + 1}" contentType="audio" mimeType="audio/mp4" '
                     'segmentAlignment="true" startWithSAP="1">')
        for track in audios:
            lines += representation(track, AUDIO_TIMESCALE)
        lines.append("    </AdaptationSet>")
    lines += ["  </Period>", "</MPD>"]
    return "\n".join(lines) + "\n"
