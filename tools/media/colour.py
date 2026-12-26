import math


RANGES = ("sdr", "pq", "hlg")
PQ_M1 = 2610 / 16384
PQ_M2 = 2523 / 4096 * 128
PQ_C1 = 3424 / 4096
PQ_C2 = 2413 / 4096 * 32
PQ_C3 = 2392 / 4096 * 32
PQ_PEAK = 10000.0
HLG_A = 0.17883277
HLG_B = 1 - 4 * HLG_A
HLG_C = 0.5 - HLG_A * math.log(4 * HLG_A)
HLG_PEAK = 1000.0
HLG_GAMMA = 1.2
DIFFUSE_WHITE = 203.0
KNEE = 0.75
LUMA = (0.2627, 0.6780, 0.0593)
BT2020_TO_BT709 = (
    (1.660491, -0.587641, -0.072850),
    (-0.124550, 1.132900, -0.008349),
    (-0.018151, -0.100579, 1.118730),
)


def clamp(value, low=0.0, high=1.0):
    return min(max(value, low), high)


def pq_encode(nits):
    power = clamp(nits / PQ_PEAK) ** PQ_M1
    return ((PQ_C1 + PQ_C2 * power) / (1 + PQ_C3 * power)) ** PQ_M2


def pq_decode(signal):
    power = clamp(signal) ** (1 / PQ_M2)
    return PQ_PEAK * (max(power - PQ_C1, 0.0) / (PQ_C2 - PQ_C3 * power)) ** (1 / PQ_M1)


def hlg_encode(scene):
    scene = clamp(scene)
    if scene <= 1 / 12:
        return math.sqrt(3 * scene)
    return HLG_A * math.log(12 * scene - HLG_B) + HLG_C


def hlg_decode(signal):
    signal = clamp(signal)
    if signal <= 0.5:
        return signal * signal / 3
    return (math.exp((signal - HLG_C) / HLG_A) + HLG_B) / 12


def luminance(rgb):
    return sum(weight * channel for weight, channel in zip(LUMA, rgb))


def hlg_to_display(signal):
    scene = [hlg_decode(channel) for channel in signal]
    level = luminance(scene)
    gain = HLG_PEAK * level ** (HLG_GAMMA - 1) if level > 0 else 0.0
    return [gain * channel for channel in scene]


def display_to_hlg(nits):
    limited = scale_peak(nits, HLG_PEAK)
    level = luminance(limited) / HLG_PEAK
    if level <= 0:
        return [0.0, 0.0, 0.0]
    gain = level ** ((1 - HLG_GAMMA) / HLG_GAMMA) / HLG_PEAK
    return [hlg_encode(gain * channel) for channel in limited]


def scale_peak(rgb, peak):
    highest = max(rgb)
    if highest <= peak:
        return list(rgb)
    return [channel * peak / highest for channel in rgb]


def shoulder(value, peak):
    if value <= KNEE:
        return value
    room = 1 - KNEE
    curve = 1 - math.exp(-(value - KNEE) / room)
    return min(KNEE + room * curve / (1 - math.exp(-(peak - KNEE) / room)), 1.0)


def tone_map(nits):
    relative = [channel / DIFFUSE_WHITE for channel in nits]
    highest = max(relative)
    if highest <= 0:
        return [0.0, 0.0, 0.0]
    gain = shoulder(highest, HLG_PEAK / DIFFUSE_WHITE) / highest
    return [channel * gain for channel in relative]


def display_to_sdr(nits):
    mapped = tone_map(nits)
    return [
        clamp(sum(weight * channel for weight, channel in zip(row, mapped))) ** (1 / 2.4)
        for row in BT2020_TO_BT709
    ]


def convert(signal, source, target):
    if source not in ("pq", "hlg") or target not in RANGES or source == target:
        raise ValueError(f"no conversion from {source} to {target}")
    nits = (hlg_to_display(signal) if source == "hlg"
            else [pq_decode(channel) for channel in signal])
    if target == "pq":
        return [pq_encode(channel) for channel in nits]
    if target == "hlg":
        return display_to_hlg(nits)
    return display_to_sdr(nits)


def cube(source, target, size=65):
    if size < 2:
        raise ValueError("a cube needs at least two points per axis")
    lines = [f"LUT_3D_SIZE {size}"]
    step = 1 / (size - 1)
    for blue in range(size):
        for green in range(size):
            for red in range(size):
                output = convert((red * step, green * step, blue * step), source, target)
                lines.append(" ".join(f"{clamp(channel):.6f}" for channel in output))
    return "\n".join(lines) + "\n"
