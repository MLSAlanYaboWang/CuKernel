# CuIc v1 — icon archive

A CuIc is an MXA container with the extension `.cuic`.

```
icon.cuic
  32x32.png      required, PNG, exactly 32x32
  64x64.png      required, PNG, exactly 64x64
  128x128.png    required, PNG, exactly 128x128
  32x32.rgba     optional, raw CUIR pixels
  64x64.rgba     optional
  128x128.rgba   optional
  meta           optional key=value text
```

PNG is required in v1 (8-bit RGB/RGBA, non-interlaced or Adam7).  A reader
validates the PNG signature, IHDR dimensions and CRC of every chunk before
use.  Members are stored uncompressed in the MXA container so a kernel icon
loader can map them directly; host tools may recompress the outer archive.

## Raw `CUIR` members

The kernel has no PNG decoder, so a writer may add a raw RGBA member for each
size.  The PNG members remain mandatory for interchange and are validated by
`cuco`.  A raw member is a 16-byte header followed by top-down RGBA8888
pixels:

| Offset | Size | Field |
|--------|------|-------|
| 0x00 | 4 | magic `'CUIR'` = `0x52495543` |
| 0x04 | 2 | version = 1 |
| 0x06 | 2 | header size = 16 |
| 0x08 | 4 | width |
| 0x0C | 4 | height |
| 0x10 | width*height*4 | RGBA pixels |

The member name is `NNxNN.rgba`, for example `32x32.rgba`.  Width and height
must equal `NN`, and the pixel length must match exactly.

The desktop reads `resource/*.cuic` from `cudesktop.cukm` and selects 32, 64,
or 128 by requested draw size, preferring the smallest size at or above the
request.  When no raw member exists the desktop falls back to its built-in
tile icons.

## Host tool

`cuco.cuic.build_cuic(pngs, rgba)` builds both member families.  The
`cudesktop` builder generates the CooperOS icon set deterministically without
an image library.
