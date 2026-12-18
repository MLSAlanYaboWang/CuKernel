#!/usr/bin/env python3
"""CuFont tools — CuFont v1 (``.cufo``) and raw CuFt (``.CuFt``) fonts.

A CuFont v1 container is an MXA archive with one ``font.bin`` member: a
fixed 64-byte header, a UTF-8 family/style string table, and a packed glyph
bitmap array.  A CuFt file is raw binary: 256 glyphs x 16 rows x 1 byte
(8x16, MSB-left), exactly 4096 bytes for codes 0x00..0xFF.
Each glyph is a fixed ``bytes_per_glyph`` block of ``cell_height`` rows; a row
stores ``cell_width`` pixels MSB-first with one bit per pixel, and the bit
order inside a byte is the same as the kernel framebuffer (bit 0 is the
leftmost pixel in a 16-bit row).

    font.bin
      0x00  CuFontHeader (64 bytes)
      ...   family\\0style\\0
      ...   glyph[0] glyph[1] ...
"""

from __future__ import annotations

import argparse
import struct
import sys
from pathlib import Path

TOOL_DIR = Path(__file__).resolve().parent
REPO = TOOL_DIR.parent.parent
sys.path.insert(0, str(REPO / "tools" / "mxa"))

try:
    from mxa import MxaReader, build_archive
except ImportError as exc:  # pragma: no cover
    raise SystemExit(f"cufont: cannot import MXA: {exc}")

MAGIC = 0x31465543  # 'CUF1'
VERSION = 1
HEADER_SIZE = 64
HEADER = struct.Struct("<IHHIIIIHHHHIIIIIIII")

# CuFt: raw 8x16 ASCII font, 16 bytes per character for codes 0x00..0xFF.
CUFT_GLYPH_COUNT = 256
CUFT_WIDTH = 8
CUFT_HEIGHT = 16
CUFT_BYTES_PER_GLYPH = 16
CUFT_SIZE = CUFT_GLYPH_COUNT * CUFT_BYTES_PER_GLYPH  # 4096


class CuFontError(Exception):
    pass


def _require(condition: bool, message: str) -> None:
    if not condition:
        raise CuFontError(message)


def parse_font(blob: bytes) -> dict:
    _require(isinstance(blob, (bytes, bytearray)), "font data must be bytes")
    blob = bytes(blob)
    _require(len(blob) >= HEADER_SIZE, "font.bin is smaller than 64 bytes")
    (magic, version, header_size, flags, family_offset, style_offset,
     string_size, cell_width, cell_height, ascent, descent, first, count,
     bytes_per_glyph, table_offset, bitmap_offset, bitmap_size,
     reserved0, reserved1) = HEADER.unpack_from(blob, 0)
    _require(magic == MAGIC, f"bad CuFont magic 0x{magic:08x}")
    _require(version == VERSION, f"unsupported CuFont version {version}")
    _require(header_size == HEADER_SIZE, "CuFont header_size must be 64")
    _require(flags == 0, "CuFont flags must be zero")
    _require(0 < cell_width <= 64 and 0 < cell_height <= 128,
             "CuFont cell dimensions are out of range")
    _require(ascent <= cell_height, "CuFont ascent exceeds cell height")
    _require(descent <= cell_height - ascent,
             "CuFont descent exceeds cell height")
    _require(count > 0 and count <= 65536, "CuFont glyph count is invalid")
    expected = ((cell_width + 15) // 16) * 2 * cell_height
    _require(bytes_per_glyph == expected,
             f"CuFont bytes_per_glyph is {bytes_per_glyph}, expected {expected}")
    _require(HEADER_SIZE + string_size <= len(blob),
             "CuFont string table is out of bounds")
    _require(table_offset == HEADER_SIZE + string_size,
             "CuFont table offset does not follow the string table")
    _require(bitmap_offset == table_offset,
             "CuFont v1 has no per-glyph offset table")
    _require(bitmap_size == count * bytes_per_glyph,
             "CuFont bitmap size disagrees with the glyph count")
    _require(bitmap_offset + bitmap_size <= len(blob),
             "CuFont bitmap is out of bounds")
    _require(reserved0 == 0 and reserved1 == 0,
             "CuFont reserved fields must be zero")
    strings = blob[HEADER_SIZE:HEADER_SIZE + string_size]
    _require(0 <= family_offset < len(strings), "CuFont family is out of bounds")
    _require(0 <= style_offset < len(strings), "CuFont style is out of bounds")

    def cstr(offset: int, what: str) -> str:
        end = strings.find(b"\x00", offset)
        _require(end >= 0, f"CuFont {what} is not NUL-terminated")
        try:
            return strings[offset:end].decode("utf-8")
        except UnicodeDecodeError as exc:
            raise CuFontError(f"CuFont {what} is not UTF-8: {exc}") from exc

    return {
        "magic": magic,
        "version": version,
        "flags": flags,
        "family": cstr(family_offset, "family"),
        "style": cstr(style_offset, "style"),
        "cell_width": cell_width,
        "cell_height": cell_height,
        "ascent": ascent,
        "descent": descent,
        "first_codepoint": first,
        "glyph_count": count,
        "bytes_per_glyph": bytes_per_glyph,
        "bitmap_offset": bitmap_offset,
        "bitmap_size": bitmap_size,
        "data": blob,
    }


def parse_cuft(blob: bytes) -> dict:
    """Validate and describe a raw ``.CuFt`` 8x16 binary font."""
    _require(isinstance(blob, (bytes, bytearray)), "CuFt data must be bytes")
    blob = bytes(blob)
    _require(len(blob) == CUFT_SIZE,
             f"CuFt must be exactly {CUFT_SIZE} bytes, got {len(blob)}")
    return {
        "format": "CuFt",
        "family": "Courier",
        "style": "Regular",
        "cell_width": CUFT_WIDTH,
        "cell_height": CUFT_HEIGHT,
        "ascent": 13,
        "descent": 3,
        "first_codepoint": 0,
        "glyph_count": CUFT_GLYPH_COUNT,
        "bytes_per_glyph": CUFT_BYTES_PER_GLYPH,
        "rows": "8-bit MSB-first",
        "data": blob,
    }


def parse_font_auto(blob: bytes) -> dict:
    """Parse either a CuFont v1 ``font.bin`` blob or a raw CuFt image."""
    _require(isinstance(blob, (bytes, bytearray)), "font data must be bytes")
    blob = bytes(blob)
    if len(blob) >= 4 and struct.unpack_from("<I", blob, 0)[0] == MAGIC:
        info = parse_font(blob)
        info["format"] = "CuFont v1"
        return info
    return parse_cuft(blob)


def build_font(blob: bytes) -> bytes:
    parse_font(blob)
    return build_archive(
        {"font.bin": bytes(blob)},
        compression="none",
        block_size=64 * 1024,
        created="1980-01-01T00:00:00Z",
        tool="cufont/1.0",
        canonical=True,
    )


def build_cufo(font_bin: bytes) -> bytes:
    """Build the MXA ``.cufo`` container from a ``font.bin`` payload."""
    return build_font(font_bin)


def read_cufo(path_or_bytes) -> dict:
    try:
        temporary = None
        source = path_or_bytes
        if isinstance(path_or_bytes, (bytes, bytearray)):
            import tempfile
            temporary = tempfile.NamedTemporaryFile(suffix=".cufo",
                                                    delete=False)
            temporary.write(bytes(path_or_bytes))
            temporary.close()
            source = temporary.name
        reader = MxaReader(Path(source))
        with reader as archive:
            archive.verify()
            names = {member.path for member in archive.members}
            if names != {"font.bin"}:
                raise CuFontError(
                    f"CuFont must contain exactly font.bin, found {sorted(names)}")
            info = parse_font(archive.read_member("font.bin", verify=False))
            info["format"] = "CuFont v1"
            return info
    except CuFontError:
        raise
    except Exception as exc:
        raise CuFontError(f"invalid CuFont container: {exc}") from exc
    finally:
        if temporary is not None:
            Path(temporary.name).unlink(missing_ok=True)


def read_font(path_or_bytes) -> dict:
    """Read a ``.cufo`` container or a raw ``.CuFt`` image."""
    try:
        if isinstance(path_or_bytes, (bytes, bytearray)):
            blob = bytes(path_or_bytes)
        else:
            blob = Path(path_or_bytes).read_bytes()
    except OSError as exc:
        raise CuFontError(f"cannot read font: {exc}") from exc
    if blob[:4] == b"MXA\x00":
        return read_cufo(blob)
    return parse_font_auto(blob)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(prog="cufont", description="CuFont v1 tool")
    sub = parser.add_subparsers(dest="action", required=True)
    inspect = sub.add_parser("inspect", help="print a .cufo/.CuFt summary")
    inspect.add_argument("file", type=Path)
    build = sub.add_parser("build", help="pack a font.bin into a .cufo")
    build.add_argument("font_bin", type=Path)
    build.add_argument("-o", "--output", type=Path, required=True)
    verify = sub.add_parser("verify", help="validate a .cufo or .CuFt")
    verify.add_argument("file", type=Path)
    args = parser.parse_args(argv)
    try:
        if args.action == "inspect":
            info = read_font(args.file)
            for key in ("format", "family", "style", "cell_width",
                        "cell_height", "ascent", "descent", "first_codepoint",
                        "glyph_count", "bytes_per_glyph"):
                print(f"{key}: {info[key]}")
            if "bitmap_size" in info:
                print(f"bitmap_size: {info['bitmap_size']}")
            if "rows" in info:
                print(f"rows: {info['rows']}")
        elif args.action == "build":
            blob = build_font(args.font_bin.read_bytes())
            args.output.write_bytes(blob)
            print(f"wrote {args.output} ({len(blob)} bytes)")
        else:
            info = read_font(args.file)
            print(f"ok: {info['family']} {info['style']} "
                  f"{info['cell_width']}x{info['cell_height']}, "
                  f"{info['glyph_count']} glyphs ({info['format']})")
        return 0
    except (CuFontError, OSError) as exc:
        print(f"cufont: error: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
