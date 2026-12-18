#!/usr/bin/env python3
"""Generate Courier.CuFt and courier.cufo from a Windows bitmap FON.

Windows still ships genuine bitmap Courier faces (``coure.fon``), not the
Courier New vector face.  The 9x16 FNT resource holds two bit planes: the
first 16 bytes of each glyph are rows 0..15 of columns 0..7 (MSB is the
leftmost pixel), and the second 16 bytes hold column 8 in bit 7 of each row.

The generated files are checked in, so a normal build does not need the
Windows font.  Run this script only when refreshing the embedded fonts:

    python tools/cufont/generate_courier.py

Outputs:

* ``tools/cufont/fonts/Courier.CuFt`` — 8x16 raw binary ASCII font, 16 bytes
  per character for codes 0x00..0xFF (4096 bytes).  This is the format the
  kernel embeds and loads by default.
* ``tools/cufont/fonts/courier.cufo`` — CuFont v1 9x16 face, ASCII 32..126.
* ``src/module/cufont_courier.hpp`` — the CuFt bytes embedded in the kernel.
"""

from __future__ import annotations

import struct
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent
REPO = ROOT.parent.parent
FONT_PATH = Path("C:/Windows/Fonts/coure.fon")
FACE_WIDTH = 9
FACE_HEIGHT = 16
CELL_WIDTH = 9
CELL_HEIGHT = 16
ASCENT = 13
DESCENT = 3
FIRST = 32
LAST = 126
GLYPH_STRIDE = 32  # 16 rows: 8-bit primary plane + 8-bit column-8 plane

FONT_MAGIC = 0x31465543  # 'CUF1'
HEADER_SIZE = 64


def _courier_fnt(raw: bytes) -> bytes:
    """Return the 9x16 bitmap Courier FNT inside a Windows ``.fon``.

    ``.FON`` files are NE executables with their resource table in a format
    that varies between Windows versions.  The font payload itself is a plain
    FNT record, so scan for a valid FNT header whose face name is ``Courier``
    and whose cell matches the face we want.  This avoids depending on the
    NE resource-table layout.
    """
    if raw[:2] != b"MZ":
        raise SystemExit("Courier source is not an MZ file")
    for offset in range(0, len(raw) - 118):
        version = struct.unpack_from("<H", raw, offset)[0]
        if version not in (0x0200, 0x0300):
            continue
        size = struct.unpack_from("<I", raw, offset + 2)[0]
        if size < 118 or offset + size > len(raw):
            continue
        cell_width = struct.unpack_from("<H", raw, offset + 86)[0]
        cell_height = struct.unpack_from("<H", raw, offset + 88)[0]
        face_offset = struct.unpack_from("<I", raw, offset + 105)[0]
        if face_offset >= size:
            continue
        face = raw[offset + face_offset:offset + size].split(b"\x00", 1)[0]
        if (face == b"Courier" and cell_width == FACE_WIDTH and
                cell_height == FACE_HEIGHT):
            return raw[offset:offset + size]
    raise SystemExit("no 9x16 bitmap Courier FNT found")


def _glyph_record(resource: bytes, code: int) -> bytes:
    """Return the 32-byte two-plane bitmap for ``code``."""
    first = resource[95]
    last = resource[96]
    if code < first or code > last:
        return bytes(16) + bytes(16)
    width, offset = struct.unpack_from("<HH", resource, 118 + (code - first) * 4)
    if width != FACE_WIDTH:
        raise SystemExit(f"glyph {code} has width {width}, expected {FACE_WIDTH}")
    data = resource[offset:offset + GLYPH_STRIDE]
    if len(data) != GLYPH_STRIDE:
        raise SystemExit(f"glyph {code} bitmap is truncated")
    return data


def _reverse8(value: int) -> int:
    """Reverse the low 8 bits so bit 0 is the leftmost pixel."""
    result = 0
    for bit in range(8):
        if value & (0x80 >> bit):
            result |= 1 << bit
    return result


def _glyph_bits(resource: bytes, code: int) -> list[int]:
    """Return 16 CuFont rows (bit 0 = leftmost) for the 9x16 face."""
    data = _glyph_record(resource, code)
    rows: list[int] = []
    for row in range(CELL_HEIGHT):
        bits = _reverse8(data[row])
        if data[16 + row] & 0x80:
            bits |= 1 << 8
        rows.append(bits)
    return rows


def build_cuft_resource() -> bytes:
    """Build the raw 8x16 ``Courier.CuFt`` image (256 x 16 bytes)."""
    source = _courier_fnt(FONT_PATH.read_bytes())
    glyphs = bytearray()
    for code in range(256):
        glyphs.extend(_glyph_record(source, code)[:16])
    if len(glyphs) != 256 * 16:
        raise SystemExit(f"internal error: CuFt is {len(glyphs)} bytes")
    return bytes(glyphs)


def build_font_resource() -> bytes:
    """Build the corrected CuFont v1 (``font.bin``) 9x16 face."""
    source = _courier_fnt(FONT_PATH.read_bytes())
    glyphs = b"".join(
        b"".join(struct.pack("<H", bits) for bits in _glyph_bits(source, code))
        for code in range(FIRST, LAST + 1)
    )
    bytes_per_glyph = ((CELL_WIDTH + 15) // 16) * 2 * CELL_HEIGHT
    family = b"Courier\x00"
    style = b"Regular\x00"
    strings = family + style
    header = struct.pack(
        "<IHHIIIIHHHHIIIIIIII",
        FONT_MAGIC,
        1,
        HEADER_SIZE,
        0,               # flags
        0,               # family offset
        len(family),     # style offset
        len(strings),
        CELL_WIDTH,
        CELL_HEIGHT,
        ASCENT,
        DESCENT,
        FIRST,
        LAST - FIRST + 1,
        bytes_per_glyph,
        HEADER_SIZE + len(strings),  # table offset (no per-glyph table)
        HEADER_SIZE + len(strings),  # bitmap offset
        len(glyphs),
        0,
        0,
    )
    if len(header) != HEADER_SIZE:
        raise SystemExit(f"internal error: font header is {len(header)} bytes")
    return header + strings + glyphs


def write_header(blob: bytes) -> None:
    lines = [
        "#pragma once",
        "",
        '#include "types.hpp"',
        "",
        "namespace cu {",
        "namespace cufont {",
        "namespace courier_data {",
        "",
        "// Courier.CuFt: 8x16 bitmap Courier for codes 0x00..0xFF, 16 bytes per",
        "// character (row-major, MSB is the leftmost pixel), generated from the",
        "// bitmap face named \"Courier\" (coure.fon).  This is the original",
        "// bitmap Courier, not Courier New.",
        f"constexpr usize SIZE = {len(blob)};",
        "constexpr unsigned char BYTES[SIZE] = {",
    ]
    for start in range(0, len(blob), 16):
        chunk = blob[start:start + 16]
        lines.append("    " + ", ".join(f"0x{byte:02X}" for byte in chunk) + ",")
    lines += [
        "};",
        "",
        "} // namespace courier_data",
        "} // namespace cufont",
        "} // namespace cu",
        "",
    ]
    target = REPO / "src" / "module" / "cufont_courier.hpp"
    target.write_text("\n".join(lines), encoding="utf-8")


def main() -> int:
    cuft = build_cuft_resource()
    font_bin = build_font_resource()
    sys.path.insert(0, str(ROOT))
    from cufont import build_cufo  # noqa: E402

    fonts = ROOT / "fonts"
    fonts.mkdir(parents=True, exist_ok=True)
    (fonts / "Courier.CuFt").write_bytes(cuft)
    (fonts / "courier.cufo").write_bytes(build_cufo(font_bin))
    write_header(cuft)
    print(f"wrote fonts/Courier.CuFt ({len(cuft)} bytes), "
          f"fonts/courier.cufo ({len(font_bin)} font bytes), "
          f"and src/module/cufont_courier.hpp")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
