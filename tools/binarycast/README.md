# binaryCast

`binaryCast` converts host binaries into MXA-wrapped CuKernel CuEx, CuDL, and
CuSL containers.  It is a dependency-free Python 3 host tool built on the
existing CuKernel tooling (`tools/linker/culinker.py` and `tools/mxa`).

> **Conversion is static.**  Imports are recorded in the output metadata but
> are never bound.  No host runtime, loader, emulator, or host code is
> embedded or executed.  A converted PE/ELF image that depends on imports,
> TLS, or an unsupported relocation is either rejected with a precise
> diagnostic or emitted as metadata-complete but not runnable.

## Usage

```sh
python tools/binarycast/binarycast.py INPUT [-o OUTPUT]
    [--kind cuex|cudl|cusl] [--arch x86_64|aarch64]
    [--sys cu|posix|nt] [--image-base ADDR] [--entry SYMBOL_OR_OFFSET]
    [--inspect] [--verify] [--quiet]

# also works from the tools directory:
cd tools && python -m binarycast INPUT ...
```

Examples:

```sh
# ELF executable -> CuEx
python tools/binarycast/binarycast.py app.elf -o app.cuex --verify

# PIE / ET_DYN at a chosen fixed base (inside the CuKernel user window)
python tools/binarycast/binarycast.py app.elf -o app.cuex --image-base 0x10000000000

# ELF shared object -> CuDL
python tools/binarycast/binarycast.py libfoo.so -o libfoo.cudl --verify

# PE32+ executable -> CuEx (imports are recorded, not bound)
python tools/binarycast/binarycast.py app.exe -o app.cuex --sys nt

# PE32+ DLL -> CuDL
python tools/binarycast/binarycast.py lib.dll -o lib.cudl --sys nt

# Static archive -> CuSL
python tools/binarycast/binarycast.py libfoo.a -o libfoo.cusl --verify

# Inspect or verify without converting
python tools/binarycast/binarycast.py app.cuex --inspect --verify

# Repackage/passthrough a CuEx with a new arch/sys tag
python tools/binarycast/binarycast.py app.cuex --kind cuex -o app2.cuex \
    --arch aarch64 --sys posix
```

`--entry` accepts a symbol name, an absolute address, or an image-base
offset.  `--image-base` selects the fixed base for an ET_DYN, PE, or raw
image; an ET_DYN/raw image has a default inside the CuKernel user window,
while a PE keeps its preferred `ImageBase` unless overridden.  A linked
`ET_EXEC` must not be rebased because its absolute addresses are already
resolved.

`--inspect` never writes an output.  `--verify` re-opens the converted output
and runs the full MXA/table validator before reporting success; the tool
writes through a temporary file and only replaces the destination after
verification succeeds.

## Output container

The output is an MXA archive in the CuKernel kernel profile (canonical CBOR,
uncompressed, 64 KiB blocks, deterministic member order):

```
root/magic       64-byte CuMagic
root/manifest    96-byte CuManifest header + fixed tables
root/strings     shared UTF-8 string table
seg/<n>          loadable segments (CuEx/CuDL)
object/<name>    relocatable object members (CuSL)
```

The CuMagic layout follows CuLinker's `<8sHHHHIIIIQII` fields, with the
formerly reserved `u32` at byte 44 split into:

| Offset | Field | Values |
|--------|-------|--------|
| 44 | `arch` (u16) | 0 = any/legacy, 1 = x86_64, 2 = aarch64 |
| 46 | `sys` (u16)  | 0 = any/legacy, 1 = cu, 2 = posix, 3 = nt |

Bytes 48..63 of the magic are zero.  An image that puts a different value
there (for example, an older experimental layout that wrote `arch` as a
`u32` at byte 44) is rejected by `--verify` instead of being misread.

`root/manifest` preserves the CuLinker record layout
`<IHH` + 17 × `u32` + `4xQII` (96 bytes) and the CuSegment/CuSymbol/CuImport/
CuExport records from `docs/formats/MXA-DRAFT.md`.

CuDL additionally carries `import.tab`, `export.tab`, `symbol.tab`,
`soname.tab`, and an empty `depend.tab` member.  CuSL additionally carries the
CuPack-shaped `object/object.tab` and `symbol.tab` member views from
`docs/formats/SPEC.md`, alongside the MXA manifest's object/symbol records.

`--inspect` reports the format, arch, sys, entry, and segment/object/import/
export/symbol counts.  `--verify` checks the MXA hashes, magic/kind
agreement, manifest bounds, sorted names, W^X, segment/object overlap,
entry-point placement, symbol ranges, and the auxiliary CuDL/CuSL tables.

## Determinism

* MXA members are sorted by UTF-8 path bytes.
* The MXA creation time is `SOURCE_DATE_EPOCH` when set, otherwise
  `1970-01-01T00:00:00Z`.
* Member tables, symbols, imports, and exports are packed in a fixed order.
* The 64-bit `build_id` is derived only from segment/object bytes and symbols.
* The selftest converts the same input twice and compares the output bytes.

## Supported / unsupported matrix

### ELF64

| Input | Result | Notes |
|-------|--------|-------|
| `ET_EXEC` ELF64 LE, x86-64/ARM64 | CuEx | PT_LOAD segments, entry, `.symtab`/`.dynsym` symbols |
| `ET_DYN` `.elf` (PIE) | CuEx | rebased to `--image-base` (default `0x10000000000`, 1 TiB) |
| `ET_DYN` `.so` | CuDL | exports from defined `.dynsym` symbols; default base `0x11000000000` (1 TiB + 4 GiB) |
| `ET_REL` | inspect only | conversion refused; pack objects into `.a`/`.lib` for CuSL |

Applied relocations: `R_*_RELATIVE`, and 64-bit `ABS64` / `GLOB_DAT` /
`JUMP_SLOT` that reference a symbol defined inside the same image.  They are
applied once, statically, at the chosen base; the output has no `reloc.tab`.

Rejected with a diagnostic: ELF32, big-endian ELF, unsupported machines,
W+X or non-readable `PT_LOAD`, TLS, `DT_NEEDED`, unresolved global dynamic
imports, `COPY`/`IRELATIVE`/TLS/GOT/32-bit and every other relocation type,
and relocation targets in zero-fill bytes.

### PE32+

| Input | Result | Notes |
|-------|--------|-------|
| PE32+ x86-64/ARM64 `.exe` | CuEx | sections at `ImageBase`; entry from `AddressOfEntryPoint` |
| PE32+ x86-64/ARM64 `.dll` | CuDL | `import.tab`/`export.tab`/`symbol.tab`/`soname.tab` metadata |
| PE32 (32-bit) | rejected | only PE32+ is converted |
| machine other than `0x8664`/`0xaa64` | rejected | |

RVA→file-offset translation uses the section table.  When `--image-base`
differs from the preferred base, `IMAGE_REL_BASED_DIR64` fixups are applied
statically; `ABSOLUTE` padding is ignored.  Rejected: W+X sections,
`HIGHLOW`/`HIGH`/`LOW`/other base relocations, rebasing without a base
relocation directory, PE TLS, managed .NET/CLR images, and forwarded
exports.  Ordinal-only exports are skipped with a warning because they have
no portable name.

PE imports (including delay imports) are parsed and recorded, including the
DLL name and symbol/ordinal.  The IAT bytes are copied unchanged and are **not
bound**.  The Beta 1.1 CuEx loader rejects non-zero import/export counts, so
such a CuEx is metadata-complete but not runnable until a loader implements
binding.

### ar archives

| Input | Result | Notes |
|-------|--------|-------|
| GNU/BSD/MSVC `!<arch>` `.a`/`.lib` | CuSL | members under `object/` |
| thin archive `!<thin>` | rejected | members live outside the archive |

Each member is copied byte-for-byte.  ELF64 `ET_REL` members are scanned for
defined global/weak symbols and produce `object/object.tab` and `symbol.tab`.
COFF members from MSVC `.lib` archives are **repackaged unchanged**, not
translated to ELF64; the tool warns about them and records no symbols for
them.  Archives that mix architectures are rejected.

### Other inputs

| Input | Result |
|-------|--------|
| raw binary | CuEx with one R+X segment; `--entry` required; arch `any` unless `--arch` |
| MXA CuEx/CuDL/CuSL | inspect/verify; rewrap only to the same kind |
| MXA CuCm | inspect; extract the selected arch payload when it is CuEx/PoEx |
| MXA CuPk | inspect; extract a single matching `prog/` payload |
| MXA CuIc | inspect only |
| MXA CuKm | inspect/verify; no CuEx/CuDL/CuSL passthrough |
| PoEx | inspect/verify; extract the entry member (or nested PoEx) |
| PoDL | inspect/verify; extract a single matching MXA payload |
| PoSL (`.posl`, PoDL magic) | inspect/verify; extract a matching MXA payload |
| raw CuPack CuEx/CuDL/CuSL/CuKM | inspect/verify only; not rewrapped |

`arch` and `sys` defaults: ELF/ar/raw → `cu`, PE → `nt`, passthrough keeps the
input value unless overridden.

The Beta 1.1 user loader maps page-granular segments inside
`[0x10000000000, 0x1ffffff0000)` (1 TiB to 2 TiB minus the 64 KiB stack).
CuEx/CuDL segments are padded at the front to page boundaries so the original
bytes land at their link-time addresses; PT_LOAD/PE sections that would share
a page are rejected because the loader cannot give them distinct
permissions.  An image whose segments fall outside the loader window still
converts, with a warning that the Beta 1.1 loader will reject it.  ET_EXEC
input cannot be rebound safely; relink it inside the window instead.

An explicit `--arch` must match the input machine; it cannot relabel real
x86-64 code as AArch64 during conversion.  (It can relabel a passthrough
container, which is an explicit user request.)

## Limitations

* No import binding, IAT fixups, lazy PLT, GOT rewriting, IFUNC, COPY
  relocations, TLS, or unwinding.
* No PE32, 32-bit ELF, big-endian ELF, .NET/CLR, forwarded exports, or COFF→
  ELF translation.
* `.reloc`, debug, resource, and other non-executable PE sections are mapped
  as ordinary readable segments; section-level discard semantics are not
  reproduced.
* Output images are fixed-base and non-PIE (`PIE` is clear); relocations are
  applied at conversion time, not by the loader.  The MXA `abi` field remains
  `1` (the C ABI tag) for both x86-64 and AArch64.
* Raw CuPack verification checks the header digest and per-member TOC digests;
  it does not verify the `hash` root/file digest or any signature.
* The tool never signs output and never executes input.

## Self-test

```sh
python tools/binarycast/selftest.py
```

The tests synthesize every fixture from bytes (no clang/NASM required) and
cover:

* ELF64 `ET_EXEC` → CuEx, including magic offsets 44/46, segments, entry,
  symbols, and byte-for-byte determinism;
* ELF64 `ET_DYN` with a `RELATIVE` relocation → rebased CuEx;
* ELF64 `ET_DYN` with a non-page-aligned segment → page-padded CuEx;
* ELF64 `.so` with a defined dynamic export → CuDL;
* ar archive → CuSL with `object/*.o`, `object/object.tab`, and `symbol.tab`;
* GNU and MSVC `//` long-name tables; thin archives rejected;
* PE32+ one-section executable → CuEx;
* PE32+ DLL with one import and one export → CuDL metadata tables;
* W+X rejection for ELF and PE, unsupported machines, PE32 rejection, PE
  rebase without relocations;
* PoEx inspect/verify/extraction;
* inspect-does-not-convert, incompatible rewrap rejection, arch/sys
  passthrough override, and `python -m binarycast`.
