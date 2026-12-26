import math

REM_PIXELS = 16
FONT_WEIGHTS = {
    "thin": 100, "hairline": 100, "extra-light": 200, "ultra-light": 200,
    "light": 300, "normal": 400, "regular": 400, "book": 400, "medium": 500,
    "semi-bold": 600, "demi-bold": 600, "bold": 700, "extra-bold": 800,
    "ultra-bold": 800, "black": 900, "heavy": 900, "extra-black": 950,
    "ultra-black": 950,
}
CONTRAST_ROLES = ("text", "large_text", "graphic", "media_text", "exempt")
MEDIA_SCHEME = "dark"


def check_pairs(pairs, types):
    if not isinstance(pairs, list) or not pairs:
        raise ValueError("contrastPairs must list the reviewed contrast pairs")
    seen = set()
    for pair in pairs:
        if not isinstance(pair, dict) or pair.get("role") not in CONTRAST_ROLES:
            raise ValueError(f"contrast pair {pair!r} requires exactly one recognised role")
        fields = {"foreground": "color", "background": "color"}
        if "backdrop" in pair and pair["role"] != "media_text":
            fields["backdrop"] = "color"
        if pair["role"] == "large_text":
            fields.update(fontSize="dimension", fontWeight="fontWeight")
        if set(pair) != {"role", *fields}:
            raise ValueError(f"invalid fields for {pair['role']} contrast pair {pair!r}")
        for key, kind in fields.items():
            name = pair[key]
            if not isinstance(name, str) or types.get(name) != kind:
                raise ValueError(f"contrast {key} must name a {kind} token: {name!r}")
        identity = (pair["foreground"], pair["background"], pair.get("backdrop"))
        if identity in seen:
            raise ValueError(f"duplicate contrast pair {identity}")
        seen.add(identity)


def check_ranges(ranges, types, densities):
    if not isinstance(ranges, dict) or "default" not in ranges:
        raise ValueError("dimensionRanges must declare default bounds")
    for name, contexts in ranges.items():
        if name != "default" and types.get(name) != "dimension":
            raise ValueError(f"dimensionRanges: {name} must name a dimension token")
        if not isinstance(contexts, dict) or set(contexts) != set(densities):
            raise ValueError(f"dimensionRanges: {name} needs bounds for every density")
        for density, bounds in contexts.items():
            if not isinstance(bounds, dict) or set(bounds) - {"minimum", "maximum"} or any(
                type(number) not in (int, float) or not math.isfinite(number)
                for number in bounds.values()
            ) or bounds.get("minimum", -math.inf) > bounds.get("maximum", math.inf):
                raise ValueError(f"dimensionRanges: invalid bounds for {name} in {density}")


def logical_pixels(dimension):
    return dimension["value"] * (REM_PIXELS if dimension["unit"] == "rem" else 1)


def contrast_threshold(pair, values):
    if pair["role"] == "exempt":
        return None
    if pair["role"] == "graphic":
        return 3
    if pair["role"] == "large_text":
        size = logical_pixels(values[pair["fontSize"]])
        weight = values[pair["fontWeight"]]
        if size >= 24 or (size >= 18.66 and FONT_WEIGHTS.get(weight, weight) >= 700):
            return 3
    return 4.5
