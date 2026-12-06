import argparse
from fractions import Fraction
import json
import math
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parents[2]
SOURCE = pathlib.Path('design/icons/icons.json')
DESKTOP = pathlib.Path('antumbra/desktop_ui/generated')
HEADERS = pathlib.Path('antumbra/desktop_ui/internal_include/lux/desktop_ui/generated')
WEB = pathlib.Path('web/generated/icons')
ANDROID = pathlib.Path('antumbra/generated/android/res')
APPLE = pathlib.Path('antumbra/generated/apple/LuxIcons.xcassets')
GRID = 24
CELL = 64
GLYPH = 48
ATLAS = 512
COLUMNS = ATLAS // CELL
SPREAD = 8
NAME = re.compile(r'[a-z][a-z0-9_]*\Z')
IDENTIFIER = re.compile(r'[A-Z][A-Za-z0-9]*\Z')
PATH = re.compile(r'M (?:[0-9]+(?:\.[0-9]+)?) (?:[0-9]+(?:\.[0-9]+)?)(?: L (?:[0-9]+(?:\.[0-9]+)?) (?:[0-9]+(?:\.[0-9]+)?)){2,} Z(?: M (?:[0-9]+(?:\.[0-9]+)?) (?:[0-9]+(?:\.[0-9]+)?)(?: L (?:[0-9]+(?:\.[0-9]+)?) (?:[0-9]+(?:\.[0-9]+)?)){2,} Z)*\Z')


def load(root):
    icons = json.loads((root / SOURCE).read_text())['icons']
    tokens = set()
    ids = set()
    if not icons or len(icons) > COLUMNS * COLUMNS:
        raise ValueError('icon count exceeds atlas capacity')
    for icon in icons:
        if set(icon) - {'name', 'id', 'path', 'aliases'}:
            raise ValueError('unknown icon fields')
        if not NAME.fullmatch(icon['name']) or not IDENTIFIER.fullmatch(icon['id']):
            raise ValueError('invalid icon name or identifier')
        if icon['id'] in ids:
            raise ValueError('duplicate icon identifier')
        ids.add(icon['id'])
        for name in [icon['name'], *icon.get('aliases', [])]:
            if not NAME.fullmatch(name) or name in tokens:
                raise ValueError('invalid or duplicate token')
            tokens.add(name)
        polygons(icon['path'])
    if 'Dot' not in ids:
        raise ValueError('missing fallback icon')
    return icons


def orientation(a, b, c):
    return (b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0])


def on_segment(a, b, p):
    return (orientation(a, b, p) == 0
            and min(a[0], b[0]) <= p[0] <= max(a[0], b[0])
            and min(a[1], b[1]) <= p[1] <= max(a[1], b[1]))


def intersects(a, b, c, d):
    ab_c, ab_d = orientation(a, b, c), orientation(a, b, d)
    cd_a, cd_b = orientation(c, d, a), orientation(c, d, b)
    return ((ab_c * ab_d < 0 and cd_a * cd_b < 0)
            or on_segment(a, b, c) or on_segment(a, b, d)
            or on_segment(c, d, a) or on_segment(c, d, b))


def validate_simple(points):
    count = len(points)
    for i, a in enumerate(points):
        b = points[(i + 1) % count]
        c = points[(i + 2) % count]
        if a == b or (orientation(a, b, c) == 0
                      and (a[0] - b[0]) * (c[0] - b[0]) + (a[1] - b[1]) * (c[1] - b[1]) > 0):
            raise ValueError('polygon has a repeated or overlapping edge')
        for j in range(i + 1, count):
            if j == i + 1 or (i == 0 and j == count - 1):
                continue
            if intersects(a, b, points[j], points[(j + 1) % count]):
                raise ValueError('polygon self-intersects')


def polygons(path):
    if not PATH.fullmatch(path):
        raise ValueError('only absolute M/L closed polygons are supported')
    result = []
    winding = None
    for subpath in path.split(' Z'):
        if not subpath:
            continue
        parts = subpath.strip().split(' ')
        points = [(Fraction(parts[i + 1]), Fraction(parts[i + 2])) for i in range(0, len(parts), 3)]
        if any(not (0 <= x <= GRID and 0 <= y <= GRID) for x, y in points):
            raise ValueError('point outside viewBox')
        validate_simple(points)
        area = sum(points[i][0] * points[(i+1) % len(points)][1] - points[(i+1) % len(points)][0] * points[i][1] for i in range(len(points)))
        if len(set(points)) < 3 or area == 0:
            raise ValueError('degenerate polygon')
        if winding is not None and (area > 0) != winding:
            raise ValueError('polygon winding must agree')
        winding = area > 0
        raster_points = [(float(x), float(y)) for x, y in points]
        raster_exact = [(Fraction(x), Fraction(y)) for x, y in raster_points]
        validate_simple(raster_exact)
        raster_area = sum(raster_exact[i][0] * raster_exact[(i+1) % len(points)][1] - raster_exact[(i+1) % len(points)][0] * raster_exact[i][1] for i in range(len(points)))
        if raster_area == 0 or (raster_area > 0) != winding:
            raise ValueError('polygon degenerates at raster precision')
        result.append(raster_points)
    return result


def sdf(shape, x, y):
    distance = float('inf')
    inside = False
    for a, b in zip(shape, shape[1:] + shape[:1]):
        dx, dy = b[0] - a[0], b[1] - a[1]
        length = dx * dx + dy * dy
        t = max(0, min(1, ((x - a[0]) * dx + (y - a[1]) * dy) / length)) if length else 0
        distance = min(distance, math.hypot(x - a[0] - t * dx, y - a[1] - t * dy))
        if (a[1] > y) != (b[1] > y) and x < a[0] + (y - a[1]) * dx / dy:
            inside = not inside
    return distance if inside else -distance


def atlas(icons):
    pixels = bytearray(ATLAS * ATLAS)
    for index, icon in enumerate(icons):
        shapes = polygons(icon['path'])
        ox, oy = (index % COLUMNS) * CELL, (index // COLUMNS) * CELL
        for row in range(CELL):
            y = (row + 0.5 - (CELL - GLYPH) / 2) * GRID / GLYPH
            for col in range(CELL):
                x = (col + 0.5 - (CELL - GLYPH) / 2) * GRID / GLYPH
                distance = max(sdf(shape, x, y) for shape in shapes)
                value = max(0, min(1, 0.5 + distance * GLYPH / GRID / (2 * SPREAD)))
                pixels[(oy + row) * ATLAS + ox + col] = int(value * 255 + 0.5)
    return bytes(pixels)


def outputs(icons):
    files = {}
    entries = ',\n'.join('  k' + icon['id'] for icon in icons)
    files[HEADERS / 'icon_ids.h'] = ('#ifndef LUX_DESKTOP_UI_GENERATED_ICON_IDS_H_\n#define LUX_DESKTOP_UI_GENERATED_ICON_IDS_H_\n\n#include <cstddef>\n#include <cstdint>\n\nnamespace lux::desktop_ui {\n\nenum class IconId : std::uint8_t {\n' + entries + '\n};\n\ninline constexpr std::size_t kIconCount = ' + str(len(icons)) + ';\n\n}\n\n#endif\n').encode()
    files[HEADERS / 'icon_atlas_config.h'] = (f'#ifndef LUX_DESKTOP_UI_GENERATED_ICON_ATLAS_CONFIG_H_\n#define LUX_DESKTOP_UI_GENERATED_ICON_ATLAS_CONFIG_H_\n\nnamespace lux::desktop_ui {{\n\ninline constexpr int kGeneratedAtlasSize = {ATLAS};\ninline constexpr int kGeneratedCellSize = {CELL};\ninline constexpr int kGeneratedCellsPerRow = {COLUMNS};\ninline constexpr int kGeneratedGlyphSize = {GLYPH};\ninline constexpr float kGeneratedSdfSpread = {SPREAD}.0F;\ninline constexpr float kGeneratedGridUnits = {GRID}.0F;\n\n}}\n\n#endif\n').encode()
    pairs = [(name, icon['id']) for icon in icons for name in [icon['name'], *icon.get('aliases', [])]]
    files[DESKTOP / 'icon_tokens.inc'] = (''.join('    {.token = "icon.' + name + '", .icon = IconId::k' + ident + '},\n' for name, ident in pairs)).encode()
    files[DESKTOP / 'icon_atlas.bin'] = atlas(icons)
    files[APPLE / 'Contents.json'] = b'{"info":{"author":"xcode","version":1}}\n'
    sheet = []
    for index, icon in enumerate(icons):
        name, path = icon['name'], icon['path']
        svg = f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 24 24"><path d="{path}"/></svg>\n'
        android = f'<vector xmlns:android="http://schemas.android.com/apk/res/android" android:width="24dp" android:height="24dp" android:viewportWidth="24" android:viewportHeight="24"><path android:fillColor="#FF000000" android:pathData="{path}"/></vector>\n'
        files[WEB / (name + '.svg')] = svg.encode()
        files[ANDROID / 'drawable' / ('icon_' + name + '.xml')] = android.encode()
        asset = APPLE / ('icon_' + name + '.imageset')
        files[asset / (name + '.svg')] = svg.encode()
        files[asset / 'Contents.json'] = (json.dumps({'images': [{'filename': name + '.svg', 'idiom': 'universal'}], 'info': {'author': 'xcode', 'version': 1}, 'properties': {'preserves-vector-representation': True, 'template-rendering-intent': 'template'}}, separators=(',', ':')) + '\n').encode()
        sheet.append(f'<g transform="translate({(index % 6) * 100} {(index // 6) * 70})"><path transform="translate(38 2)" d="{path}"/><text x="50" y="46" text-anchor="middle" font-size="8">{name}</text></g>')
    files[WEB / 'sheet.svg'] = ('<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 600 ' + str(((len(icons) + 5) // 6) * 70) + '">' + ''.join(sheet) + '</svg>\n').encode()
    files[WEB / 'tokens.json'] = (json.dumps({f'icon.{name}': f'{icon["name"]}.svg' for icon in icons for name in [icon['name'], *icon.get('aliases', [])]}, indent=2) + '\n').encode()
    platform_tokens = (json.dumps({f'icon.{name}': f'icon_{icon["name"]}' for icon in icons for name in [icon['name'], *icon.get('aliases', [])]}, indent=2) + '\n').encode()
    android_lookup = [(name, icon['name']) for icon in icons for name in [icon['name'], *icon.get('aliases', [])]]
    names = ''.join(f'    <item>icon.{name}</item>\n' for name, _ in android_lookup)
    drawables = ''.join(f'    <item>@drawable/icon_{name}</item>\n' for _, name in android_lookup)
    files[ANDROID / 'values' / 'lux_icon_tokens.xml'] = (
        '<resources>\n  <string-array name="lux_icon_tokens" translatable="false">\n'
        + names + '  </string-array>\n  <array name="lux_icon_drawables">\n'
        + drawables + '  </array>\n</resources>\n'
    ).encode()
    files[ANDROID.parent / 'icon_tokens.json'] = platform_tokens
    files[APPLE.parent / 'icon_tokens.json'] = platform_tokens
    return files


def main(argv=None):
    parser = argparse.ArgumentParser()
    parser.add_argument('--check', action='store_true')
    args = parser.parse_args(argv)
    try:
        files = outputs(load(ROOT))
    except (ValueError, KeyError, TypeError) as error:
        print(error, file=sys.stderr)
        return 1
    stale = []
    for directory in (DESKTOP, HEADERS, WEB, ANDROID, APPLE):
        base = ROOT / directory
        if base.exists():
            stale.extend(path for path in base.rglob('*') if path.is_file() and path.relative_to(ROOT) not in files)
    if stale:
        for path in stale:
            print(f'unexpected generated file: {path.relative_to(ROOT)}', file=sys.stderr)
        return 1
    for name, contents in files.items():
        path = ROOT / name
        if args.check:
            if not path.is_file() or path.read_bytes() != contents:
                print(f'out of date: {name}', file=sys.stderr)
                return 1
        else:
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(contents)
    return 0


if __name__ == '__main__':
    sys.exit(main())
