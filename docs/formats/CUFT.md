# CuFt — raw 8x16 binary ASCII font (`.CuFt`)

A CuFt font is a headerless raw binary font in the classic
`static font[256][16]` layout.  It is 4096 bytes exactly:

```
Courier.CuFt
  glyph[0]   16 bytes   code point 0x00
  glyph[1]   16 bytes   code point 0x01
  ...
  glyph[255] 16 bytes   code point 0xFF
```

## Glyph layout

- 256 glyphs, indexed directly by code point `0x00..0xFF`.
- 16 bytes per glyph = 16 rows, top to bottom.
- Each row is one byte = 8 pixels, **MSB is the leftmost pixel**
  (bit 7 = column 0, bit 0 = column 7).
- There is no header, string table, compression, or per-glyph offset table.
- A reader validates the length (exactly 4096 bytes) and nothing else.

This is the natural binary form of a fixed 8x16 console/desktop face and is
also accepted as `.CuFt` / `.Cuft` / binary resource files.

## First face: `Courier.CuFt`

`tools/cufont/fonts/Courier.CuFt` is extracted from the original Windows
bitmap Courier face (`coure.fon`, 9x16 FNT record) using the primary
8-column plane of each glyph:

- codes `0x20..0xFF` carry the bitmap Courier glyphs (the 9th column of the
  FNT face is dropped to fit the 8-pixel cell);
- codes `0x00..0x1F` are blank;
- ASCII `0x20..0x7E` is the standard printable set.

The same bytes are embedded in the kernel as `src/module/cufont_courier.hpp`
and returned by `cufont::courier()`.  Regenerate with:

```sh
python tools/cufont/generate_courier.py
python tools/cufont/cufont.py verify tools/cufont/fonts/Courier.CuFt
```

## Loading

`include/cufont.hpp` exposes:

```cpp
bool parse_cuft(const u8* blob, usize size, Font& font);
bool load(const u8* blob, usize size, FontData& out, u32 pixel_height = 16);
bool load_file(const char* path, FontData& out, u32 pixel_height = 16);
```

`load()` auto-detects CUF1 (`CUF1` magic), TrueType (`0x00010000`, `true`,
`ttcf`, or `OTTO`), and otherwise a 4096-byte CuFt image.  For CuFt the
bitmap view points into the source blob; `load_file()` keeps its own copy
until `release()` is called.

`row_bits(font, glyph, row)` converts the MSB-first byte into the shared
16-bit row mask (bit 0 = leftmost pixel) so the framebuffer renderer draws
CuFont v1, CuFt, and rasterized TrueType faces through one path.

## Desktop font selection

At startup the desktop loads the first valid font from:

```
/disk1/system/fonts/Courier.CuFt
/disk1/system/fonts/desktop.ttf
/disk1/system/fonts/Desktop.ttf
/disk1/system/fonts/font.ttf
/disk1/fonts/Courier.CuFt
/disk1/fonts/desktop.ttf
/disk1/Courier.CuFt
/disk1/desktop.ttf
/disk1/font.ttf
```

If none exists it falls back to the embedded `Courier.CuFt`.  The serial log
prints `GUI: loaded <path>` and `GUI: font <family> <style> <W>x<H> (<kind>)`
so the selected face is visible from the shell.
