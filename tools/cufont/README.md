# CuFont tools

- `cufont.py` — build/inspect/verify `.cufo` containers, CuFont v1 `font.bin`,
  and raw `.CuFt` files.
- `generate_courier.py` — regenerate the embedded Courier faces from the
  Windows bitmap FON `coure.fon` (the original bitmap Courier, not Courier
  New).  The generated files are checked in, so normal builds need no host
  font.
- `fonts/Courier.CuFt` — raw 8x16 binary ASCII font: 256 glyphs x 16 bytes,
  codes `0x00..0xFF`, MSB-left rows (4096 bytes).  This is the embedded
  kernel default loaded by `cufont::courier()` and `cufont::load()`.
- `fonts/courier.cufo` — CuFont v1 9x16 face (ASCII 32..126) for browser and
  interchange use.
- `selftest.py` — validates `Courier.CuFt` (size, blank controls/space, glyph
  shapes, embedded header match), the 9x16 metrics and two-plane merge, the
  95-glyph coverage, and canonical `.cufo` bytes.

```sh
python tools/cufont/selftest.py
python tools/cufont/cufont.py inspect tools/cufont/fonts/Courier.CuFt
python tools/cufont/cufont.py verify tools/cufont/fonts/courier.cufo
```

The kernel default is `cufont::courier()` (Courier.CuFt 8x16);
`framebuffer::set_text_font()` selects it.  `cufont::load()` /
`cufont::load_file()` also accept `.cufo` and TrueType `.ttf` faces.  The
shell console keeps its 10x16 Consolas-derived face.
