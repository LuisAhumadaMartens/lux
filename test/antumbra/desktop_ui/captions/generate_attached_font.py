import os
from pathlib import Path
import subprocess
import tempfile

from fontTools.fontBuilder import FontBuilder
from fontTools.pens.ttGlyphPen import TTGlyphPen


def make_font(path):
    pen = TTGlyphPen(None)
    pen.moveTo((0, 0))
    pen.lineTo((0, 800))
    pen.lineTo((800, 800))
    pen.lineTo((800, 0))
    pen.closePath()

    font = FontBuilder(1000, isTTF=True)
    font.setupGlyphOrder([".notdef", "square"])
    font.setupCharacterMap({ord("X"): "square"})
    font.setupGlyf({".notdef": TTGlyphPen(None).glyph(), "square": pen.glyph()})
    font.setupHorizontalMetrics({".notdef": (1000, 0), "square": (1000, 0)})
    font.setupHorizontalHeader(ascent=800, descent=-200)
    font.setupNameTable({"familyName": "Lux Test Squares", "styleName": "Regular"})
    font.setupOS2(sTypoAscender=800, sTypoDescender=-200, usWinAscent=800, usWinDescent=200)
    font.setupPost()
    font.save(path)


def main():
    fixtures = Path(__file__).resolve().parent
    os.environ["SOURCE_DATE_EPOCH"] = "946684800"
    with tempfile.TemporaryDirectory() as stage:
        font = Path(stage) / "face.ttf"
        make_font(font)
        subprocess.run([
            "ffmpeg", "-nostdin", "-v", "error", "-y",
            "-f", "lavfi", "-i", "color=black:size=64x64:rate=1:duration=2",
            "-i", str(fixtures / "attached_font.ass"), "-map", "0:v", "-map", "1:s",
            "-c:v", "libvpx-vp9", "-threads", "1", "-c:s", "copy",
            "-attach", str(font), "-metadata:s:t", "mimetype=font/ttf",
            "-fflags", "+bitexact", "-flags:v", "+bitexact", "-map_metadata", "-1",
            str(fixtures / "attached_font.mkv"),
        ], check=True)


if __name__ == "__main__":
    main()
