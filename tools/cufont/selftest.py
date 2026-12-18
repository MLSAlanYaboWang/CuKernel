#!/usr/bin/env python3
"""CuFont self-test: validate Courier.CuFt and the CuFont v1 container."""

from __future__ import annotations

import struct
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parent.parent
sys.path.insert(0, str(HERE))

from cufont import (  # noqa: E402
    CUFT_HEIGHT, CUFT_SIZE, CUFT_WIDTH, CuFontError, build_font, parse_cuft,
    read_cufo, read_font,
)

COURIER = HERE / "fonts" / "courier.cufo"
CUFT = HERE / "fonts" / "Courier.CuFt"
EMBEDDED = REPO / "src" / "module" / "cufont_courier.hpp"


def glyph_rows(blob: bytes, code: int) -> list[int]:
    base = code * 16
    return list(blob[base:base + 16])


def check_cuft() -> None:
    blob = CUFT.read_bytes()
    info = parse_cuft(blob)
    assert info["cell_width"] == CUFT_WIDTH == 8, info
    assert info["cell_height"] == CUFT_HEIGHT == 16, info
    assert info["first_codepoint"] == 0, info
    assert info["glyph_count"] == 256, info
    assert info["bytes_per_glyph"] == 16, info
    assert len(blob) == CUFT_SIZE, len(blob)
    # Controls are blank; space is blank.
    for code in list(range(0x20)) + [0x20]:
        assert not any(glyph_rows(blob, code)), f"code 0x{code:02x} not blank"
    # Printable ASCII carries ink, and the classic glyph shapes are intact.
    for code in range(0x21, 0x7F):
        assert any(glyph_rows(blob, code)), f"code 0x{code:02x} is blank"
    assert glyph_rows(blob, ord("!"))[3] == 0x08
    assert glyph_rows(blob, ord("A"))[3] == 0x38
    assert glyph_rows(blob, ord("B"))[3] == 0x7E
    assert glyph_rows(blob, ord("H"))[3] == 0xE3
    assert glyph_rows(blob, ord("g"))[15] == 0x3C
    # Extended codes 0x80..0xFF come from the FNT face.
    assert any(glyph_rows(blob, 0xA9)), "extended glyph 0xA9 is blank"
    # The embedded header must carry the same bytes.
    text = EMBEDDED.read_text(encoding="utf-8")
    values = []
    for line in text.splitlines():
        line = line.strip()
        if line.startswith("0x"):
            values.extend(int(token.rstrip(","), 16)
                          for token in line.split() if token.startswith("0x"))
    assert bytes(values) == blob, "cufont_courier.hpp is stale"


def check_cufo() -> None:
    info = read_cufo(COURIER)
    assert info["family"] == "Courier", info
    assert info["style"] == "Regular", info
    assert info["cell_width"] == 9 and info["cell_height"] == 16, info
    assert info["first_codepoint"] == 32, info
    assert info["glyph_count"] == 95, info
    assert info["bytes_per_glyph"] == 32, info
    blob = COURIER.read_bytes()
    assert build_font(info["data"]) == blob, "container is not canonical"
    data = info["data"]

    def rows(code: int) -> list[int]:
        offset = info["bitmap_offset"] + (code - info["first_codepoint"]) * \
            info["bytes_per_glyph"]
        out = []
        for row in range(16):
            out.append(struct.unpack_from("<H", data, offset + row * 2)[0])
        return out

    # Bit 0 is the leftmost pixel.  Check the two planes were merged: the
    # 9-pixel H has symmetric 3-pixel serifs on rows 3 and 12.
    assert rows(ord("B"))[3] == 0x7E
    assert rows(ord("H"))[3] == 0x1C7  # 0xe3 reversed + column 8
    assert rows(ord("H"))[12] == 0x1C7
    assert rows(ord("A"))[12] == 0x1C7
    assert not any(rows(32)), "space glyph is not blank"


def check_auto_detect() -> None:
    assert read_font(CUFT)["format"] == "CuFt"
    assert read_font(COURIER)["format"] == "CuFont v1"
    try:
        parse_cuft(b"\x00" * 10)
    except CuFontError:
        pass
    else:
        raise AssertionError("short CuFt was accepted")


def main() -> int:
    try:
        check_cuft()
        check_cufo()
        check_auto_detect()
        print("[cufont] Courier.CuFt 8x16: 256 glyphs, 4096 bytes; "
              "Courier 9x16: 95 glyphs, canonical container")
        return 0
    except (CuFontError, AssertionError, OSError) as exc:
        print(f"[cufont] FAIL: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
