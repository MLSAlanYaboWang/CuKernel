# CuIc v1 — icon archive

A CuIc is an MXA container with the extension `.cuic`.

```
icon.cuic
  32x32.png      required, PNG, exactly 32x32
  64x64.png      required, PNG, exactly 64x64
  128x128.png    required, PNG, exactly 128x128
  meta           optional key=value text
```

PNG is required in v1 (8-bit RGB/RGBA, non-interlaced or Adam7).  A reader
validates the PNG signature, IHDR dimensions and CRC of every chunk before
use.  Members are stored uncompressed in the MXA container so a kernel icon
loader can map them directly; host tools may recompress the outer archive.

The desktop shell selects 32, 64, or 128 by requested draw size and falls
back upward when a size is missing (v1 requires all three, so fallback is
only for forward compatibility).
