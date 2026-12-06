import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parents[2]
SUFFIXES = {'.cc', '.h', '.cpp', '.hpp', '.m', '.mm', '.js', '.jsx', '.mjs', '.ts', '.tsx', '.swift', '.kt', '.java', '.xml', '.svg', '.html', '.css'}
EXCLUDED = {'build', 'node_modules', 'third_party', '.git', 'fixtures'}
GENERATED = (
    'antumbra/desktop_ui/generated/',
    'antumbra/desktop_ui/internal_include/lux/desktop_ui/generated/',
    'antumbra/generated/android/res/drawable/',
    'antumbra/generated/apple/LuxIcons.xcassets/',
    'web/generated/icons/',
)
PATTERNS = (
    re.compile(r'<path\b[^>]*\bd\s*=\s*["\']', re.IGNORECASE | re.DOTALL),
    re.compile(r'\b(?:android:)?pathData\s*=\s*["\']', re.IGNORECASE),
    re.compile(r'["\'`]\s*[Mm]\s*-?\d+(?:\.\d+)?[\s,]+-?\d+(?:\.\d+)?\s*[LlHhVvCcQqSsTtAaZz]', re.IGNORECASE),
    re.compile(r'\b(?:moveTo|lineTo|quadTo|cubicTo|bezierCurveTo|quadraticCurveTo)\s*\(\s*-?\d', re.IGNORECASE),
    re.compile(r'\bPolygon\s*\(\s*\{\s*\{\s*-?\d'),
)


def violations(text, name):
    return [f'{name}:{text.count(chr(10), 0, match.start()) + 1}: literal icon path' for pattern in PATTERNS for match in pattern.finditer(text)]


def check(root):
    found = []
    for directory in ('antumbra', 'umbra', 'penumbra', 'web', 'tools/site'):
        base = root / directory
        if not base.exists():
            continue
        for path in base.rglob('*'):
            relative = path.relative_to(root)
            name = relative.as_posix()
            if any(part in EXCLUDED for part in relative.parts) or name == 'tools/site/public/favicon.svg' or name.startswith(GENERATED):
                continue
            if path.is_file() and path.suffix in SUFFIXES:
                found.extend(violations(path.read_text(encoding='utf-8'), relative))
    return found


def main():
    found = check(ROOT)
    for item in found:
        print(item, file=sys.stderr)
    return bool(found)


if __name__ == '__main__':
    sys.exit(main())
