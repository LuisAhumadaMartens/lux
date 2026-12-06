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
SVG_NUMBER = r'[+-]?(?:\d+(?:\.\d*)?|\.\d+)(?:[eE][+-]?\d+)?'
SVG_SEPARATOR = r'(?:\s*,\s*|\s+|(?=[+\-.]))'
CORE_GRAPHICS_PATH_CALLS = (
    ('CGPathMoveToPoint', 2, 2),
    ('CGPathAddLineToPoint', 2, 2),
    ('CGPathAddQuadCurveToPoint', 2, 4),
    ('CGPathAddCurveToPoint', 2, 6),
    ('CGContextMoveToPoint', 1, 2),
    ('CGContextAddLineToPoint', 1, 2),
    ('CGContextAddQuadCurveToPoint', 1, 4),
    ('CGContextAddCurveToPoint', 1, 6),
)
PATTERNS = (
    re.compile(r'<path\b[^>]*\bd\s*=\s*["\']', re.IGNORECASE | re.DOTALL),
    re.compile(r'\b(?:android:)?pathData\s*=\s*["\']', re.IGNORECASE),
    re.compile(
        r'<(?:polygon|polyline)\b[^<>]*?\s+points\s*=\s*(?P<brace>\{\s*)?'
        r'(?P<quote>["\'`])\s*' + SVG_NUMBER + r'(?:' + SVG_SEPARATOR + SVG_NUMBER
        + r')+\s*(?P=quote)(?(brace)\s*\})',
        re.IGNORECASE,
    ),
    re.compile(
        r'["\'`]\s*[Mm]\s*' + SVG_NUMBER + SVG_SEPARATOR + SVG_NUMBER
        + r'(?:\s*[MmLlHhVvCcQqSsTtAa](?=[\s,+\-.\d])|\s*[Zz](?=\s*(?:["\'`]|[MmLlHhVvCcQqSsTtAa]))|'
        + SVG_SEPARATOR + SVG_NUMBER + SVG_SEPARATOR + SVG_NUMBER + r')'
    ),
    re.compile(r'\b(?:moveTo|lineTo|quadTo|cubicTo|bezierCurveTo|quadraticCurveTo)\s*\(\s*' + SVG_NUMBER, re.IGNORECASE),
    *(
        re.compile(
            r'\b(?:' + functions + r')\s*\(\s*'
            + r'\s*,\s*'.join([SVG_NUMBER + r'[fF]?'] * count) + r'\s*,?\s*\)'
        )
        for functions, count in (
            ('relativeMoveTo|relativeLineTo|rMoveTo|rLineTo', 2),
            ('quadraticTo|quadraticBezierTo|relativeQuadraticTo|relativeQuadraticBezierTo|rQuadTo', 4),
            ('relativeCubicTo|rCubicTo', 6),
        )
    ),
    re.compile(
        r'\b(?:moveTo|lineTo|quadraticTo|quadraticBezierTo|cubicTo|relativeMoveTo|relativeLineTo|'
        r'relativeQuadraticTo|relativeQuadraticBezierTo|relativeCubicTo)\s*\(\s*'
        + r'(?:d?[xy][123]?\s*=\s*' + SVG_NUMBER + r'[fF]\s*,\s*)+'
        + r'd?[xy][123]?\s*=\s*' + SVG_NUMBER + r'[fF]\s*,?\s*\)'
    ),
    re.compile(
        r'\b(?:move|addLine|addQuadCurve|addCurve)\s*\(\s*to\s*:\s*'
        r'(?:CGPoint|\.init)\s*\(\s*x\s*:\s*' + SVG_NUMBER + r'\s*,\s*y\s*:\s*' + SVG_NUMBER
    ),
    re.compile(
        r'\baddLines\s*\(\s*\[[^\]]*?'
        r'(?:\bCGPoint|\.init)\s*\(\s*x\s*:\s*' + SVG_NUMBER
        + r'\s*,\s*y\s*:\s*' + SVG_NUMBER + r'\s*\)'
    ),
    re.compile(
        r'\b(?:addArc|addRelativeArc)\s*\(\s*center\s*:\s*'
        r'(?:CGPoint|\.init)\s*\(\s*x\s*:\s*' + SVG_NUMBER
        + r'\s*,\s*y\s*:\s*' + SVG_NUMBER + r'\s*\)\s*,\s*radius\s*:\s*' + SVG_NUMBER
        + r'(?=\s*[,)])'
    ),
    *(
        re.compile(
            r'\b' + function + r'\s*\(\s*'
            + r'[^,()]+\s*,\s*' * prefix_arguments
            + r'\s*' + r'\s*,\s*'.join([SVG_NUMBER + r'[fF]?'] * coordinate_arguments)
            + r'(?=\s*[,)])'
        )
        for function, prefix_arguments, coordinate_arguments in CORE_GRAPHICS_PATH_CALLS
    ),
    re.compile(r'\bPolygon\s*\(\s*\{\s*\{\s*-?\d'),
)


CANVAS_PATTERNS = tuple(
    re.compile(
        r'\.\s*' + method + r'\s*\(\s*'
        + r'\s*,\s*'.join([SVG_NUMBER] * count) + ending
    )
    for method, count, ending in (
        ('arc', 3, r'\s*,'),
        ('arcTo', 5, r'\s*,?\s*\)'),
        ('ellipse', 4, r'\s*,'),
        ('rect', 4, r'\s*,?\s*\)'),
        ('roundRect', 4, r'\s*[,)]'),
    )
)


SWIFT_NUMBER = r'[+-]?(?:\d[\d_]*(?:\.\d[\d_]*)?|\.\d[\d_]*)(?:[eE][+-]?\d[\d_]*)?'
SWIFT_RECT = (
    r'(?:CGRect|\.init)\s*\(\s*x\s*:\s*' + SWIFT_NUMBER
    + r'\s*,\s*y\s*:\s*' + SWIFT_NUMBER
    + r'\s*,\s*width\s*:\s*' + SWIFT_NUMBER
    + r'\s*,\s*height\s*:\s*' + SWIFT_NUMBER + r'\s*\)'
)
SWIFT_PATTERNS = (
    re.compile(r'\bPath\s*\(\s*(?:ellipseIn\s*:\s*)?' + SWIFT_RECT + r'\s*\)'),
    re.compile(r'\bPath\s*\(\s*roundedRect\s*:\s*' + SWIFT_RECT + r'\s*,'),
    re.compile(r'\.\s*(?:addRect|addEllipse|addRoundedRect)\s*\(\s*(?:in\s*:\s*)?'
               + SWIFT_RECT + r'\s*[,)]'),
)


def violations(text, name):
    patterns = PATTERNS
    if str(name).endswith(('.js', '.jsx', '.mjs', '.ts', '.tsx')):
        patterns += CANVAS_PATTERNS
    if str(name).endswith('.swift'):
        patterns += SWIFT_PATTERNS
    return [f'{name}:{text.count(chr(10), 0, match.start()) + 1}: literal icon path' for pattern in patterns for match in pattern.finditer(text)]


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
