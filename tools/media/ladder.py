import dataclasses
from fractions import Fraction


RUNGS = (2160, 1440, 1080, 720, 540, 360)
HEVC_KBPS = {2160: 14000, 1440: 8000, 1080: 5000, 720: 2600, 540: 1400, 360: 450}
CODEC_SHARE = {"hevc": 1.0, "av1": 0.75}
HIGH_RATE_SHARE = {60: 1.0, 120: 1.5, 240: 2.25}
HIGH_RATE_RUNGS = {120: (2160, 1440, 1080, 720), 240: (1080,)}
TIER_MINIMUM = {60: 0, 120: 100, 240: 200}
AUDIO_KBPS = 192
REFERENCE_KBPS = 100000
PROGRESSIVE = (("h264", "sdr", 8000), ("hevc", "hdr", 6000))
DEFAULT_BUDGET_BYTES = 1_500_000_000
DROP_ORDER = (
    ("av1", "sdr", 120),
    ("av1", "hlg", 120),
    ("av1", "pq", 120),
    ("hevc", "sdr", 120),
    ("av1", "hlg", 60),
    ("hevc", "pq", 120),
    ("av1", "pq", 60),
)


@dataclasses.dataclass(frozen=True)
class Master:
    path: str
    width: int
    height: int
    fps: Fraction
    seconds: float
    range: str
    dolby_vision: bool = False
    audio: bool = False


@dataclasses.dataclass(frozen=True)
class Rendition:
    name: str
    kind: str
    codec: str
    range: str
    width: int
    height: int
    fps: Fraction
    kbps: int
    master: int
    tier: int
    dolby_vision: bool = False


def even(value):
    return 2 * round(value / 2)


def scaled_size(master, short_side):
    short = min(master.width, master.height)
    return (even(master.width * short_side / short), even(master.height * short_side / short))


def tier_rate(master, tier):
    divisor = max(1, round(float(master.fps) / tier))
    return master.fps / divisor


def pick_master(masters, short_side, tier):
    for index, master in enumerate(masters):
        if (min(master.width, master.height) >= short_side
                and float(master.fps) >= TIER_MINIMUM[tier]):
            return index
    return None


def ranges_for(master):
    return ("sdr",) if master.range == "sdr" else ("sdr", "pq", "hlg")


def video_renditions(masters, rungs):
    largest = max(min(master.width, master.height) for master in masters)
    usable = [rung for rung in rungs if rung <= largest] or [largest]
    result = []
    for codec, share in CODEC_SHARE.items():
        for target in ranges_for(masters[0]):
            for tier, rate_share in HIGH_RATE_SHARE.items():
                if tier == 240 and (codec != "hevc" or target != masters[0].range):
                    continue
                for rung in usable:
                    if tier != 60 and rung not in HIGH_RATE_RUNGS[tier]:
                        continue
                    index = pick_master(masters, rung, tier)
                    if index is None:
                        continue
                    master = masters[index]
                    fps = tier_rate(master, tier)
                    width, height = scaled_size(master, rung)
                    base = HEVC_KBPS.get(rung, HEVC_KBPS[RUNGS[-1]])
                    result.append(Rendition(
                        name=f"{codec}-{target}-{rung}p{tier}", kind="video", codec=codec,
                        range=target, width=width, height=height, fps=fps,
                        kbps=round(base * share * rate_share), master=index, tier=tier,
                        dolby_vision=(codec == "hevc" and target == "hlg"
                                      and master.dolby_vision)))
    return result


def file_renditions(masters):
    source = masters[0]
    short = min(source.width, source.height)
    result = []
    for codec, target, kbps in PROGRESSIVE:
        if target == "hdr":
            if source.range == "sdr":
                continue
            target = source.range
        rung = min(short, 1080)
        width, height = scaled_size(source, rung)
        result.append(Rendition(
            name=f"{rung}p60-{codec}-{target}", kind="progressive", codec=codec,
            range=target, width=width, height=height, fps=tier_rate(source, 60),
            kbps=kbps, master=0, tier=60))
    rung = min(short, 2160)
    width, height = scaled_size(source, rung)
    result.append(Rendition(
        name=f"reference-{rung}p60-{source.range}", kind="reference", codec="hevc",
        range=source.range, width=width, height=height, fps=tier_rate(source, 60),
        kbps=REFERENCE_KBPS, master=0, tier=60, dolby_vision=source.dolby_vision
        and source.range == "hlg"))
    return result


def estimated_bytes(renditions, masters):
    total = 0
    for rendition in renditions:
        seconds = masters[rendition.master].seconds
        kbps = rendition.kbps
        if rendition.kind in ("progressive", "reference") and masters[rendition.master].audio:
            kbps += AUDIO_KBPS
        total += kbps * 1000 * seconds / 8
    return round(total)


def plan(masters, budget_bytes=DEFAULT_BUDGET_BYTES, rungs=RUNGS):
    if not masters:
        raise ValueError("at least one master is needed")
    if any(master.range != masters[0].range for master in masters):
        raise ValueError("every master of a clip must have the same dynamic range")
    renditions = video_renditions(masters, rungs) + file_renditions(masters)
    if masters[0].audio:
        renditions.append(Rendition(
            name="aac", kind="audio", codec="aac", range="", width=0, height=0,
            fps=Fraction(0), kbps=AUDIO_KBPS, master=0, tier=60))
    dropped = []
    for codec, target, tier in DROP_ORDER:
        if estimated_bytes(renditions, masters) <= budget_bytes:
            break
        matching = [item for item in renditions if item.kind == "video"
                    and (item.codec, item.range, item.tier) == (codec, target, tier)]
        if matching:
            renditions = [item for item in renditions if item not in matching]
            dropped.append(f"{codec}-{target}-{tier}")
    total = estimated_bytes(renditions, masters)
    if total > budget_bytes:
        raise ValueError(
            f"the smallest ladder needs about {total} bytes, over the budget of {budget_bytes}")
    return renditions, dropped, total
