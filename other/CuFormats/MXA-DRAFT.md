# CuFormats — CuEx, CuDL, CuSL, and CuKM on MXA

This document defines the four CuKernel binary formats as **MXA v1.0
containers**:

| Format | Purpose | Loaded by |
|--------|---------|-----------|
| **CuEx** | executable program | user-mode loader (future) |
| **CuDL** | dynamically linked library | user-mode dynamic linker (future) |
| **CuSL** | static link library | host-side linker (`cutool`) |
| **CuKM** | kernel module | kernel module loader (future) |

MXA owns the container: header, member tree, per-block and per-member
SHA-256, whole-file manifest hash, random access, optional compression. The
Cu\* formats own only the **payload semantics** stored inside that container.

```
[CuEx | CuDL | CuSL | CuKM]        ← outer file
   └── MXA container                ← header / metadata / blocks / index / footer
          ├── root/magic             ← uncompressed, MMAP_OK probe record
          ├── root/manifest          ← fixed little-endian CuManifest
          ├── seg/<n>                ← file-backed loadable segments
          ├── object/<path>          ← CuSL object members
          └── strings / relocs ...
```

The guiding rule is the same one MXA follows: **the container never
interprets the payload, and the payload never depends on the container's
internal block layout**. A Cu\* reader parses MXA once, then works entirely
from member bytes and offsets within those members.

---

## 1. Container profile

All four formats use one MXA profile, called the **kernel profile**:

| MXA setting | Required value | Reason |
|-------------|----------------|--------|
| `hash_algo` | `sha256` | only algorithm MXA v1 supports |
| `comp_algo` | `none` (raw) for CuEx/CuKM | kernel has no decompressor yet |
| `enc_algo` | `null` | encryption is refused, not implemented |
| `CANONICAL_CBOR` | set | deterministic, strict parser |
| `root/magic` | required, 64 bytes | type tag + probe |
| `root/manifest` | required | fixed binary manifest |
| `root/strings` | required | shared string table |

CuSL may use `deflate`, `lzma`, or `zstd`; it is consumed by host tools.
CuDL may use compression only when its target loader reports decompression
support. The kernel profile for CuEx/CuKM is deliberately uncompressed so the
kernel only needs MXA header/index parsing and `memcpy`.

Member paths are flat and stable:

```
root/magic
root/manifest
root/strings
seg/0
seg/1
...
symtab/<name>       optional auxiliary tables
object/<path>       CuSL only
```

MXA sorts `files[]` by UTF-8 path bytes, so member order is deterministic.
Readers must resolve members **by path**, never by index.

### Probe

`root/magic` is written by the MXA writer as one raw, page-aligned `MMAP_OK`
block. Its first 8 bytes identify the format:

| Bytes | Format |
|-------|--------|
| `CUEX\0\0\0\0` | CuEx |
| `CUDL\0\0\0\0` | CuDL |
| `CUSL\0\0\0\0` | CuSL |
| `CUKM\0\0\0\0` | CuKM |

A prober reads the MXA fixed header, Header, Metadata, and Index, then the
single `root/magic` block. It does not need to decompress anything and does
not need the Footer.

---

## 2. Common records

All multi-byte fields are **little-endian**, all records are 8-byte aligned,
and all offsets are byte offsets within the named member unless stated
otherwise. Unknown `flags` bits must be rejected; unknown enum values must be
rejected rather than guessed.

### 2.1 `root/magic` — 64 bytes

```c
struct CuMagic {
    u8  magic[8];        // "CUEX\0\0\0\0" etc.
    u16 version;         // 1
    u16 header_size;     // 64
    u16 kind;            // 1=Ex, 2=DL, 3=SL, 4=KM
    u16 flags;           // format-independent: 1=SIGNED, 2=PIE, 4=STRIPPED
    u32 abi;             // 1 = System V AMD64, C ABI
    u32 manifest_size;   // root/manifest length
    u32 string_size;     // root/strings length
    u32 entry_segment;   // segment index, 0xFFFFFFFF = none
    u64 entry_offset;    // byte offset within entry segment
    u32 kernel_abi;      // CuKM only, 0 otherwise
    u32 reserved;        // must be zero
};
```

`kind` in the magic must agree with `CuManifest.kind`; disagreement is a
format error.

### 2.2 `root/manifest` — `CuManifest`

The manifest is deliberately fixed-layout so a freestanding kernel needs no
CBOR, JSON, or ELF parser. Variable-length data (names, sonames) lives in
`root/strings` and is referenced by offset/length.

```c
struct CuManifest {
    u32 magic;              // 'CUMF' = 0x464D5543
    u16 version;            // 1
    u16 kind;
    u32 size;               // whole manifest length
    u32 flags;
    u32 string_size;
    u32 segment_count;      // CuSegment[segment_count] at segment_table
    u32 segment_table;
    u32 symbol_count;       // CuSymbol[symbol_count] at symbol_table
    u32 symbol_table;
    u32 reloc_count;        // CuReloc[reloc_count] at reloc_table
    u32 reloc_table;
    u32 import_count;       // CuImport[import_count] at import_table
    u32 import_table;
    u32 export_count;       // CuExport[export_count] at export_table
    u32 export_table;
    u32 dep_count;          // CuDependency[dep_count] at dep_table
    u32 dep_table;
    u32 cap_count;          // CuCapability[cap_count] at cap_table
    u32 cap_table;
    u64 build_id;           // arbitrary reproducible build identifier
    u32 abi;                // must equal CuMagic.abi
    u32 reserved;
};
```

### 2.3 Segment

```c
struct CuSegment {
    u32 name;          // string offset: "seg/3" (MXA member path)
    u32 flags;         // 1=R, 2=W, 4=X, 8=BSS (no file bytes)
    u64 vaddr;         // link-time virtual address
    u64 file_size;     // bytes in the member; 0 for BSS
    u64 mem_size;      // >= file_size
    u32 align;         // power of two, >= 16
    u32 reserved;
};
```

Segments are copied to their `vaddr` after the address-space object is
created. The loader chooses the load base for `PIE` images and adds it to
every `vaddr`. `W^X` is enforced: no segment may be both writable and
executable.

### 2.4 Symbol

```c
struct CuSymbol {
    u32 name;          // string offset
    u32 flags;         // 1=GLOBAL, 2=WEAK, 4=FUNC, 8=OBJECT
    u32 segment;       // 0xFFFFFFFF = undefined (import)
    u32 reserved;
    u64 value;         // offset within segment, or 0 if undefined
    u64 size;
};
```

### 2.5 Relocation

```c
struct CuReloc {
    u32 type;          // see below
    u32 symbol;        // symbol index, 0xFFFFFFFF = none
    u32 segment;       // target segment index
    u32 reserved;
    u64 offset;        // offset within target segment
    u64 addend;
};
```

Relocation types for ABI v1:

| Value | Name | Meaning |
|-------|------|---------|
| 1 | `ABS64` | `*(u64*)P = S + A` |
| 2 | `ABS32` | 32-bit truncated absolute |
| 3 | `PC32` | `S + A - P` |
| 4 | `PLT32` | PC-relative call/jump |
| 5 | `RELATIVE64` | `B + A` (PIE / module base) |

The kernel/user loader applies relocations only after every dependency is
mapped. Unsupported types fail the load; there is no best-effort path.

### 2.6 Import / export / dependency / capability

```c
struct CuImport  { u32 name; u32 library; u32 flags; u32 reserved; };
struct CuExport  { u32 name; u32 symbol; u32 flags; u32 reserved; };
struct CuDependency { u32 soname; u32 min_version; u32 flags; u32 reserved; };
struct CuCapability { u32 name; u32 value; u32 reserved0; u32 reserved1; };
```

`library` is a string offset of the soname or `0` for "any"/kernel. `symbol`
is an index into the symbol table. Capabilities are CuKM-only in v1.

---

## 3. CuEx — executable

**Goal:** a self-contained program with one entry point and no unresolved
imports except the system-call ABI.

Required manifest fields:

- `kind = 1`
- at least one segment; exactly one segment with the `X` flag containing the
  entry point
- `entry_segment`/`entry_offset` in `CuMagic` resolve inside that segment
- `import_count = 0` (v1); system calls use fixed numbers, not symbols
- `dep_count = 0`
- `cap_count = 0`

Loading sequence:

1. Probe MXA and read `root/magic`; require `CUEX`.
2. Read `root/manifest`; validate sizes, counts, and table ranges.
3. Resolve every `CuSegment.name` to an MXA member; verify member size and
   hash, and require raw blocks.
4. Create the user address space; map segments with their flags.
5. Apply relocations against the chosen base (PIE) or fixed `vaddr`.
6. Set up the initial stack with `argc`, `argv`, `envp`, and the syscall
   entry context; jump to `entry`.

CuEx files carry `PIE` in `CuMagic.flags` unless they declare fixed addresses.
A non-PIE CuEx must have `vaddr` values inside the user canonical range.

---

## 4. CuDL — dynamic library

**Goal:** relocatable shared object resolved at load time.

Differences from CuEx:

- `kind = 2`.
- Exports are declared in `export_table`; the dynamic linker builds a global
  name → (library, symbol, address) map from them.
- Imports are declared in `import_table`. Each import must resolve against an
  already-loaded CuDL or the kernel syscall table; otherwise the load fails.
- `CuDependency` entries name required sonames, resolved from `/disk1/lib`
  (v1 search path) in dependency order. Cycles are rejected.
- `CuMagic.flags` should include `PIE`; CuDLs are position-independent by
  definition.
- Relocations of type `PLT32` resolve to an eager trampoline in v1; a lazy
  PLT is a later optimization.

The loader uses `build_id`, the MXA member hashes, and an optional signature
to decide whether an already-mapped library can be reused.

---

## 5. CuSL — static link library

**Goal:** an `ar` replacement for the host linker. It is never loaded at
runtime.

Layout:

```
root/magic          CUSL header (compression allowed)
root/manifest       kind=3, symbol table spans all objects
root/strings        object paths + symbol names
object/<path>.o     ELF64 REL objects (v1)
```

Manifest rules:

- `reloc_count = 0`.
- For CuSL the `segment_table`/`segment_count` fields index **archive
  objects** instead of loadable segments. Each entry is:

  ```c
  struct CuSlObject {
      u32 name;       // string offset: "object/foo.o"
      u32 flags;      // 1=HAS_CODE, 2=HAS_DATA
      u64 file_size;  // member size
      u64 reserved0;  // zero
      u32 align;
      u32 reserved1;  // zero
  };
  ```

  The record is the same 32-byte size as `CuSegment`, but the field meanings
  are CuSL-specific; a CuSL is never mapped as a segment table.
- `CuSymbol.segment` is a `CuSlObject` index and `CuSymbol.value` is the
  symbol's offset within that object. `export_table` indexes every global
  symbol.
- `object/<path>` members hold the object bytes, and the `name` strings match
  their MXA member paths exactly.
- Members are sorted by MXA path order, which also gives deterministic archive
  bytes for identical inputs.
- Object format is ELF64 `ET_REL` in v1 so existing compilers work unchanged.
  A native `CuOBJ` relocatable format can be added later as
  `object/<path>.cuobj` with a `format` flag.

`cutool ar` and `cutool link` implement packing, symbol indexing, and linking
on the host. The kernel never parses CuSL.

---

## 6. CuKM — kernel module

**Goal:** a loadable kernel extension with explicit ABI, symbol, and
capability contracts.

Differences from CuDL:

- `kind = 4`; `kernel_abi` in `CuMagic` must equal the running kernel's
  module ABI (currently 1).
- Kernel profile: **no compression**, canonical CBOR, no encryption.
- Segments map into the kernel's higher-half module region. Modules are not
  user-mode address spaces; they share the kernel page tables.
- `import_table` resolves only against the exported kernel symbol table; user
  libraries are never visible.
- `cap_table` declares required capabilities (for example `block`, `console`,
  `irq`, `vmm`). A module whose capabilities are not granted by policy is
  rejected before any code runs.
- `entry_segment`/`entry_offset` name the `load()` function. A second entry
  (`unload`) is referenced by symbol name `cu_module_unload` when present.
- `dep_count` allows module-to-module dependencies; the loader mounts them in
  dependency order and rejects cycles, mirroring CuDL.
- `CuMagic.flags` must not include `PIE`; the kernel chooses the module base
  and rewrites `RELATIVE64` relocations. Absolute `ABS64` relocations are
  permitted only for symbols resolved to the kernel symbol table.

Loading sequence:

1. Verify MXA header, magic, manifest, and `kernel_abi`.
2. Check capabilities against the loader policy.
3. Verify every segment member's size and hash; require raw blocks.
4. Allocate executable/non-executable regions with the kernel's `vmm` API.
5. Resolve imports, apply `ABS64`/`PC32`/`RELATIVE64` relocations.
6. Call `load()`; on failure, unmap and release everything.
7. Record the module in the kernel module table; expose it through
   `/proc/modules`-style shell output when that exists.

---

## 7. Toolchain plan (`cutool`)

A host-side Python tool built on the existing `mxa` package is the shortest
path and doubles as a reference implementation:

| Command | Output |
|---------|--------|
| `cutool ex  -o app.cuex  app.elf` | CuEx from a linked ELF |
| `cutool dl  -o lib.cudl  lib.elf` | CuDL with export/import tables |
| `cutool ar  -o lib.cusl  a.o b.o` | CuSL archive + symbol index |
| `cutool km  -o mod.cukm  mod.elf` | CuKM from a relocatable kernel object |
| `cutool info/verify/read` | probe, verify, and extract through `MxaReader` |

The tool must:

1. Read ELF64 headers, program/section headers, symbols, and relocations.
2. Emit `root/magic`, `root/manifest`, `root/strings`, and `seg/<n>` members
   with fixed-layout records; never trust input counts without bounds checks.
3. Build the archive with `mxa.build_archive(..., compression="none",
   block_size=64*1024, canonical=True)` for kernel-profile output so block
   boundaries and hashes are deterministic.
4. Validate its own output by re-opening it with `MxaReader` and checking
   `verify()`.

---

## 8. Kernel-side requirements

The current storage stack already provides what the loader needs:

- `fat32::lookup` + `fat32::read_at` for random access to a file by offset.
- `File` with `open`/`seek`/`read` for straightforward sequential access.
- MXA needs only read access; nothing in the container is written at load time.

Still required, in order:

1. **SHA-256** in the kernel (or a documented decision to trust the disk until
   crypto lands). MXA records per-block and whole-file hashes; the loader
   should verify at least the member hash before mapping.
2. **A minimal MXA reader** in C++: fixed header (40 bytes), CBOR decoding for
   Header/Metadata/Index (canonical subset), block entries, raw member I/O.
   `root/magic` and `root/manifest` are fixed binary records.
3. **A CuManifest validator**: bounds-check every table, string offset, count,
   segment index, symbol index, and relocation target before use.
4. **Address-space objects** (CuEx/CuDL) and a kernel module region (CuKM).
5. **Module and syscall ABI versioning**, so a CuKM or CuEx built for ABI 1 is
   rejected on ABI 2 rather than crashing.

Until user mode and address-space objects exist, the kernel can still gain a
read-only `cuexinfo`/`cukminfo` command that probes an MXA file on `/disk1`,
validates `root/magic`/`root/manifest`, and prints segments, symbols, imports,
and dependencies. That is the natural next milestone.

---

## 9. Open decisions

1. **Manifest encoding.** Fixed binary (chosen here) vs. CBOR inside MXA
   `custom`. Fixed binary is easier and safer for the kernel; CBOR is more
   flexible for host tools. The MXA `custom` map can still carry a
   human-readable copy for tooling.
2. **Relocation scope.** v1 supports the five types above. TLS, COPY, and
   GOT/PLT indirection are deferred.
3. **Signature format.** MXA reserves `SIGNED` and `signature_offset` but does
   not verify signatures. Cu\* v1 defines the slot only; the algorithm and
   key distribution are a separate decision.
4. **Module base selection.** Fixed high-half window vs. first-fit virtual
   allocation. First-fit is more flexible but needs an address-space object
   first.
5. **Object format for CuSL.** ELF64 `ET_REL` in v1; a native format can be
   introduced without changing the container.
