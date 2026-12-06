import contextlib
import hashlib
import io
import json
import os
import pathlib
import re
import struct
import subprocess
import tempfile
import unittest
from unittest import mock
import xml.etree.ElementTree as ET
import zlib

import check_literals
import generate

ROOT = generate.ROOT


def inside(polygon, x, y):
    crossings = 0
    for a, b in zip(polygon, polygon[1:] + polygon[:1]):
        if (a[1] > y) != (b[1] > y):
            if x < (b[0] - a[0]) * (y - a[1]) / (b[1] - a[1]) + a[0]:
                crossings += 1
    return crossings % 2 == 1


class IconGoldenTest(unittest.TestCase):
    def test_asset_paths_and_tokens(self):
        icons = generate.load(ROOT)
        web = json.loads((ROOT / generate.WEB / 'tokens.json').read_text())
        android = json.loads((ROOT / generate.ANDROID.parent / 'icon_tokens.json').read_text())
        apple = json.loads((ROOT / generate.APPLE.parent / 'icon_tokens.json').read_text())
        self.assertEqual(len(web), sum(1 + len(icon.get('aliases', [])) for icon in icons))
        for icon in icons:
            name = icon['name']
            svg = ET.parse(ROOT / generate.WEB / (name + '.svg')).getroot()
            vector = ET.parse(ROOT / generate.ANDROID / 'drawable' / ('icon_' + name + '.xml')).getroot()
            asset = ROOT / generate.APPLE / ('icon_' + name + '.imageset')
            apple_svg = ET.parse(asset / (name + '.svg')).getroot()
            paths = [svg[0].attrib['d'], vector[0].attrib['{http://schemas.android.com/apk/res/android}pathData'], apple_svg[0].attrib['d']]
            self.assertEqual(paths, [icon['path']] * 3, name)
            for token in [name, *icon.get('aliases', [])]:
                self.assertEqual(web['icon.' + token], name + '.svg')
                self.assertEqual(android['icon.' + token], 'icon_' + name)
                self.assertEqual(apple['icon.' + token], 'icon_' + name)

    def test_android_resource_arrays_resolve_every_token(self):
        root = ROOT / generate.ANDROID
        values = ET.parse(root / 'values' / 'lux_icon_tokens.xml')
        tokens = [item.text for item in values.findall("./string-array[@name='lux_icon_tokens']/item")]
        references = [item.text for item in values.findall("./array[@name='lux_icon_drawables']/item")]
        expected = [(f'icon.{name}', f'@drawable/icon_{icon["name"]}') for icon in generate.load(ROOT)
                    for name in [icon['name'], *icon.get('aliases', [])]]
        self.assertCountEqual(list(zip(tokens, references, strict=True)), expected)

    def test_android_resources_compile_and_link(self):
        aapt2 = os.environ.get('LUX_ANDROID_AAPT2')
        android_jar = os.environ.get('LUX_ANDROID_JAR')
        if not aapt2 and not android_jar:
            self.skipTest('set LUX_ANDROID_AAPT2 and LUX_ANDROID_JAR to check Android resources')
        self.assertTrue(aapt2 and android_jar, 'both Android tool paths are required')
        with tempfile.TemporaryDirectory() as directory:
            root = pathlib.Path(directory)
            compiled = root / 'compiled'
            compiled.mkdir()
            manifest = root / 'AndroidManifest.xml'
            manifest.write_text(
                '<manifest xmlns:android="http://schemas.android.com/apk/res/android" '
                'package="cat.lux.icons.test"><uses-sdk android:minSdkVersion="28"/>'
                '<application/></manifest>\n'
            )
            apk = root / 'icons.apk'
            subprocess.run([aapt2, 'compile', '--dir', str(ROOT / generate.ANDROID), '-o', str(compiled)], check=True)
            flat_files = sorted(compiled.glob('*.flat'))
            self.assertTrue(flat_files)
            subprocess.run(
                [aapt2, 'link', '-I', android_jar, '--manifest', str(manifest), '-o', str(apk),
                 *(str(path) for path in flat_files)],
                check=True,
            )
            table = subprocess.check_output([aapt2, 'dump', 'resources', str(apk)], text=True)
            icons = generate.load(ROOT)
            for icon in icons:
                self.assertRegex(table, rf'\bdrawable/icon_{re.escape(icon["name"])}(?=\s|$)')
                xml = subprocess.check_output(
                    [aapt2, 'dump', 'xmltree', str(apk), '--file',
                     f'res/drawable/icon_{icon["name"]}.xml'],
                    text=True,
                )
                match = re.search(r':pathData\(0x[0-9a-fA-F]+\)="([^"]*)"', xml)
                self.assertIsNotNone(match, f'missing compiled path for {icon["name"]}')
                self.assertEqual(match.group(1), icon['path'])
            arrays = {}
            for name in ('lux_icon_tokens', 'lux_icon_drawables'):
                match = re.search(
                    rf'(?ms)^\s*resource \S+ array/{name}\s*\n'
                    r'\s*\(\) \(array\) size=(\d+)\s*\n\s*\[(.*?)\]',
                    table,
                )
                self.assertIsNotNone(match, f'missing compiled array {name}')
                entries = [entry.strip().strip('"') for entry in match.group(2).split(',')]
                self.assertEqual(len(entries), int(match.group(1)))
                arrays[name] = entries
            expected = [(f'icon.{name}', f'@drawable/icon_{icon["name"]}') for icon in icons
                        for name in [icon['name'], *icon.get('aliases', [])]]
            self.assertCountEqual(
                list(zip(arrays['lux_icon_tokens'], arrays['lux_icon_drawables'], strict=True)), expected
            )

    def test_sdf_matches_source_silhouettes(self):
        data = (ROOT / generate.DESKTOP / 'icon_atlas.bin').read_bytes()
        self.assertEqual(len(data), generate.ATLAS ** 2)
        for index, icon in enumerate(generate.load(ROOT)):
            shapes = []
            for part in icon['path'].split(' Z'):
                numbers = [float(n) for n in re.findall(r'\d+(?:\.\d+)?', part)]
                if numbers:
                    shapes.append(list(zip(numbers[::2], numbers[1::2])))
            for row in range(generate.CELL):
                for col in range(generate.CELL):
                    offset = (index // generate.COLUMNS * generate.CELL + row) * generate.ATLAS + index % generate.COLUMNS * generate.CELL + col
                    value = data[offset]
                    if value == 128:
                        continue
                    x, y = (col - 7.5) / 2, (row - 7.5) / 2
                    self.assertEqual(value > 128, any(inside(shape, x, y) for shape in shapes), (icon['name'], col, row))

    def test_golden_sheet_and_atlas(self):
        self.assertEqual(hashlib.sha256((ROOT / generate.WEB / 'sheet.svg').read_bytes()).hexdigest(), '323f17ed249dfa04537c4f4118d258a3be0ceb148b259414be2fcd367be0b14d')
        self.assertEqual(hashlib.sha256((ROOT / generate.DESKTOP / 'icon_atlas.bin').read_bytes()).hexdigest(), '7451b95696ae6b49d94637ceae91ca1dbb9111ac54028d05d5328e3d8ce64884')

    def test_visual_sheet(self):
        image = (ROOT / 'tools/icons/golden/icon_sheet.png').read_bytes()
        self.assertEqual(image[:8], b'\x89PNG\r\n\x1a\n')
        offset = 8
        compressed = b''
        width = height = 0
        while offset < len(image):
            length = struct.unpack_from('>I', image, offset)[0]
            kind = image[offset + 4:offset + 8]
            payload = image[offset + 8:offset + 8 + length]
            if kind == b'IHDR':
                width, height, depth, colour, compression, filtering, interlace = struct.unpack('>IIBBBBB', payload)
                self.assertEqual((depth, colour, compression, filtering, interlace), (8, 0, 0, 0, 0))
            if kind == b'IDAT':
                compressed += payload
            offset += length + 12
        icons = generate.load(ROOT)
        self.assertEqual((width, height), (6 * 48, ((len(icons) + 5) // 6) * 48))
        pixels = zlib.decompress(compressed)
        data = (ROOT / generate.DESKTOP / 'icon_atlas.bin').read_bytes()
        for y in range(height):
            self.assertEqual(pixels[y * (width + 1)], 0)
            for x in range(width):
                index = y // 48 * 6 + x // 48
                expected = 255
                if index < len(icons):
                    source = (index // generate.COLUMNS * 64 + y % 48 + 8) * generate.ATLAS + index % generate.COLUMNS * 64 + x % 48 + 8
                    expected = 0 if data[source] > 128 else 255
                self.assertEqual(pixels[y * (width + 1) + x + 1], expected, (x, y))

    def test_invalid_paths_are_rejected(self):
        for path in ('M 0 0 C 1 1 2 2 3 3 Z', 'M 0 0 L 1 1 L 25 0 Z', 'M 0 0 L 1 1 L 2 2 Z', 'M 0 0 L 1 1 Z', 'M 0 0 L 2 0 L 0 2 Z M 0 0 L 0 2 L 2 0 Z'):
            with self.subTest(path=path), self.assertRaises(ValueError):
                generate.polygons(path)

    def test_self_intersecting_polygons_are_rejected(self):
        for path in (
            'M 12 1 L 18 21 L 2 8 L 22 8 L 6 21 Z',
            'M 0 0 L 4 4 L 0 4 L 3 0 Z',
            'M 0 0 L 4 0 L 4 4 L 2 0 L 0 4 Z',
            'M 0 0 L 4 0 L 2 0 L 4 4 L 0 4 Z',
            'M 0 0 L 4 0 L 4 0 L 4 4 L 0 4 Z',
            'M 1 0 L 1.00000000000000001 0 L 4 4 L 0 4 Z',
            'M 0 0 L 24 0 L 24 24 L 0 24 Z M 12 1 L 18 21 L 2 8 L 22 8 L 6 21 Z',
        ):
            with self.subTest(path=path), self.assertRaises(ValueError):
                generate.polygons(path)

    def test_simple_concave_and_collinear_polygons_are_allowed(self):
        for path in (
            'M 0 0 L 4 0 L 4 4 L 2 2 L 0 4 Z',
            'M 0 0 L 2 0 L 4 0 L 4 4 L 0 4 Z',
            'M 0 0 L 2.0000000000000001 0 L 4 0 L 4 4 L 0 4 Z',
        ):
            with self.subTest(path=path):
                self.assertEqual(len(generate.polygons(path)), 1)

    def test_nested_same_winding_subpaths_are_allowed(self):
        path = 'M 0 0 L 24 0 L 24 24 L 0 24 Z M 4 4 L 20 4 L 20 20 L 4 20 Z'
        self.assertEqual(len(generate.polygons(path)), 2)

    def test_check_detects_stale_output(self):
        original = pathlib.Path.read_bytes

        def altered(path):
            data = original(path)
            return b'changed' if path.name == 'icon_atlas.bin' else data

        with mock.patch.object(pathlib.Path, 'read_bytes', altered), contextlib.redirect_stderr(io.StringIO()) as errors:
            self.assertEqual(generate.main(['--check']), 1)
        self.assertIn('icon_atlas.bin', errors.getvalue())


class LiteralLintTest(unittest.TestCase):
    def test_detects_svg_polygon_literals(self):
        for value in (
            '<polygon points="0,0 24,0 12,24"/>',
            "<polyline\n points='-.5,+1e1 2.5,-3 4,5' />",
            '<polygon points={"0 0 24 0 12 24"} />',
            '<polyline points={`0,0 12,24`} />',
        ):
            with self.subTest(value=value):
                self.assertTrue(check_literals.violations(value, 'ui'))
        for value in (
            '<polygon points={coordinates} />',
            '<polygon points={makePoints("0,0 24,0")} />',
            '<polygon points={"0,0 24,0" + extra} />',
            '<polygon points={`0,0 ${edge}`} />',
            '<polygon points="0,0 variable" />',
            '<polygon /><other points="0,0 1,1" />',
        ):
            with self.subTest(value=value):
                self.assertFalse(check_literals.violations(value, 'ui'))

    def test_scans_svg_polygon_literals(self):
        with tempfile.TemporaryDirectory() as directory:
            root = pathlib.Path(directory)
            source = root / 'web'
            source.mkdir()
            (source / 'controls.tsx').write_text('const icon = <svg>\n<polygon points={"0,0 24,0 12,24"}/>\n</svg>')
            self.assertEqual(check_literals.check(root), ['web/controls.tsx:2: literal icon path'])

    def test_detects_swift_path_rectangle_initializers(self):
        for value in (
            'Path(ellipseIn: CGRect(x: 2, y: 2, width: 20, height: 20))',
            'Path(\n CGRect(x: -0.5, y: +1e1, width: 2.5, height: 3)\n)',
            'Path(ellipseIn: .init(x: 1, y: 2, width: 3, height: 4))',
            'Path(ellipseIn: CGRect(x: 1_000, y: 0, width: 2_4, height: 2.4e1_0))',
        ):
            with self.subTest(value=value):
                self.assertEqual(len(check_literals.violations(value, 'ui.swift')), 1)
        for value in (
            'CGRect(x: 2, y: 2, width: 20, height: 20)',
            'Path(ellipseIn: bounds)',
            'Path(ellipseIn: CGRect(x: x, y: 2, width: 20, height: 20))',
            'Path(CGRect(x: 2, y: 2, width: 20 * scale, height: 20))',
            'Path(CGRect(x: 2, y: 2, width: 20, height: 20 + inset))',
        ):
            with self.subTest(value=value):
                self.assertFalse(check_literals.violations(value, 'ui.swift'))
        self.assertFalse(check_literals.violations(
            'Path(ellipseIn: CGRect(x: 2, y: 2, width: 20, height: 20))', 'ui.js'))

    def test_detects_swift_path_rectangle_operations(self):
        for value in (
            'Path(roundedRect: CGRect(x: 1, y: 2, width: 20, height: 18), cornerRadius: 2)',
            'Path(roundedRect: .init(x: -1, y: .5, width: 2e1, height: 18), cornerSize: size)',
            'path.addRect(CGRect(x: 1, y: 2, width: 20, height: 18))',
            'path.addEllipse(in: .init(x: 1, y: 2, width: 20, height: 18))',
            'path.addRoundedRect(in: CGRect(x: 1, y: 2, width: 20, height: 18), cornerSize: size)',
        ):
            with self.subTest(value=value):
                self.assertEqual(len(check_literals.violations(value, 'ui.swift')), 1)
        for value in (
            'Path(roundedRect: bounds, cornerRadius: 2)',
            'path.addRect(bounds)',
            'path.addEllipse(in: CGRect(x: x, y: 2, width: 20, height: 18))',
            'path.addRoundedRect(in: CGRect(x: 1, y: 2, width: 20 * scale, height: 18), cornerSize: size)',
        ):
            with self.subTest(value=value):
                self.assertFalse(check_literals.violations(value, 'ui.swift'))
        self.assertFalse(check_literals.violations(
            'path.addRect(CGRect(x: 1, y: 2, width: 20, height: 18))', 'ui.js'))

    def test_scans_swift_rectangle_operations(self):
        with tempfile.TemporaryDirectory() as directory:
            root = pathlib.Path(directory)
            source = root / 'antumbra/apple'
            source.mkdir(parents=True)
            (source / 'Controls.swift').write_text(
                'let path = Path()\n'
                'path.addEllipse(in: CGRect(x: 1, y: 2, width: 20, height: 18))\n'
                'path.addRect(bounds)\n')
            self.assertEqual(check_literals.check(root), ['antumbra/apple/Controls.swift:2: literal icon path'])

    def test_detects_swift_arc_literals(self):
        for value in (
            'path.addArc(center: CGPoint(x: 12, y: 12), radius: 8, startAngle: 0, endAngle: .pi, clockwise: false)',
            'path.addRelativeArc(\n center: .init(x: -.5, y: 1e1),\n radius: +2.5, startAngle: 0, delta: .pi)',
        ):
            with self.subTest(value=value):
                self.assertTrue(check_literals.violations(value, 'ui'))
        for value in (
            'path.addArc(center: position, radius: radius, startAngle: 0, endAngle: .pi, clockwise: false)',
            'path.addArc(center: CGPoint(x: 1, y: 2), radius: 8 * scale, startAngle: 0, endAngle: .pi, clockwise: false)',
        ):
            with self.subTest(value=value):
                self.assertFalse(check_literals.violations(value, 'ui'))

    def test_detects_core_graphics_path_literals(self):
        for value in (
            'CGPathMoveToPoint(path, NULL, 12, 12)',
            'CGPathAddLineToPoint(path, NULL, 12, 20)',
            'CGPathAddQuadCurveToPoint(path, NULL,\n  -1.5, 2e1, 3, 4)',
            'CGPathAddCurveToPoint(path, &transform, 1, 2, 3, 4, 5, 6)',
            'CGContextMoveToPoint(context, 12, 12)',
            'CGContextAddLineToPoint(context, +1.25f, -.5f)',
            'CGContextAddQuadCurveToPoint(context, 1, 2, 3, 4)',
            'CGContextAddCurveToPoint(context, 1, 2, 3, 4, 5, 6)',
        ):
            with self.subTest(value=value):
                self.assertTrue(check_literals.violations(value, 'ui'))
        for value in (
            'CGPathMoveToPoint(path, NULL, x, 12)',
            'CGPathAddLineToPoint(path, NULL, 1 * scale, 2)',
            'CGContextAddCurveToPoint(context, 1, 2, 3, 4, x, 6)',
        ):
            with self.subTest(value=value):
                self.assertFalse(check_literals.violations(value, 'ui'))

    def test_scans_core_graphics_path_literals(self):
        with tempfile.TemporaryDirectory() as directory:
            root = pathlib.Path(directory)
            source = root / 'penumbra/apple'
            source.mkdir(parents=True)
            (source / 'Icon.mm').write_text(
                'CGPathMoveToPoint(path, NULL, 12, 12);\n'
                'CGContextAddLineToPoint(context, x, 12);'
            )
            self.assertEqual(check_literals.check(root), ['penumbra/apple/Icon.mm:1: literal icon path'])

    def test_scans_swift_arc_literals(self):
        with tempfile.TemporaryDirectory() as directory:
            root = pathlib.Path(directory)
            source = root / 'antumbra/apple'
            source.mkdir(parents=True)
            (source / 'Controls.swift').write_text('let path = Path()\npath.addArc(center: .init(x: 12, y: 12), radius: 8, startAngle: 0, endAngle: .pi, clockwise: false)')
            self.assertEqual(check_literals.check(root), ['antumbra/apple/Controls.swift:2: literal icon path'])

    def test_detects_vector_paths(self):
        for value in ('<path\n d="M 0 0 L 2 2 Z"/>', '<path android:pathData="M 0 0 L 2 2 Z"/>', 'const shape = "M 0 0 L 2 2 Z";', 'context.moveTo(2, 4);', 'Polygon({{1, 2}, {3, 4}})'):
            self.assertTrue(check_literals.violations(value, 'ui'), value)
        self.assertFalse(check_literals.violations('icon.play "Movie 123"', 'ui'))

    def test_detects_compact_svg_path_strings(self):
        for value in ('"m.5-.5h2v3z"', '"M.5.5H2"', '"M+1e1,2. L3 4"', '"M0 0 2 2Z"', '"M 12 34 Z M 5 6"'):
            with self.subTest(value=value):
                self.assertTrue(check_literals.violations(value, 'ui'))
        for value in ('"Movie 123"', '"M 12 34 items"', '"M 0 0"'):
            with self.subTest(value=value):
                self.assertFalse(check_literals.violations(value, 'ui'))

    def test_scans_compact_paths_in_renderer_sources(self):
        with tempfile.TemporaryDirectory() as directory:
            root = pathlib.Path(directory)
            source = root / 'web'
            source.mkdir()
            (source / 'controls.tsx').write_text('const path = "m.5-.5h2v3z";')
            self.assertEqual(check_literals.check(root), ['web/controls.tsx:1: literal icon path'])

    def test_scans_canvas_geometry_in_renderer_sources(self):
        with tempfile.TemporaryDirectory() as directory:
            root = pathlib.Path(directory)
            source = root / 'web'
            source.mkdir()
            (source / 'controls.tsx').write_text('context.arc(12, 12, 8, 0, Math.PI * 2);')
            self.assertEqual(check_literals.check(root), ['web/controls.tsx:1: literal icon path'])

    def test_detects_canvas_geometry_literals(self):
        for value in ('context.arc(12, 12, 8, 0, Math.PI * 2)',
                      'context.arcTo(1, 2, 3, 4, 5)',
                      'context.arcTo(1, 2, 3, 4, 5,)',
                      'context.ellipse(12, 12, 8, 5, 0, 0, Math.PI * 2)',
                      'context.rect(-1.5, 2, 20, 18)',
                      'context.rect(2, 3, 20, 18,)',
                      'context.roundRect(2, 3, 20, 18, radius)',
                      'context.roundRect(2, 3, 20, 18)'):
            with self.subTest(value=value):
                self.assertTrue(check_literals.violations(value, 'ui.ts'))
        for value in ('context.arc(x, y, radius, 0, Math.PI * 2)',
                      'context.arcTo(1, 2, 3, 4, radius)',
                      'context.ellipse(x, y, rx, ry, 0, 0, Math.PI * 2)',
                      'context.rect(x, y, width, height)',
                      'context.roundRect(x, y, width, height, 2)',
                      'context.rect(2 + offset, 3, 20, 18)',
                      'context.arc(12, 12, radius, 0, Math.PI * 2)',
                      'context.ellipse(12, 12, 8, radius, 0, 0, Math.PI * 2)',
                      'context.fillRect(2, 3, 20, 18)',
                      'context.strokeRect(2, 3, 20, 18)',
                      'rect(2, 3, 20, 18)'):
            with self.subTest(value=value):
                self.assertFalse(check_literals.violations(value, 'ui.ts'))
        self.assertFalse(check_literals.violations('bounds.rect(2, 3, 20, 18)', 'ui.cc'))

    def test_detects_canvas_and_swift_path_literals(self):
        for value in ('context.moveTo(.5, .5)', 'context.lineTo(+1, 2)',
                      'path.move(to: CGPoint(x: -0.5, y: 1))',
                      'path.move(to: .init(x: 1, y: 2))',
                      'path.addLine(to: CGPoint(x: 2, y: 3))',
                      'path.addQuadCurve(to: CGPoint(x: 2, y: 3), control: point)',
                      'path.addCurve(to: CGPoint(x: 2, y: 3), control1: a, control2: b)',
                      'path.addLines([CGPoint(x: 1, y: 2), CGPoint(x: 3, y: 4)])',
                      'path.addLines([\n  .init(x: -1, y: .5),\n  CGPoint(x: 3e1, y: 4),\n])',
                      'path.addLines([position, CGPoint(x: 2, y: 3)])'):
            with self.subTest(value=value):
                self.assertTrue(check_literals.violations(value, 'ui'))
        for value in ('context.moveTo(x, y)', 'path.move(to: position)',
                      'path.move(to: CGPoint(x: x, y: y))',
                      'path.addLines([CGPoint(x: x, y: y), position])',
                      'path.addLines(points)\nother([CGPoint(x: 1, y: 2)])'):
            with self.subTest(value=value):
                self.assertFalse(check_literals.violations(value, 'ui'))

    def test_detects_compose_named_path_coordinates(self):
        for value in ('path.moveTo(x = 1f, y = 2f)',
                      'path.lineTo(\n  y = -0.5F,\n  x = +3e1f,\n)',
                      'path.moveTo(x=0.0f,y=24.0f)'):
            with self.subTest(value=value):
                self.assertTrue(check_literals.violations(value, 'ui.kt'))
        for value in ('path.moveTo(x = x, y = y)',
                      'path.lineTo(x = 1f * scale, y = 2f)',
                      'path.lineTo(x = 1f, y = height)'):
            with self.subTest(value=value):
                self.assertFalse(check_literals.violations(value, 'ui.kt'))

    def test_scans_compose_named_path_coordinates(self):
        with tempfile.TemporaryDirectory() as directory:
            root = pathlib.Path(directory)
            source = root / 'antumbra'
            source.mkdir()
            (source / 'controls.kt').write_text('path.moveTo(x = 1f, y = 2f)')
            self.assertEqual(check_literals.check(root), ['antumbra/controls.kt:1: literal icon path'])

    def test_detects_relative_and_curve_path_coordinates(self):
        for value in (
            'path.relativeMoveTo(-1f, 2f)',
            'path.relativeLineTo(dx = 1f, dy = 2f)',
            'path.relativeQuadraticTo(dy2 = 4f, dx1 = 1f, dy1 = 2f, dx2 = 3f)',
            'path.quadraticBezierTo(x1 = 1f, y1 = 2f, x2 = 3f, y2 = 4f)',
            'path.cubicTo(\n x1 = 1f, y1 = 2f, x2 = 3f,\n y2 = 4f, x3 = 5f, y3 = 6f,\n)',
            'path.relativeCubicTo(1f, 2f, 3f, 4f, 5f, 6f)',
            'path.rQuadTo(1f, 2f, 3f, 4f)',
            'path.rCubicTo(1f, 2f, 3f, 4f, 5f, 6f)',
        ):
            with self.subTest(value=value):
                self.assertTrue(check_literals.violations(value, 'ui.kt'))
        for value in (
            'path.relativeLineTo(dx = offset, dy = 2f)',
            'path.relativeMoveTo(1f * scale, 2f)',
            'path.relativeCubicTo(1f, 2f, x2, 4f, 5f, 6f)',
            'path.quadraticTo(x1 = 1f, y1 = 2f, x2 = width, y2 = 4f)',
            'path.cubicTo(x1 = 1f * scale, y1 = 2f, x2 = 3f, y2 = 4f, x3 = 5f, y3 = 6f)',
        ):
            with self.subTest(value=value):
                self.assertFalse(check_literals.violations(value, 'ui.kt'))

    def test_scans_compose_named_curve_literals(self):
        with tempfile.TemporaryDirectory() as directory:
            root = pathlib.Path(directory)
            source = root / 'antumbra'
            source.mkdir()
            (source / 'controls.kt').write_text(
                'val path = Path()\n'
                'path.relativeQuadraticTo(dx1 = 1f, dy1 = 2f, dx2 = 3f, dy2 = 4f)'
            )
            self.assertEqual(check_literals.check(root), ['antumbra/controls.kt:2: literal icon path'])

    def test_scans_swift_renderer_paths(self):
        with tempfile.TemporaryDirectory() as directory:
            root = pathlib.Path(directory)
            source = root / 'antumbra/apple'
            source.mkdir(parents=True)
            (source / 'Controls.swift').write_text(
                'path.move(to: CGPoint(x: 1, y: 2))\n'
                'Path(ellipseIn: CGRect(x: 2, y: 2, width: 20, height: 20))\n')
            self.assertEqual(check_literals.check(root), [
                'antumbra/apple/Controls.swift:1: literal icon path',
                'antumbra/apple/Controls.swift:2: literal icon path',
            ])

    def test_repository(self):
        self.assertEqual(check_literals.check(ROOT), [])

    def test_scans_objective_c_sources(self):
        with tempfile.TemporaryDirectory() as directory:
            root = pathlib.Path(directory)
            source = root / 'penumbra/apple'
            source.mkdir(parents=True)
            for suffix in ('.m', '.mm'):
                (source / ('icon' + suffix)).write_text('const char *path = "M 0 0 L 2 2 Z";')
            self.assertEqual(len(check_literals.check(root)), 2)


if __name__ == '__main__':
    unittest.main()
