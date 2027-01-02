#!/usr/bin/env python3
"""Rasterise Arabic (and basic Latin) glyphs into an embedded alpha-mask header.

The output header (base/core/include/core/arabic_glyphs.hpp) holds 4-bit alpha
masks rendered at a 64px em, for a runtime rasteriser that shapes Arabic text
into presentation forms itself and then just blits masks.  Glyphs are keyed by
the codepoint the shaper produces:

  * Arabic presentation forms (isolated/initial/medial/final) for
    U+0621..U+064A, i.e. the standard U+FE80..U+FEF4 mapping, plus the
    lam-alef ligatures U+FEF5..U+FEFC;
  * U+060C, U+061B, U+061F, Arabic-Indic digits U+0660..U+0669, tatweel
    U+0640 and the diacritics U+064B..U+0652 and U+0670;
  * printable ASCII and a few symbols (U+203A, U+2022, U+00D7, U+00B0,
    U+2013, U+2014, U+2018, U+2019, U+201C, U+201D, U+2713 if present).

As a fallback for unshaped text, the base letters U+0621..U+064A are also
keyed, sharing the isolated form's mask (U+063B..U+063F have no presentation
forms, so their own glyph is rasterised).

Fonts: Noto Sans Arabic Regular for the Arabic set, Noto Sans Regular for
ASCII/symbols.  Both are licensed under the SIL Open Font License 1.1; the
generated header carries that notice.

Each glyph is rendered on its own with PIL's basic layout engine, so the
cmap glyph for the exact codepoint is rasterised with no shaping, no
dotted-circle insertion for combining marks and no fallback font.  Advance
widths come from the font's hmtx table (exact, not hinted), stored as
1/64-pixel fixed point at the 64px em.  Left bearing and top are whole
pixels at the 64px em, measured from the trimmed ink box: left is the ink's
offset from the pen origin, top is how far the ink rises above the baseline.

Long runs of 0x00/0xFF in the packed alpha are written with short repeat
macros (AGZ32 = 32 zero bytes, AGF32 = 32 0xFF bytes, ...), undefined again
right after the array.  Without that the numeric array alone would be about
480KB of source for about 177KB of data.
"""

import argparse
import unicodedata
from dataclasses import dataclass
from pathlib import Path

from fontTools.ttLib import TTFont
from PIL import Image, ImageDraw, ImageFont

EM = 64  # pixels per em the masks are rendered at
ADVANCE_SCALE = 64  # advance is stored in 1/64 pixels at the EM size
ORIGIN = (128, 192)  # pen origin (x, baseline y) on the render canvas
CANVAS = (320, 320)

ARABIC_FONT = "/usr/share/fonts/truetype/noto/NotoSansArabic-Regular.ttf"
LATIN_FONT = "/usr/share/fonts/truetype/noto/NotoSans-Regular.ttf"

SYMBOLS = [0x203A, 0x2022, 0x00D7, 0x00B0, 0x2013, 0x2014, 0x2018, 0x2019, 0x201C, 0x201D, 0x2713]
ARABIC_EXTRAS = [0x060C, 0x061B, 0x061F] + list(range(0x0660, 0x066A)) + [0x0640] + list(range(0x064B, 0x0653)) + [0x0670]


@dataclass
class Glyph:
    codepoint: int
    left: int  # ink offset from pen origin, px at EM (may be negative)
    top: int  # ink height above baseline, px at EM (positive up)
    width: int
    height: int
    advance: int  # 1/64 px at EM
    offset: int = 0  # byte offset into the packed alpha
    packed: bytes = b""


def presentation_forms():
    """Map base letter -> {form name: presentation codepoint} for U+0621..U+064A."""
    forms = {}
    for cp in range(0xFE80, 0xFEF5):
        decomposition = unicodedata.decomposition(chr(cp))
        if not decomposition:
            continue
        tag, _, rest = decomposition.partition(" ")
        base = int(rest, 16) if rest and " " not in rest else None
        if base is not None and 0x0621 <= base <= 0x064A:
            forms.setdefault(base, {})[tag.strip("<>")] = cp
    return forms


class Font:
    def __init__(self, path):
        self.path = path
        self.face = ImageFont.truetype(path, EM, layout_engine=ImageFont.Layout.BASIC)
        tt = TTFont(path)
        self.cmap = tt.getBestCmap()
        self.hmtx = tt["hmtx"]
        self.units_per_em = tt["head"].unitsPerEm

    def render(self, codepoint):
        """Glyph for one codepoint, or None if the font has no glyph for it."""
        name = self.cmap.get(codepoint)
        if name is None:
            return None
        advance_units = self.hmtx[name][0]
        advance = round(advance_units * EM * ADVANCE_SCALE / self.units_per_em)

        canvas = Image.new("L", CANVAS, 0)
        ImageDraw.Draw(canvas).text(ORIGIN, chr(codepoint), font=self.face, fill=255, anchor="ls")
        # Quantise to 4 bits first, then trim to the ink that survives.
        nibbles = [min(15, (value * 15 + 127) // 255) for value in canvas.getdata()]
        ink = Image.new("L", CANVAS)
        ink.putdata([value * 17 for value in nibbles])
        box = ink.getbbox()
        if box is None:  # space and friends: advance only, no mask
            return Glyph(codepoint, 0, 0, 0, 0, advance)
        if box[0] == 0 or box[1] == 0 or box[2] == CANVAS[0] or box[3] == CANVAS[1]:
            raise ValueError(f"U+{codepoint:04X} touches the render canvas edge: {box}")
        left = box[0] - ORIGIN[0]
        top = ORIGIN[1] - box[1]
        width, height = box[2] - box[0], box[3] - box[1]
        rows = [nibbles[y * CANVAS[0] + box[0] : y * CANVAS[0] + box[2]] for y in range(box[1], box[3])]
        flat = [value for row in rows for value in row]
        packed = bytes(
            (flat[i] << 4) | (flat[i + 1] if i + 1 < len(flat) else 0) for i in range(0, len(flat), 2)
        )
        return Glyph(codepoint, left, top, width, height, advance, packed=packed)


def collect(arabic, latin):
    """All glyphs to embed, plus the requested codepoints no font provides."""
    forms = presentation_forms()
    wanted = []  # (codepoint, font)
    for base in sorted(forms):
        for form in ("isolated", "initial", "medial", "final"):
            if form in forms[base]:
                wanted.append((forms[base][form], arabic))
    wanted += [(cp, arabic) for cp in range(0xFEF5, 0xFEFD)]  # lam-alef ligatures
    wanted += [(cp, arabic) for cp in ARABIC_EXTRAS]
    wanted += [(cp, latin) for cp in range(0x20, 0x7F)]  # printable ASCII
    wanted += [(cp, latin) for cp in SYMBOLS]

    glyphs, missing = {}, []
    for codepoint, font in wanted:
        glyph = font.render(codepoint)
        if glyph is None:
            missing.append(codepoint)
        else:
            glyphs[codepoint] = glyph

    # Unshaped fallback: base letters share their isolated form's mask.
    for base in range(0x0621, 0x064B):
        if base in glyphs:
            continue
        isolated = forms.get(base, {}).get("isolated")
        if isolated is not None and isolated in glyphs:
            source = glyphs[isolated]
            glyphs[base] = Glyph(base, source.left, source.top, source.width, source.height,
                                 source.advance, packed=source.packed)
        else:  # U+063B..U+063F: no presentation forms exist
            glyph = arabic.render(base)
            if glyph is None:
                missing.append(base)
            else:
                glyphs[base] = glyph
    return [glyphs[cp] for cp in sorted(glyphs)], missing


def pack_alpha(glyphs):
    """Concatenate masks, sharing storage between identical ones. Returns the bytes."""
    alpha = bytearray()
    seen = {}
    for glyph in glyphs:
        key = (glyph.width, glyph.height, glyph.left, glyph.top, glyph.packed)
        if key not in seen:
            seen[key] = len(alpha)
            alpha += glyph.packed
        glyph.offset = seen[key]
    return bytes(alpha)


def alpha_source(alpha):
    """The packed bytes as C++ initialiser text, runs of 0/255 macro-compressed."""
    tokens = []
    index = 0
    while index < len(alpha):
        value = alpha[index]
        run = 1
        while index + run < len(alpha) and alpha[index + run] == value:
            run += 1
        if value in (0, 255) and run >= 4:
            prefix = "AGZ" if value == 0 else "AGF"
            tokens += [f"{prefix}{1 << bit}" for bit in range(run.bit_length()) if run >> bit & 1]
        else:
            tokens += [str(value)] * run
        index += run
    lines, line = [], "    "
    for token in tokens:
        if len(line) + len(token) + 1 > 118:
            lines.append(line)
            line = "    "
        line += token + ","
    if line.strip():
        lines.append(line)
    return lines


def header_text(glyphs, alpha, missing):
    missing_note = ", ".join(f"U+{cp:04X}" for cp in missing) or "none"
    lines = [
        "/* Generated by base/tools/gen_arabic_glyphs.py. Do not edit by hand;",
        " * re-run that script instead.",
        " *",
        " * Alpha masks rasterised at a 64px em from Noto Sans Arabic Regular",
        " * (Arabic glyphs) and Noto Sans Regular (ASCII and symbols).",
        " * Copyright 2015-2020 Google LLC. Both fonts are licensed under the",
        " * SIL Open Font License, Version 1.1 (http://scripts.sil.org/OFL);",
        " * this derived glyph data is distributed under the same license.",
        " *",
        f" * {len(glyphs)} glyph entries, {len(alpha)} bytes of packed alpha.",
        f" * Requested codepoints present in neither font: {missing_note}.",
        " */",
        "#pragma once",
        "",
        "#include <stddef.h>",
        "#include <stdint.h>",
        "",
        "namespace ol::arabicGlyphs {",
        "",
        "/* Pixels per em the masks were rendered at. Scale left/top/width/height",
        " * and advance by (wanted em size / emSize) when blitting. */",
        "inline constexpr int emSize = 64;",
        "/* advance is stored in 1/advanceScale pixels at emSize, so the advance",
        " * in pixels at emSize is advance / float(advanceScale). */",
        "inline constexpr int advanceScale = 64;",
        "",
        "struct Glyph {",
        "    uint32_t codepoint;",
        "    int16_t left;     /* ink offset from the pen origin, px at emSize */",
        "    int16_t top;      /* ink height above the baseline, px at emSize, positive up */",
        "    uint16_t width;   /* ink size, px at emSize */",
        "    uint16_t height;",
        "    uint16_t advance; /* pen advance, 1/advanceScale px at emSize; 0 for diacritics */",
        "    uint32_t offset;  /* byte offset into alpha[] */",
        "};",
        "",
        "/* 4-bit alpha, row-major, high nibble first: pixel (x, y) of a glyph is",
        " * nibble (y * width + x) of the mask at alpha + offset, value 0..15.",
        " * Diacritics (U+064B..U+0652, U+0670) have advance 0 and are drawn at",
        " * the same pen origin as the base letter they belong to, not at the",
        " * advanced pen. Base letters U+0621..U+064A share the isolated form's",
        " * mask, as a fallback for unshaped text. */",
        "/* Repeat macros keep this array's source compact; undefined below. */",
    ]
    for prefix, value in (("AGZ", 0), ("AGF", 255)):
        lines.append(f"#define {prefix}1 {value}")
        for bit in range(1, 13):
            lines.append(f"#define {prefix}{1 << bit} {prefix}{1 << (bit - 1)},{prefix}{1 << (bit - 1)}")
    lines.append("inline constexpr uint8_t alpha[] = {")
    lines += alpha_source(alpha)
    lines.append("};")
    for prefix in ("AGZ", "AGF"):
        lines += [f"#undef {prefix}{1 << bit}" for bit in range(13)]
    lines += [
        "",
        "/* Sorted by codepoint. */",
        "inline constexpr Glyph glyphs[] = {",
    ]
    for glyph in glyphs:
        lines.append(
            f"    {{0x{glyph.codepoint:04X}, {glyph.left}, {glyph.top}, {glyph.width}, "
            f"{glyph.height}, {glyph.advance}, {glyph.offset}}},"
        )
    lines += [
        "};",
        "",
        "inline constexpr size_t glyphCount = sizeof(glyphs) / sizeof(glyphs[0]);",
        "",
        "/* The glyph for a codepoint, or nullptr if it is not embedded. */",
        "inline constexpr const Glyph *find(uint32_t codepoint) {",
        "    size_t low = 0, high = glyphCount;",
        "    while (low < high) {",
        "        const size_t mid = low + (high - low) / 2;",
        "        if (glyphs[mid].codepoint < codepoint) {",
        "            low = mid + 1;",
        "        } else {",
        "            high = mid;",
        "        }",
        "    }",
        "    return low < glyphCount && glyphs[low].codepoint == codepoint ? &glyphs[low] : nullptr;",
        "}",
        "",
        "/* Alpha 0..15 at ink pixel (x, y); 0 outside the ink box. */",
        "inline constexpr uint8_t alphaAt(const Glyph &glyph, uint16_t x, uint16_t y) {",
        "    if (x >= glyph.width || y >= glyph.height) {",
        "        return 0;",
        "    }",
        "    const uint32_t nibble = uint32_t(y) * glyph.width + x;",
        "    const uint8_t byte = alpha[glyph.offset + nibble / 2];",
        "    return nibble % 2 == 0 ? uint8_t(byte >> 4) : uint8_t(byte & 0x0F);",
        "}",
        "",
        "} // namespace ol::arabicGlyphs",
        "",
    ]
    return "\n".join(lines)


def render_sample(glyphs, alpha, path):
    """Draw shaped sample lines from the packed masks alone, to eyeball them.

    Clusters are (base codepoint, [diacritic codepoints]) in visual
    left-to-right order, already shaped into presentation forms.
    """
    by_codepoint = {glyph.codepoint: glyph for glyph in glyphs}
    lines = [
        # السلام عليكم, with shadda/fatha/damma marks on their base letters
        [(0xFEE2, [0x0652]), (0xFEDC, [0x064F]), (0xFEF4, [0x0652]), (0xFEE0, [0x064E]), (0xFECB, [0x064E]),
         (0x0020, []),
         (0xFEE1, [0x064F]), (0xFEFC, []), (0xFEB4, [0x064E]), (0xFEDF, [0x0651, 0x064E]), (0xFE8D, [])],
        # مصر ١٢٣٤٥؟ ، ؛
        [(0x061B, []), (0x0020, []), (0x060C, []), (0x061F, []), (0x0020, []),
         (0x0661, []), (0x0662, []), (0x0663, []), (0x0664, []), (0x0665, []), (0x0020, []),
         (0xFEAE, []), (0xFEBC, []), (0xFEE3, [])],
        # Latin and symbols, logical = visual order
        [(ord(ch), []) for ch in "AnubisVI 0123 - 60° › • × (ok)"],
    ]

    def blit(image, glyph, pen_x, baseline):
        for y in range(glyph.height):
            for x in range(glyph.width):
                nibble = y * glyph.width + x
                byte = alpha[glyph.offset + nibble // 2]
                value = (byte >> 4) if nibble % 2 == 0 else (byte & 0x0F)
                if value:
                    px, py = round(pen_x) + glyph.left + x, baseline - glyph.top + y
                    image.putpixel((px, py), max(image.getpixel((px, py)), value * 17))

    widths = [sum(by_codepoint[base].advance for base, _ in line) / ADVANCE_SCALE for line in lines]
    image = Image.new("L", (round(max(widths)) + 48, 128 * len(lines) + 32), 24)
    draw = ImageDraw.Draw(image)
    for row, line in enumerate(lines):
        baseline = 96 + row * 128
        draw.line([(16, baseline), (image.width - 16, baseline)], fill=64)
        pen_x = 24.0
        for base, marks in line:
            glyph = by_codepoint[base]
            blit(image, glyph, pen_x, baseline)
            for mark in marks:  # zero advance: same origin as the base letter
                blit(image, by_codepoint[mark], pen_x, baseline)
            pen_x += glyph.advance / ADVANCE_SCALE
    image.save(path)


def main():
    repo = Path(__file__).resolve().parents[2]
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--arabic-font", default=ARABIC_FONT)
    parser.add_argument("--latin-font", default=LATIN_FONT)
    parser.add_argument("--out", type=Path,
                        default=repo / "base/core/include/core/arabic_glyphs.hpp")
    parser.add_argument("--sample-out", type=Path, help="also render a sample PNG from the packed masks")
    args = parser.parse_args()

    glyphs, missing = collect(Font(args.arabic_font), Font(args.latin_font))
    alpha = pack_alpha(glyphs)
    text = header_text(glyphs, alpha, missing)
    args.out.parent.mkdir(parents=True, exist_ok=True)
    args.out.write_text(text)
    if args.sample_out:
        render_sample(glyphs, alpha, args.sample_out)
    print(f"{len(glyphs)} glyph entries, {len(alpha)} bytes packed alpha, "
          f"{len(text.encode())} bytes header -> {args.out}")
    print("missing:", ", ".join(f"U+{cp:04X}" for cp in missing) or "none")


if __name__ == "__main__":
    main()
