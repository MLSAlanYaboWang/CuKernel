# CuFormats

This directory defines the four CuKernel binary formats and the reference
container they share.

| Document | Contents |
|----------|----------|
| [`SPEC.md`](SPEC.md) | Normative CuPack v1 specification for CuEx, CuDL, CuSL, and CuKM |
| [`MXA-DRAFT.md`](MXA-DRAFT.md) | Earlier MXA-based container draft, retained for transport-level details |

## Quick summary

All four formats are **CuPack** files: a fixed 256-byte header, a sorted
64-byte-entry table of contents, a UTF-8 string table, and named members.

| Format | Kind | Root layout |
|--------|------|-------------|
| **CuEx** | 1 | `magic`, `version`, `hash`, `process.tab`, `import.tab`, `binary/…`, `resource/…` |
| **CuDL** | 2 | `magic`, `version`, `hash`, `soname.tab`, `export.tab`, `depend.tab`, `binary/…`, `resource/…` |
| **CuSL** | 3 | `magic`, `version`, `hash`, `object/object.tab`, `object/*.o`, `symbol.tab` |
| **CuKM** | 4 | `magic`, `version`, `hash`, `module.tab`, `capability.tab`, `binary/…`, `resource/…` |

The proposed tree maps directly onto members:

```
/a.CuEx/
    magic                 synthetic view of header bytes 0..8
    version               CuVersion (64 bytes)
    hash                  CuHash (128 bytes)
    import.tab            imports and library references
    process.tab           stack, heap, entry, interpreter, uid/gid
    binary/
        a.bin             simple profile: one flat R+X image
        binary.tab        optional sectioned profile
        function.binary.tab
        function.resource.tab
    resource/
        resource.tab
        xxx.png
```

Added beyond the original sketch:

- `toc.tab` / `string.tab` synthetic views for generic tools;
- `export.tab`, `symbol.tab`, `reloc.tab`, `depend.tab`, `capability.tab`;
- `process.tab` for CuEx, `soname.tab` for CuDL, `module.tab`/`param.tab` for
  CuKM, `object/object.tab` for CuSL;
- full `hash` record with file and root digests, optional Ed25519 signature;
- ABI and format versioning, required/optional feature bits;
- per-member 128-bit digests, deterministic layout, alignment and compression
  rules;
- W^X, capability, and dependency validation on the load path.

The kernel consumes CuPack directly. MXA remains an optional outer transport.


## Beta 1.1.0 additions

| Document | Contents |
|----------|----------|
| [`CUCM.md`](CUCM.md) | CuCm multi-architecture command module (MXA) |
| [`CUSH.md`](CUSH.md) | CuSh shell script language and AutoRun |
| [`CUPK.md`](CUPK.md) | CuPk software package and dependency rules |
| [`CUIC.md`](CUIC.md) | CuIc 32/64/128 icon archive, optional raw `CUIR` members |
| [`CUFS.md`](CUFS.md) | CuFS v1 on-disk filesystem |

## Beta 1.2.0 additions

| Document | Contents |
|----------|----------|
| [`CUFO.md`](CUFO.md) | CuFont v1 bitmap font, CuFt, and TrueType loading; Courier 9x16 |
| [`CUFT.md`](CUFT.md) | CuFt raw 8x16 binary ASCII font (`Courier.CuFt`, 16 bytes/char, 0x00..0xFF) |
| [`CUDV.md`](CUDV.md) | CuDv v1 dual-architecture driver package |
| [`CUCM.md`](CUCM.md) | CuCm now carries `resource/*` members (desktop CuIc icons) |
