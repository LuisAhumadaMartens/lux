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

    def test_check_detects_stale_output(self):
        original = pathlib.Path.read_bytes

        def altered(path):
            data = original(path)
            return b'changed' if path.name == 'icon_atlas.bin' else data

        with mock.patch.object(pathlib.Path, 'read_bytes', altered), contextlib.redirect_stderr(io.StringIO()) as errors:
            self.assertEqual(generate.main(['--check']), 1)
        self.assertIn('icon_atlas.bin', errors.getvalue())


class LiteralLintTest(unittest.TestCase):
    def test_detects_vector_paths(self):
        for value in ('<path\n d="M 0 0 L 2 2 Z"/>', '<path android:pathData="M 0 0 L 2 2 Z"/>', 'const shape = "M 0 0 L 2 2 Z";', 'context.moveTo(2, 4);', 'Polygon({{1, 2}, {3, 4}})'):
            self.assertTrue(check_literals.violations(value, 'ui'), value)
        self.assertFalse(check_literals.violations('icon.play "Movie 123"', 'ui'))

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
