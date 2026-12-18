# CuFont — bitmap font (`.cufo`), CuFt, and TrueType

CuFont is the kernel's text face loader.  It accepts three encodings behind
one renderer:

| Encoding | Container | Notes |
|----------|-----------|-------|
| CuFont v1 | `.cufo` MXA with `font.bin` | 64-byte header, fixed-cell 16-bit rows |
| CuFt | raw `.CuFt` binary | 4096 bytes, 8x16, 16 bytes/char, codes 0x00..0xFF; see [`CUFT.md`](CUFT.md) |
| TrueType | `.ttf` / `.ttc` | `glyf` outlines rasterized on load to ASCII 32..126 |

## CuFont v1 (`font.bin`)

A `.cufo` is an MXA container with one `font.bin` member.  It stores a fixed
cell bitmap face: a 64-byte header, a UTF-8 family/style string table, and one
glyph block per covered code point.

```
courier.cufo                 MXA, canonical, uncompressed
  font.bin                   required
```

All fields are little-endian.

| Offset | Size | Field |
|--------|------|-------|
| 0x00 | 4 | magic `'CUF1'` = `0x31465543` |
| 0x04 | 2 | version = 1 |
| 0x06 | 2 | header size = 64 |
| 0x08 | 4 | flags, must be 0 |
| 0x0C | 4 | family string offset |
| 0x10 | 4 | style string offset |
| 0x14 | 4 | string table size |
| 0x18 | 2 | cell width |
| 0x1A | 2 | cell height |
| 0x1C | 2 | ascent (baseline from the top) |
| 0x1E | 2 | descent |
| 0x20 | 4 | first code point |
| 0x24 | 4 | glyph count |
| 0x28 | 4 | bytes per glyph |
| 0x2C | 4 | table offset (v1: header + strings, no table) |
| 0x30 | 4 | bitmap offset |
| 0x34 | 4 | bitmap size |
| 0x38 | 4 | reserved, 0 |
| 0x3C | 4 | reserved, 0 |

Rules:

- `0 < cell_width <= 16`, `0 < cell_height <= 128`, `ascent + descent <=
  cell_height`.
- `bytes_per_glyph = ceil(cell_width / 16) * 2 * cell_height`.
- `bitmap_size = glyph_count * bytes_per_glyph`.
- `table_offset = bitmap_offset = 64 + string_size`.
- Every glyph is `cell_height` rows of two bytes (16-bit little-endian).  Bit
  0 is the leftmost pixel, bit `cell_width-1` the last used bit.
- The family and style offsets point into the string table at `64`; both are
  NUL-terminated UTF-8.
- Unknown flags, versions, or offsets are rejected.  A reader never guesses a
  glyph size.

## First faces: Courier.CuFt and Courier 9x16

`tools/cufont/fonts/Courier.CuFt` is the default desktop face: a raw 8x16
binary font covering `0x00..0xFF` (see [`CUFT.md`](CUFT.md)).  It is the
Windows bitmap FNT face named `Courier` (`coure.fon`), primary 8-column
plane, and is embedded in `src/module/cufont_courier.hpp`.

`tools/cufont/fonts/courier.cufo` keeps the same FNT face as CuFont v1 at
9x16 for ASCII 32..126.  The FNT stores each glyph as two 16-byte planes:
rows 0..15 of columns 0..7, then column 8 in bit 7 of each row.  The
generator merges both planes into the 9-bit CuFont rows.

```sh
python tools/cufont/generate_courier.py
python tools/cufont/cufont.py verify tools/cufont/fonts/Courier.CuFt
python tools/cufont/cufont.py verify tools/cufont/fonts/courier.cufo
```

The generated data is checked in; a normal build does not read host fonts.

## TrueType (`.ttf` / `.ttc`)

`cufont::load()`/`load_file()` detect sfnt TrueType files (`0x00010000`,
`true`, `typ1`, or `.ttc` first face) and rasterize ASCII 32..126 at the
requested pixel height (6..16, default 16):

- tables: `head`, `hhea`, `maxp`, `hmtx`, `cmap` (formats 4 and 12), `loca`,
  `glyf`, optional `name`;
- top-level simple glyphs with quadratic Bézier contours, plus translated
  and scaled composite components up to depth 4;
- nonzero-winding scanline fill with 2x2 supersampling, output as a 16-pixel
  wide 16-bit-row glyph buffer with bit 0 = leftmost pixel;
- per-glyph horizontal advances from `hmtx` so proportional faces render with
  correct spacing (`Font.advances`), while `cell_width` remains the 16-pixel
  glyph stride;
- CFF/`OTTO` outlines, colour tables, variation axes, and hinting bytecode
  are not interpreted; unsupported or malformed faces are rejected.

The TTF rasterizer allocates its scratch workspace on the kernel heap during
load and releases it afterwards, so it does not grow the static image.

## Kernel API

`include/cufont.hpp`:

```cpp
bool parse(const u8* blob, usize size, Font& font);        // CUF1 font.bin
bool parse_cuft(const u8* blob, usize size, Font& font);   // 4096-byte CuFt
bool load(const u8* blob, usize size, FontData& out, u32 pixel_height = 16);
bool load_file(const char* path, FontData& out, u32 pixel_height = 16);
void release(FontData& out);
const u8* glyph(const Font&, u32 codepoint);
u16 row_bits(const Font&, const u8* glyph, u32 row);
u32 advance(const Font&, u32 codepoint);
const Font* courier();
```

`FontData` owns any heap blocks (a file copy for CuFont/CuFt, or the
rasterized glyph/advance buffers for TrueType).  `framebuffer::set_text_font()`
selects a face; `draw_text` uses `advance()` per character so both fixed and
proportional fonts work, and `text_width()` sums the same advances.
