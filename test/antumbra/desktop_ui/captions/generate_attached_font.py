import os
from pathlib import Path
import subprocess
import tempfile

from fontTools.fontBuilder import FontBuilder
from fontTools.feaLib.builder import addOpenTypeFeaturesFromString
from fontTools.pens.t2CharStringPen import T2CharStringPen
from fontTools.pens.ttGlyphPen import TTGlyphPen
from fontTools.ttLib import TTCollection, TTFont


def make_font(path):
    pen = TTGlyphPen(None)
    pen.moveTo((0, 0))
    pen.lineTo((0, 800))
    pen.lineTo((800, 800))
    pen.lineTo((800, 0))
    pen.closePath()

    font = FontBuilder(1000, isTTF=True)
    glyphs = [".notdef", "square", "beh", "beh.init", "beh.fina"]
    font.setupGlyphOrder(glyphs)
    font.setupCharacterMap({ord("X"): "square", ord("ب"): "beh"})
    square = pen.glyph()
    outlines = {name: square for name in glyphs}
    outlines[".notdef"] = TTGlyphPen(None).glyph()
    font.setupGlyf(outlines)
    font.setupHorizontalMetrics({name: (1000, 0) for name in glyphs})
    font.setupHorizontalHeader(ascent=800, descent=-200)
    font.setupNameTable({"familyName": "Lux Test Squares", "styleName": "Regular"})
    font.font["name"].setName("テスト角", 1, 3, 1, 0x0411)
    font.setupOS2(sTypoAscender=800, sTypoDescender=-200, usWinAscent=800, usWinDescent=200)
    font.setupPost()
    addOpenTypeFeaturesFromString(font.font, """
        languagesystem arab dflt;
        feature init { sub beh by beh.init; } init;
        feature fina { sub beh by beh.fina; } fina;
    """)
    font.save(path)


def make_collection(truetype, path):
    with TTFont(truetype) as original:
        cff = FontBuilder(original["head"].unitsPerEm, isTTF=False)
        cff.setupGlyphOrder(original.getGlyphOrder())
        for table in ("cmap", "hmtx", "hhea", "OS/2"):
            cff.font[table] = original[table]
        family = "Lux Test CFF Squares"
        cff.setupNameTable({"familyName": family, "styleName": "Regular"})
        cff.setupPost()
        glyphs = original.getGlyphSet()
        outlines = {}
        for name in original.getGlyphOrder():
            pen = T2CharStringPen(glyphs[name].width, glyphs)
            glyphs[name].draw(pen)
            outlines[name] = pen.getCharString()
        cff.setupCFF("LuxTestCFFSquares", {"FamilyName": family}, outlines, {})
        collection = TTCollection()
        collection.fonts = [cff.font, original]
        collection.save(path)


def main():
    fixtures = Path(__file__).resolve().parent
    os.environ["SOURCE_DATE_EPOCH"] = "946684800"
    with tempfile.TemporaryDirectory() as stage:
        font = Path(stage) / "face.ttf"
        make_font(font)
        corpus = fixtures.parents[2] / "fuzz" / "caption_font_fuzzer" / "corpus"
        (corpus / "square").write_bytes(font.read_bytes())
        make_collection(font, corpus / "mixed_collection")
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
