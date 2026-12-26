import argparse
import copy
import functools
import itertools
import json
import math
import os
import pathlib
import re
import sys

from token_contract import (
    FONT_WEIGHTS, MEDIA_SCHEME, check_pairs, check_ranges, contrast_threshold, logical_pixels)
from color_gamut import (
    COLOR_SPACES,
    MAX_OKLCH_CHROMA,
    RGB_SPACES,
    resolve,
    srgb_decode,
    srgb_fallback,
    to_xyz,
    web_color,
    xyz_to_rgb,
)

NAME = re.compile(r"(?:[a-z][a-z0-9]*(?:_[a-z0-9]+)*|[0-9]+)\Z")
ALIAS = re.compile(r"\{([^{}]+)\}\Z")
SCHEMA = "https://www.designtokens.org/schemas/2025.10/format.json"
CONTEXTS = {
    "scheme": ("dark", "light"),
    "contrast": ("normal", "high"),
    "density": ("phone", "tablet", "desktop", "tv"),
    "motion": ("full", "reduced"),
    "dynamic-range": ("sdr", "hdr"),
}
DEFAULTS = {
    "scheme": "dark",
    "contrast": "normal",
    "density": "desktop",
    "motion": "full",
    "dynamic-range": "sdr",
}
FILE_TIERS = {
    "primitives.tokens.json": "primitive",
    "semantic.tokens.json": "semantic",
    "components.tokens.json": "component",
}
CSS_SYNTAX = ("oklch", "display-p3")
WEB_FORMS = [
    (display, frozenset(supported))
    for level, display in enumerate(RGB_SPACES)
    for syntaxes in [CSS_SYNTAX[:level + 1]]
    for count in range(len(syntaxes) + 1)
    for supported in itertools.combinations(syntaxes, count)
]
BUTTON_STATES = ("$root", "hover", "focus", "pressed", "disabled")


def fail(message):
    raise ValueError(message)


def read_json(path):
    def unique_keys(pairs):
        result = {}
        for key, value in pairs:
            if key in result:
                fail(f"{path}: duplicate JSON property {key!r}")
            result[key] = value
        return result

    try:
        return json.loads(
            path.read_text(encoding="utf-8"),
            object_pairs_hook=unique_keys,
            parse_constant=lambda value: fail(f"{path}: invalid JSON number {value}"),
        )
    except (OSError, json.JSONDecodeError) as error:
        fail(f"{path}: {error}")


def resolver_file(token_root):
    return token_root.parents[2] / "tools/design" / f"{token_root.parent.name}.resolver.json"


def read_resolver(path):
    resolver = read_json(path)
    if not isinstance(resolver, dict):
        fail(f"{path}: Resolver document must be an object")
    order = resolver.get("resolutionOrder")
    if not isinstance(order, list):
        fail(f"{path}: resolutionOrder must be an array")
    modifiers = resolver.get("modifiers")
    if isinstance(modifiers, dict) and "theme" in modifiers:
        if "scheme" in modifiers:
            fail(f"{path}: theme and scheme name the same modifier")
        modifiers["scheme"] = modifiers.pop("theme")
        for item in order:
            if isinstance(item, dict) and item.get("$ref") == "#/modifiers/theme":
                item["$ref"] = "#/modifiers/scheme"
        print(f"{path}: warning: the theme modifier is deprecated; use scheme", file=sys.stderr)
    return resolver


def alias(value):
    return isinstance(value, str) and ALIAS.fullmatch(value) is not None


def hex_fallback(space, components):
    return "#" + "".join(f"{round(part * 255):02x}" for part in srgb_fallback(space, components))


def validate_value(token_type, value, where):
    if alias(value):
        return
    if token_type == "color":
        if not isinstance(value, dict) or set(value) - {"colorSpace", "components", "alpha", "hex"}:
            fail(f"{where}: expected a DTCG color value object")
        components = value.get("components")
        space = value.get("colorSpace")
        if space not in COLOR_SPACES or not isinstance(components, list) or len(components) != 3:
            fail(
                f"{where}: authored colors must be three-component OKLCH, sRGB, Display P3 or "
                "Rec. 2020")
        if any(
            not isinstance(part, (int, float)) or isinstance(part, bool) or (isinstance(part, float) and not math.isfinite(part))
            for part in components
        ):
            fail(f"{where}: color components must be finite numbers")
        if space == "oklch":
            if not (0 <= components[0] <= 1 and 0 <= components[1] <= MAX_OKLCH_CHROMA
                    and 0 <= components[2] < 360):
                fail(
                    f"{where}: OKLCH components must be a lightness from 0 through 1, a chroma of "
                    f"0 through {MAX_OKLCH_CHROMA} and a hue from 0 up to 360")
        elif any(not 0 <= part <= 1 for part in components):
            fail(f"{where}: color components must be finite numbers from 0 through 1")
        alpha = value.get("alpha", 1)
        if not isinstance(alpha, (int, float)) or isinstance(alpha, bool) \
                or not 0 <= alpha <= 1:
            fail(f"{where}: color alpha must be from 0 through 1")
        if "hex" in value and (
            not isinstance(value["hex"], str)
            or re.fullmatch(r"#[0-9a-fA-F]{6}", value["hex"]) is None
        ):
            fail(f"{where}: hex fallback must use six-digit CSS syntax")
        if "hex" in value and value["hex"].lower() != hex_fallback(space, components):
            fail(
                f"{where}: hex fallback {value['hex']} must be the sRGB fallback "
                f"{hex_fallback(space, components)}")
    elif token_type == "dimension":
        if (
            not isinstance(value, dict) or set(value) != {"value", "unit"}
            or not isinstance(value["value"], (int, float))
            or isinstance(value["value"], bool) or not math.isfinite(value["value"])
            or not isinstance(value["unit"], str)
            or value["unit"] not in {"px", "rem"}
        ):
            fail(f"{where}: expected a DTCG dimension in px or rem")
    elif token_type == "fontFamily":
        if not isinstance(value, str) and not (
            isinstance(value, list) and all(isinstance(item, str) for item in value)
        ):
            fail(f"{where}: fontFamily must be a string or an array of strings")
    elif token_type == "fontWeight":
        numeric = (
            isinstance(value, (int, float)) and not isinstance(value, bool)
            and math.isfinite(value) and 1 <= value <= 1000
        )
        if not numeric and not (isinstance(value, str) and value in FONT_WEIGHTS):
            fail(f"{where}: invalid DTCG fontWeight")
    elif token_type == "duration":
        if (
            not isinstance(value, dict) or set(value) != {"value", "unit"}
            or not isinstance(value["value"], (int, float))
            or isinstance(value["value"], bool) or not math.isfinite(value["value"])
            or not isinstance(value["unit"], str)
            or value["unit"] not in {"ms", "s"}
        ):
            fail(f"{where}: expected a DTCG duration in ms or s")
    elif token_type == "cubicBezier":
        if (
            not isinstance(value, list) or len(value) != 4
            or any(not isinstance(point, (int, float)) or isinstance(point, bool)
                   or not math.isfinite(point) for point in value)
            or not 0 <= value[0] <= 1 or not 0 <= value[2] <= 1
        ):
            fail(f"{where}: invalid DTCG cubicBezier value")
    elif token_type == "number":
        if not isinstance(value, (int, float)) or isinstance(value, bool) \
                or not math.isfinite(value):
            fail(f"{where}: number token must contain a finite JSON number")
    elif token_type == "shadow":
        values = value if isinstance(value, list) else [value]
        required = {"color", "offsetX", "offsetY", "blur", "spread"}
        for shadow in values:
            if alias(shadow):
                continue
            if (
                not isinstance(shadow, dict) or not required.issubset(shadow)
                or set(shadow) - required - {"inset"}
                or ("inset" in shadow and not isinstance(shadow["inset"], bool))
            ):
                fail(f"{where}: invalid DTCG shadow structure")
            validate_value("color", shadow["color"], where + ".color")
            for key in ("offsetX", "offsetY", "blur", "spread"):
                validate_value("dimension", shadow[key], where + "." + key)
    else:
        fail(f"{where}: token type {token_type!r} is outside this base-set checker")


def tokens_in(node, path=(), inherited_type=None):
    if not isinstance(node, dict):
        fail(f"{'.'.join(path) or '<root>'}: group must be an object")
    allowed_group = {"$type", "$description", "$extensions", "$deprecated", "$root"}
    if not path:
        allowed_group.add("$schema")
    unknown = {key for key in node if key.startswith("$") and key not in allowed_group}
    if unknown:
        fail(f"{'.'.join(path) or '<root>'}: unsupported group properties {sorted(unknown)}")
    token_type = node.get("$type", inherited_type)
    if token_type is not None and not isinstance(token_type, str):
        fail(f"{'.'.join(path) or '<root>'}: $type must be a string")
    if "$description" in node and not isinstance(node["$description"], str):
        fail(f"{'.'.join(path) or '<root>'}: $description must be a string")
    if "$extensions" in node and not isinstance(node["$extensions"], dict):
        fail(f"{'.'.join(path) or '<root>'}: $extensions must be an object")
    if "$deprecated" in node and not isinstance(node["$deprecated"], (bool, str)):
        fail(f"{'.'.join(path) or '<root>'}: $deprecated must be boolean or string")
    for name, child in node.items():
        if name.startswith("$") and name != "$root":
            continue
        child_path = path + (name,)
        if name != "$root" and not NAME.fullmatch(name):
            fail(f"{'.'.join(child_path)}: invalid lower_snake path segment")
        if not isinstance(child, dict):
            fail(f"{'.'.join(child_path)}: token or group must be an object")
        if "$value" not in child:
            if name == "$root":
                fail(f"{'.'.join(child_path)}: $root must be a token")
            yield from tokens_in(child, child_path, token_type)
            continue
        allowed_token = {"$value", "$type", "$description", "$extensions", "$deprecated"}
        if set(child) - allowed_token:
            fail(f"{'.'.join(child_path)}: token has unsupported properties")
        current_type = child.get("$type", token_type)
        if not isinstance(current_type, str):
            fail(f"{'.'.join(child_path)}: token has no effective $type")
        if "$extensions" in child and not isinstance(child["$extensions"], dict):
            fail(f"{'.'.join(child_path)}: $extensions must be an object")
        if "$deprecated" in child and not isinstance(child["$deprecated"], (bool, str)):
            fail(f"{'.'.join(child_path)}: $deprecated must be boolean or string")
        validate_value(current_type, child["$value"], ".".join(child_path))
        yield child_path, current_type, child


def load_source(root, reference):
    if not isinstance(reference, dict) or set(reference) != {"$ref"} \
            or not isinstance(reference["$ref"], str):
        fail(f"unsupported token source reference: {reference!r}")
    path = (root / reference["$ref"]).resolve()
    if not path.is_relative_to(root.resolve().parents[1]) or not path.is_file():
        fail(f"invalid or missing token source: {reference['$ref']}")
    data = read_json(path)
    if not isinstance(data, dict) or data.get("$schema") != SCHEMA:
        fail(f"{path}: missing DTCG Format 2025.10 schema reference")
    component = path.name == "components.tokens.json"
    file_tier = FILE_TIERS.get(path.name)
    for token_path, _, token in tokens_in(data):
        where = f"{path}:{'.'.join(token_path)}"
        description = token.get("$description")
        require_description(description, where)
        extension = token.get("$extensions", {}).get("com.lux", {})
        if not isinstance(extension, dict):
            fail(f"{where}: com.lux extension must be an object")
        declared = extension.get("tier")
        if declared is not None and file_tier is not None and declared != file_tier:
            fail(f"{where}: declares tier {declared!r} but lives in the {file_tier} tier file")
        if component and (
            extension.get("tier") != "component"
            or extension.get("stability") not in {"stable", "experimental"}
        ):
            fail(f"{where}: component needs tier and stability metadata")
    return data


def require_description(description, where):
    if not isinstance(description, str) or not description.strip():
        fail(f"{where}: token requires a non-empty $description")


def merge(target, source):
    if not isinstance(target, dict) or not isinstance(source, dict) \
            or "$value" in target or "$value" in source:
        if isinstance(target, dict) and isinstance(source, dict) \
                and ("$value" in target) != ("$value" in source):
            fail("Resolver overlay changes a group into a token or a token into a group")
        return copy.deepcopy(source)
    result = copy.deepcopy(target)
    for key, value in source.items():
        result[key] = merge(result[key], value) if key in result else copy.deepcopy(value)
    return result


def resolver_inputs(resolver):
    modifiers = resolver.get("modifiers")
    if not isinstance(modifiers, dict) or set(modifiers) != set(CONTEXTS):
        fail("resolver must declare the five accepted modifiers")
    choices = []
    for name, contexts in CONTEXTS.items():
        modifier = modifiers[name]
        if (
            not isinstance(modifier, dict) or not isinstance(modifier.get("contexts"), dict)
            or set(modifier["contexts"]) != set(contexts)
            or modifier.get("default") != DEFAULTS[name]
        ):
            fail(f"invalid {name} contexts or default")
        choices.append(contexts)
    for values in itertools.product(*choices):
        yield dict(zip(CONTEXTS, values))


def resolve_tree(root, resolver, selection):
    result = {}
    seen = []
    for item in resolver.get("resolutionOrder", []):
        reference = item.get("$ref") if isinstance(item, dict) else None
        parts = reference.split("/") if isinstance(reference, str) else []
        if len(parts) != 3 or parts[0] != "#":
            fail(f"invalid Resolver order reference: {reference!r}")
        category, name = parts[1:]
        if category not in {"sets", "modifiers"} or name not in resolver.get(category, {}):
            fail(f"unknown Resolver order reference: {reference}")
        if (category, name) in seen:
            fail(f"duplicate Resolver order reference: {reference}")
        seen.append((category, name))
        item = resolver[category][name]
        sources = (
            item.get("sources") if category == "sets"
            else item["contexts"][selection[name]]
        )
        if not isinstance(sources, list):
            fail(f"Resolver sources for {name} must be an array")
        for source in sources:
            result = merge(result, load_source(root, source))
    expected_order = [("sets", "base")] + [
        ("modifiers", name) for name in CONTEXTS
    ]
    if seen != expected_order:
        fail("resolutionOrder must be base, then scheme, contrast, density, motion and dynamic-range")
    return result


def resolve_tokens(tree):
    tokens = {path: (kind, token) for path, kind, token in tokens_in(tree)}

    def resolve_subvalue(value, expected, path, stack):
        if not alias(value):
            return value
        target = tuple(value[1:-1].split("."))
        target_kind, result = resolve(target, stack + (path,))
        if target_kind != expected:
            fail(f"{'.'.join(path)} shadow reference must be {expected}")
        return result

    def resolve(path, stack=()):
        if path in stack:
            fail(f"circular alias at {'.'.join(path)}")
        if path not in tokens:
            fail(f"unresolved alias target {'.'.join(path)}")
        kind, token = tokens[path]
        value = token["$value"]
        if alias(value):
            target = tuple(value[1:-1].split("."))
            target_kind, result = resolve(target, stack + (path,))
            if kind != target_kind:
                fail(f"{'.'.join(path)} aliases a {target_kind} token, expected {kind}")
            return kind, result
        if kind == "shadow":
            shadows = value if isinstance(value, list) else [value]
            resolved_shadows = []
            for shadow in shadows:
                if alias(shadow):
                    target = tuple(shadow[1:-1].split("."))
                    target_kind, shadow = resolve(target, stack + (path,))
                    if target_kind != "shadow":
                        fail(f"{'.'.join(path)} shadow reference must be shadow")
                else:
                    shadow = dict(shadow)
                    for key, expected in (
                        ("color", "color"), ("offsetX", "dimension"), ("offsetY", "dimension"),
                        ("blur", "dimension"), ("spread", "dimension"),
                    ):
                        shadow[key] = resolve_subvalue(shadow[key], expected, path, stack)
                resolved_shadows.append(shadow)
            return kind, resolved_shadows if isinstance(value, list) else resolved_shadows[0]
        return kind, value

    return {path: (*resolve(path), token) for path, (_, token) in tokens.items()}


def composite(foreground, background):
    fg, alpha = foreground["components"], foreground.get("alpha", 1)
    bg, bg_alpha = background["components"], background.get("alpha", 1)
    result_alpha = alpha + bg_alpha * (1 - alpha)
    components = [
        (fg[index] * alpha + bg[index] * bg_alpha * (1 - alpha)) / result_alpha
        for index in range(3)
    ]
    return {"colorSpace": "srgb", "components": components, "alpha": result_alpha}


def luminance(color):
    channels = [srgb_decode(part) for part in color["components"]]
    return sum(weight * channel for weight, channel in zip((0.2126, 0.7152, 0.0722), channels))


@functools.lru_cache(maxsize=8192)
def displayed_channels(space, components, form):
    if form == "srgb":
        return srgb_fallback(space, components)
    if form in ("native-p3", "native-rec2020"):
        space, components, fallback = resolve(space, components)
        if form == "native-p3" and space == "rec2020":
            return fallback
    elif form != "authored":
        display, supported = form
        for level in reversed(RGB_SPACES[:RGB_SPACES.index(display) + 1]):
            syntax, values = web_color(space, components, level)
            if syntax == "srgb" or syntax in supported:
                space, components = syntax, values
                break
        else:
            return srgb_fallback(space, components)
    if space == "srgb":
        return components
    return xyz_to_rgb(to_xyz(space, components))


def form_contrast(foreground, background, backdrop, form, picture=None):
    def displayed(color):
        return {
            "components": displayed_channels(
                color.get("colorSpace", "srgb"), tuple(color["components"]), form),
            "alpha": color.get("alpha", 1),
        }

    foreground, background = displayed(foreground), displayed(background)
    backdrop = None if backdrop is None else displayed(backdrop)
    if picture is not None:
        background = composite(background, {"components": [picture] * 3})
    elif background.get("alpha", 1) < 1:
        if backdrop is None or backdrop.get("alpha", 1) < 1:
            fail("translucent background requires a declared opaque backdrop")
        background = composite(background, backdrop)
    else:
        background = composite(background, {"components": [0, 0, 0]})
    foreground = composite(foreground, background)
    first, second = luminance(foreground), luminance(background)
    return (max(first, second) + 0.05) / (min(first, second) + 0.05)


def contrast_ratio(foreground, background, backdrop=None, picture=None):
    forms = ("native-p3", "native-rec2020", "authored", *WEB_FORMS)
    return min(form_contrast(foreground, background, backdrop, form, picture) for form in forms)


def check_contrast(values, selection, minimums, pairs):
    for pair in pairs:
        threshold = contrast_threshold(pair, values)
        media = pair["role"] == "media_text"
        if threshold is None or (media and selection["scheme"] != MEDIA_SCHEME):
            continue
        foreground = pair["foreground"]
        background = pair["background"]
        backdrop = values[pair["backdrop"]] if "backdrop" in pair else None
        ratio = min(
            contrast_ratio(values[foreground], values[background], backdrop, picture)
            for picture in ((0, 1) if media else (None,)))
        key = (foreground, background, selection["scheme"], selection["contrast"])
        minimums[key] = min(minimums.get(key, math.inf), ratio)
        if ratio + 1e-9 < threshold:
            fail(
                f"{foreground} on {background} is {ratio:.3f}:1, "
                f"below the {threshold}:1 minimum, in {selection}"
            )


def check_dimensions(values, selection, dimension_names, ranges):
    for name in dimension_names:
        bounds = ranges.get(name, ranges["default"])[selection["density"]]
        size = logical_pixels(values[name])
        if not bounds.get("minimum", -math.inf) <= size <= bounds.get("maximum", math.inf):
            fail(f"{name} is {size} px, outside the bounds {bounds} in {selection}")


def check_tier_rules(current, primitive_paths, semantic_paths, component_paths, selection):
    for path in sorted(semantic_paths):
        name = ".".join(path)
        token = current[path][1]
        value = token["$value"]
        if not alias(value):
            fail(
                f"semantic token {name} holds a raw value in {selection}; semantic tokens "
                "must alias a primitive token or, when $deprecated, a same-tier semantic token"
            )
        target = tuple(value[1:-1].split("."))
        if target in primitive_paths:
            continue
        if target in semantic_paths and token.get("$deprecated"):
            continue
        if target in semantic_paths:
            fail(
                f"semantic token {name} aliases semantic token {'.'.join(target)} without "
                "$deprecated; only a $deprecated alias to a same-tier replacement is allowed"
            )
        fail(
            f"semantic token {name} must reference a primitive token, but references "
            f"{'.'.join(target)} in {selection}"
        )
    for path in sorted(component_paths):
        name = ".".join(path)
        value = current[path][1]["$value"]
        if not alias(value):
            fail(f"component token {name} holds a raw value in {selection}; it must alias a semantic or component token")
        target = tuple(value[1:-1].split("."))
        if target in primitive_paths:
            fail(f"component token {name} references primitive token {'.'.join(target)}; use a semantic token")
        if target not in semantic_paths | component_paths:
            fail(f"component token {name} must reference a semantic or component token, but references {'.'.join(target)}")


def run(root):
    token_root = (root / "themes/classic/tokens").resolve()
    resolver_path = resolver_file(token_root)
    resolver = read_resolver(resolver_path)
    base = resolver_path.parent
    if (
        resolver.get("$schema") != "https://www.designtokens.org/schemas/2025.10/resolver.json"
        or resolver.get("version") != "2025.10"
    ):
        fail("resolver must use DTCG Resolver 2025.10")
    base_sources = resolver.get("sets", {}).get("base", {}).get("sources", [])
    if not isinstance(base_sources, list) or len(base_sources) != 3:
        fail("base Resolver set must reference primitive, semantic and component sources")
    primitive, semantic, component = [
        load_source(base, source) for source in base_sources
    ]
    tiers = [
        {path: (kind, token) for path, kind, token in tokens_in(document)}
        for document in (primitive, semantic, component)
    ]
    primitive_paths, semantic_tokens, component_tokens = tiers
    semantic_paths, component_paths = set(semantic_tokens), set(component_tokens)
    primitive_paths = set(primitive_paths)
    if (
        primitive_paths & semantic_paths or primitive_paths & component_paths
        or semantic_paths & component_paths
    ):
        fail("token tiers must use distinct paths")
    sources = [
        ref["$ref"]
        for token_set in resolver.get("sets", {}).values()
        for ref in token_set.get("sources", [])
    ]
    sources.extend(
        ref["$ref"]
        for modifier in resolver.get("modifiers", {}).values()
        for context in modifier.get("contexts", {}).values()
        for ref in context
    )
    if len(sources) != len(set(sources)):
        fail("Resolver source references must not be duplicated")
    expected_sources = {
        pathlib.Path(os.path.relpath(path, base)).as_posix()
        for path in token_root.rglob("*.tokens.json")
    }
    if set(sources) != expected_sources:
        fail("Resolver source references must cover every token file exactly once")
    selections = list(resolver_inputs(resolver))
    if len(selections) != 64:
        fail(f"expected 64 Resolver permutations, found {len(selections)}")
    measurements = {}
    density_data = {}
    required_states = {
        ("player", "button", layer, state)
        for layer in ("background", "foreground")
        for state in BUTTON_STATES
    }
    if not required_states.issubset(component_paths):
        fail("button background and foreground require resting, interaction and disabled states")
    contract = read_json(root / "design/contract/contract.json")
    types = {**contract["tokens"]["semantic"], **contract["tokens"]["component"]}
    pairs = contract.get("contrastPairs")
    ranges = contract.get("dimensionRanges")
    check_pairs(pairs, types)
    check_ranges(ranges, types, CONTEXTS["density"])
    dimensions = [name for name, kind in types.items() if kind == "dimension"]
    for selection in selections:
        tree = resolve_tree(base, resolver, selection)
        resolved = resolve_tokens(tree)
        current = {path: (kind, token) for path, kind, token in tokens_in(tree)}
        check_tier_rules(current, primitive_paths, semantic_paths, component_paths, selection)
        public = {".".join(item for item in path if item != "$root"): (kind, value)
                  for path, (kind, value, _) in resolved.items() if path in semantic_paths or path in component_paths}
        for name, kind in types.items():
            if name not in public or public[name][0] != kind:
                fail(f"contract requires {name} with type {kind}")
        values = {name: value for name, (_, value) in public.items()}
        check_contrast(values, selection, measurements, pairs)
        check_dimensions(values, selection, dimensions, ranges)
        if (
            selection["scheme"], selection["contrast"], selection["motion"],
            selection["dynamic-range"],
        ) == ("dark", "normal", "full", "sdr"):
            density_data[selection["density"]] = (
                resolved[("typography", "font_size", "display")][1]["value"],
                resolved[("target", "minimum")][1]["value"],
                resolved[("spacing", "medium")][1]["value"],
            )
        ceiling = 600 if selection["dynamic-range"] == "hdr" else 203
        if resolved[("luminance", "reference_white")][1] != 203 \
                or resolved[("luminance", "hdr_highlight_ceiling")][1] != ceiling:
            fail(f"incorrect HDR luminance values in {selection}")
        durations = [
            resolved[("motion", "duration", name)][1]["value"]
            for name in ("instant", "short", "medium", "long")
        ]
        if selection["motion"] == "reduced" and any(durations):
            fail("reduced motion durations must resolve to zero")
        if selection["motion"] == "full" and durations[1] != 120:
            fail("full motion default duration must resolve to 120 ms")
    if set(density_data) != set(CONTEXTS["density"]) \
            or len(set(density_data.values())) != len(CONTEXTS["density"]):
        fail("each density requires distinct display, target and spacing values")
    for (foreground, background, scheme, contrast), ratio in sorted(measurements.items()):
        print(
            f"contrast scheme={scheme} contrast={contrast} {foreground} / {background}: "
            f"minimum {ratio:.2f}:1"
        )
    print(
        f"validated {len(primitive_paths)} primitive, {len(semantic_paths)} semantic and "
        f"{len(component_paths)} component tokens across {len(selections)} Resolver inputs"
    )
    print(
        "contrast uses the lowest ratio across authored colors, native outputs and web "
        "fallbacks through Rec. 2020, with source-over compositing in sRGB encoding"
    )
    print("density: phone, tablet, desktop and TV data are authored; renderer support is not asserted")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--root", type=pathlib.Path, default=pathlib.Path(__file__).parents[2])
    try:
        run(parser.parse_args().root.resolve())
    except ValueError as error:
        print(error, file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
