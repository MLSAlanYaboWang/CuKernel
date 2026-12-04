# CuPack v1 — CuEx, CuDL, CuSL, and CuKM

This document is the normative specification for the four CuKernel binary
formats. It supersedes the MXA-based draft in `MXA-DRAFT.md`. MXA remains a
valid *transport*: a CuPack file can be wrapped in an MXA container for
distribution, but the loader consumes the CuPack file directly.

| Format | Kind | Purpose | Loaded by |
|--------|------|---------|-----------|
| **CuEx** | 1 | executable program | user-mode loader |
| **CuDL** | 2 | dynamically linked library | user-mode dynamic linker |
| **CuSL** | 3 | static link library | host-side `cutool` linker |
| **CuKM** | 4 | kernel module | kernel module loader |

The four formats share one container and one validation model. They differ
only in the tables they require and in the fields a loader interprets.

---

## 1. Design rules

1. **The container stores bytes; it never interprets code.** Tables describe
   how a loader should interpret members, but a generic tool can `list`,
   `cat`, `verify`, and `extract` any CuPack file without understanding the
   format kind.
2. **Fixed layout on the load path.** Every record is little-endian, has a
   fixed size, and is 8-byte aligned. A freestanding kernel needs only
   `memcpy` and bounds checks to read a CuPack file; it does not need CBOR,
   JSON, ELF, or a heap-allocated parser.
3. **Everything is a named member.** Code, resources, tables, and metadata all
   live in the same flat namespace. There is no second directory format.
4. **Verify before mapping.** The loader validates the header, table of
   contents, names, bounds, alignments, per-member hashes, and the root hash
   before it maps or executes anything.
5. **No best effort.** Unknown format versions, unknown required feature
   bits, unknown compression or relocation types, duplicate names, overlaps,
   and ABI mismatches are rejected. A loader never guesses.
6. **W^X.** A section may be writable or executable, never both. A loader
   that cannot satisfy the section flags must reject the image.
7. **Deterministic output.** Identical inputs produce identical bytes when
   `build_time` is zero (or `SOURCE_DATE_EPOCH`) and the same tool version is
   used.

All multi-byte fields are unsigned little-endian unless a field is marked
`i64` or explicitly signed. `u8`, `u16`, `u32`, and `u64` are the usual
fixed-width types. All offsets are byte offsets. All `offset`/`size` pairs
must satisfy `offset <= file_size` and `size <= file_size - offset`.

---

## 2. File layout

```
+---------------------------+
| CuHeader            256 B |  fixed, at offset 0
+---------------------------+
| Table of contents  64 B ea|  toc_count entries
+---------------------------+
| String table        ... B |  UTF-8 names and symbol strings
+---------------------------+
| Member data         ... B |  aligned, zero-padded
+---------------------------+
| Signature           ... B |  optional, not covered by file_digest
+---------------------------+
```

A CuPack file has these **logical** root entries, matching the proposed
directory tree:

```
/a.CuEx/
    magic
    version
    hash
    toc.tab            (optional synthetic view)
    string.tab         (optional synthetic view)
    import.tab
    export.tab
    symbol.tab
    reloc.tab
    depend.tab
    capability.tab
    process.tab
    soname.tab
    module.tab
    param.tab
    binary/
        binary.tab
        function.bin
        function.binary.tab
        function.resource.tab
        <segment-id>.bin
    resource/
        resource.tab
        <resource-name>
    object/
        object.tab
        <object-name>.o
    debug/
        <debug-info>
    signature
```

`magic` is a synthetic view of the first 8 header bytes. `version` and `hash`
are ordinary members. `toc.tab` and `string.tab` are optional synthetic views
used by tools; loaders may ignore them.

Member names are **relative** to the container root: `binary/a.bin`, not
`/binary/a.bin`. Tools may print a leading `/` for readability. Names are
case-sensitive UTF-8 and follow these rules:

- one or more `/`-separated segments, no empty segment, no leading or trailing
  `/`;
- `.` and `..` segments are forbidden;
- no NUL, no backslash, no Windows drive prefix or device name;
- at most 4096 bytes;
- the name `magic` is reserved for the synthetic header view;
- names beginning with `debug/` are auxiliary and may be stripped.

The TOC is sorted by the raw UTF-8 bytes of member names. Duplicate names are
a format error. Data is written in TOC order for every ordinary member, then
`hash`, then `signature`; `magic` has no separate data region. All padding
bytes are zero and are not counted in any length.

### 2.1 Minimal CuEx layout

A small CuEx can have this TOC order. Sizes are the member sizes, not the
file offsets:

| Member | Size | Notes |
|--------|------|-------|
| `binary/a.bin` | 4096-aligned | one flat R+X image |
| `hash` | 128 | written after ordinary members |
| `magic` | 8 | synthetic, points at header offset 0 |
| `process.tab` | 48 | stack, heap, entry, interpreter |
| `version` | 64 | format/ABI/tool metadata |

This is the **simple CuEx profile**: no section table and no function table.
The single `binary/*.bin` member is mapped read+execute, and
`process.tab.entry` gives the entry virtual address.

A larger **sectioned CuEx** adds `binary/binary.tab` (and optionally
`binary/function.binary.tab`), then names one or more payload members. Both
profiles use the same header, TOC, and validation rules.

The strings `binary/a.bin`, `process.tab`, and the other member names live in
the string table. The header records `toc_offset`, `toc_count`,
`string_offset`, and `data_offset`; each TOC entry records the member's own
offset and size.

---

## 3. `CuHeader` — 256 bytes

```c
struct CuHeader {
    u8  magic[8];          // 0x00: "CUEX\0\0\0\0", "CUDL...", "CUSL...", "CUKM..."
    u16 format_major;      // 0x08: 1
    u16 format_minor;      // 0x0A: 0
    u16 kind;              // 0x0C: 1=CuEx, 2=CuDL, 3=CuSL, 4=CuKM
    u16 header_size;       // 0x0E: 256
    u32 flags;             // 0x10
    u32 abi_major;         // 0x14: runtime ABI major
    u32 abi_minor;         // 0x18: runtime ABI minor
    u32 reserved0;         // 0x1C: zero
    u64 file_size;         // 0x20: total file size, including signature
    u64 toc_offset;        // 0x28: 256, 8-byte aligned
    u32 toc_count;         // 0x30
    u16 toc_entry_size;    // 0x34: 64
    u16 toc_reserved;      // 0x36: zero
    u64 string_offset;     // 0x38
    u64 string_size;       // 0x40
    u64 data_offset;       // 0x48: first member data byte
    u64 entry_point;       // 0x50: virtual address, 0 = none
    u64 image_base;        // 0x58: preferred/required base, 0 = position independent
    u8  build_id[16];      // 0x60: reproducible build identifier
    u8  header_digest[32]; // 0x70: SHA-256 of 0x00..0x100 with this field zeroed
    u64 hash_offset;       // 0x90: file offset of the `hash` member
    u64 hash_size;         // 0x98: size of the `hash` member
    u8  reserved[96];      // 0xA0: zero
};                         // 0x100
```

`magic`, `kind`, and the `version` member must agree. A reader rejects a file
if any of them disagree.

### 3.1 Header flags

| Bit | Name | Meaning |
|-----|------|---------|
| `0x0001` | `EXECUTABLE` | kind 1 only |
| `0x0002` | `DYNAMIC` | image may import symbols |
| `0x0004` | `KERNEL` | kind 4 only |
| `0x0008` | `PIE` | position-independent; loader chooses the base |
| `0x0010` | `SIGNED` | a signature member is present and `hash` records it |
| `0x0020` | `STRIPPED` | no `debug/` members |
| `0x0040` | `COMPRESSED` | at least one member uses compression |
| `0x0080` | `HAS_RESOURCES` | `resource/resource.tab` is present |
| `0x0100` | `HAS_DEBUG` | `debug/` members are present |
| `0x0200` | `BIND_NOW` | resolve all imports eagerly |
| `0x0400` | `RELRO` | make relocation targets read-only after relocation |
| `0x0800` | `TLS` | thread-local storage is present |
| `0x1000` | `UNWIND` | unwind tables are present |
| `0x2000` | `MODULE_PARAMS` | CuKM parameter table is present |

Unknown header flag bits are a format error. `PIE` and `image_base` must not
conflict: a non-PIE image must have a non-zero `image_base`, and a PIE image
must have `image_base == 0`.

`entry_point` is absolute for a non-PIE image. For a PIE image it is an offset
from the load base chosen by the loader. `process.tab.entry` follows the same
rule. `CuSection.vaddr` is the link-time virtual address; the loader adds the
load base for a PIE image.

### 3.2 ABI compatibility

`abi_major` and `abi_minor` describe the syscall/module ABI the image was
built against. A loader accepts an image only when:

- `abi_major` equals the loader's ABI major, and
- `abi_minor` is less than or equal to the loader's ABI minor.

A CuKM additionally carries `kernel_abi` in `module.tab`; it must equal the
running kernel's module ABI. The two version pairs are deliberately separate:
the syscall ABI and the module ABI may evolve at different rates.

---

## 4. Table of contents — 64 bytes per entry

```c
struct CuTocEntry {
    u32 name_offset;       // 0x00: offset into string table
    u16 name_length;       // 0x04: bytes, excluding any NUL
    u16 flags;             // 0x06
    u64 offset;            // 0x08: file offset of stored bytes
    u64 stored_size;       // 0x10: bytes on disk (compressed size if compressed)
    u64 logical_size;      // 0x18: bytes after decompression
    u32 compression;       // 0x20: 0=raw, 1=deflate, 2=zstd, 3=lzma
    u32 alignment;         // 0x24: power of two, 0 means 8
    u8  digest[16];        // 0x28: first 16 bytes of SHA-256(stored bytes)
    u64 reserved;          // 0x38: zero
};                         // 0x40
```

### 4.1 TOC flags

| Bit | Name | Meaning |
|-----|------|---------|
| `0x0001` | `REQUIRED` | loader must understand and validate this member |
| `0x0002` | `EXEC` | member contributes executable bytes |
| `0x0004` | `WRITE` | member contributes writable bytes |
| `0x0008` | `RESOURCE` | member is resource payload |
| `0x0010` | `COMPRESSED` | `compression != 0` |
| `0x0020` | `HASHED` | `digest` is valid |
| `0x0040` | `ZERO_FILL` | BSS; `stored_size == 0`, `logical_size` is allocated |
| `0x0080` | `SYNTHETIC` | bytes live in a header/table region, not a normal data region |
| `0x0100` | `AUXILIARY` | debug/tooling; a loader may ignore |

`COMPRESSED` and `compression` must agree. `ZERO_FILL` members must have
`stored_size == 0` and no file bytes; the loader allocates and zeroes
`logical_size` bytes. `SYNTHETIC` members are allowed only for `magic`,
`toc.tab`, and `string.tab`; their `offset` and `stored_size` must exactly
match the corresponding header region.

### 4.2 Alignment and compression

- `alignment == 0` means 8.
- Otherwise `alignment` must be a power of two between 8 and 2 MiB.
- `offset` must be a multiple of `alignment`.
- Executable payloads should use 4096-byte alignment so they can be mapped.
- Resource payloads should use at least 16-byte alignment.

Compression is never required for correctness. A loader that does not support
a compression algorithm rejects the member; it does not silently copy
compressed bytes. Compression algorithms:

| Value | Name | Notes |
|-------|------|-------|
| 0 | raw | always supported |
| 1 | deflate | host tools and CuSL |
| 2 | zstd | CuSL/CuDL when the loader advertises it |
| 3 | lzma | CuSL only |

The kernel profile (`CuEx`, `CuKM`) is **raw only** in v1.

### 4.3 Digest

`digest` is the first 16 bytes of SHA-256 over the **stored** bytes. A reader
that wants to verify before decompression uses this field. Full 256-bit
digests and the root digest live in the `hash` member (section 6.3). A member
without `HASHED` has an all-zero digest and is not verified; required
loadable members must be hashed.

---

## 5. String table

- UTF-8 bytes, no embedded NULs inside a string.
- Strings may be NUL-terminated; `name_length` and every other length field
  exclude the terminator.
- `name_offset + name_length <= string_size`.
- The table is shared by member names, symbol names, sonames, capability
  names, module fields, and resource type strings.
- Writers order strings by first use in TOC order, which keeps output
  deterministic. Readers must not depend on that order.

---

## 6. Common records

### 6.1 `magic` — synthetic member

An 8-byte member whose bytes are exactly `CuHeader.magic` at file offset 0.
Its TOC entry uses `SYNTHETIC`, offset 0, size 8, alignment 8. It exists so a
generic tool can read the probe bytes without special-casing the header.

The four magic values are:

| Bytes | Kind |
|-------|------|
| `CUEX\0\0\0\0` | CuEx |
| `CUDL\0\0\0\0` | CuDL |
| `CUSL\0\0\0\0` | CuSL |
| `CUKM\0\0\0\0` | CuKM |

### 6.2 `version` — `CuVersion`, 64 bytes

```c
struct CuVersion {
    u32 magic;                 // 0x00: 'CUVR' = 0x52565543
    u16 format_major;          // 0x04
    u16 format_minor;          // 0x06
    u32 abi_major;             // 0x08
    u32 abi_minor;             // 0x0C
    u32 required_features;     // 0x10
    u32 optional_features;     // 0x14
    u64 build_time;            // 0x18: Unix seconds UTC, 0 = reproducible
    u32 tool_name;             // 0x20: string offset
    u32 tool_version;          // 0x24: string offset
    u32 min_loader;            // 0x28: string offset
    u32 source_id_string;      // 0x2C: string offset
    u8  source_id[16];         // 0x30: VCS/build hash, zero allowed
};                             // 0x40
```

`required_features` uses the same bits as the feature table below. An unknown
required bit is fatal; unknown optional bits are ignored.

| Bit | Feature |
|-----|---------|
| `0x0001` | resources |
| `0x0002` | function tables |
| `0x0004` | relocations |
| `0x0008` | signature |
| `0x0010` | debug information |
| `0x0020` | TLS |
| `0x0040` | unwind tables |
| `0x0080` | module parameters |

### 6.3 `hash` — `CuHash`, 128 bytes

```c
struct CuHash {
    u32 magic;                 // 0x00: 'CUHS' = 0x53485543
    u16 hash_algo;             // 0x04: 1 = SHA-256
    u16 flags;                 // 0x06: 1 = signed
    u32 root_algo;             // 0x08: 1 = SHA-256
    u32 reserved0;             // 0x0C: zero
    u64 covered_size;          // 0x10: bytes covered by file_digest
    u64 signature_offset;      // 0x18: 0 = no signature
    u64 signature_size;        // 0x20: 0 = no signature
    u32 signature_algo;        // 0x28: 1 = Ed25519
    u32 reserved1;             // 0x2C: zero
    u8  file_digest[32];       // 0x30
    u8  root_digest[32];       // 0x50
    u8  reserved2[16];         // 0x70: zero
};                             // 0x80
```

Definitions:

- **file_digest** is SHA-256 over `[0, covered_size)` with the 32 bytes at
  `hash_offset + 0x30` treated as zero. Writers set `covered_size` to
  `signature_offset` when signed and to `file_size` otherwise. The signature,
  when present, lies at or after `covered_size` and is not covered.
- **root_digest** is SHA-256 over the concatenation, in TOC order, of every
  member except `hash` and `signature`:
  `name_utf8 || 0x00 || u64le(stored_size) || u64le(logical_size) || sha256(stored_bytes)`.
  `magic` participates as an 8-byte member.
- `signature_offset`/`signature_size` point at the `signature` member. A
  signature covers `file_digest || root_digest || build_id || abi_major ||
  abi_minor`. Verification is optional for v1 loaders but mandatory for a
  loader that advertises signed-image support.

`hash` is written after every ordinary member (the TOC itself stays sorted by
name), and `signature` follows it when present. A `signature` member carries
`AUXILIARY` and is excluded from `root_digest`. `hash_offset`/`hash_size` in
the header are redundant probes and must agree with the TOC entry.

### 6.4 `import.tab` — imports and libraries

```c
struct CuImportTable {
    u32 magic;                 // 'CUIM' = 0x4D495543
    u16 version;               // 1
    u16 entry_size;            // 32
    u32 count;
    u32 library_count;
    u32 library_offset;        // byte offset from table start
    u32 flags;
    u32 reserved;
    u32 reserved2;
};                             // 32 bytes

struct CuLibraryRef {
    u32 name;                  // string offset: soname
    u32 flags;                 // 1=WEAK, 2=REQUIRED, 4=KERNEL
    u64 min_abi;
};                             // 16 bytes

struct CuImport {
    u32 name;                  // string offset: symbol name
    u32 library;               // CuLibraryRef index, 0xFFFFFFFF = kernel/any
    u16 kind;                  // 1=FUNCTION, 2=OBJECT, 3=TLS
    u16 binding;               // 1=GLOBAL, 2=WEAK
    u32 flags;                 // 1=LAZY, 2=COPY, 4=GOT
    u64 slot;                  // GOT/PLT slot offset within the image, 0 = none
    u64 addend;
};                             // 32 bytes
```

`library_offset` is relative to the start of `CuImportTable`, 8-byte aligned,
and must point to `library_count * 16` bytes inside the member. Import entries
follow the fixed header and library array, 8-byte aligned.

### 6.5 `export.tab`

```c
struct CuExportTable {
    u32 magic;                 // 'CUEP' = 0x50455543
    u16 version;
    u16 entry_size;            // 32
    u32 count;
    u32 flags;
    u32 reserved;
    u32 reserved2;
};                             // 24 bytes

struct CuExport {
    u32 name;
    u32 symbol;                // symbol.tab index
    u64 value;                 // address or offset; 0 = use symbol.tab
    u32 section;
    u16 kind;                  // 1=FUNCTION, 2=OBJECT, 3=TLS
    u16 binding;               // 1=GLOBAL, 2=WEAK
    u32 flags;                 // 1=IFUNC, 2=PROTECTED
    u32 reserved;
};                             // 32 bytes
```

CuDL and CuKM may export symbols. CuEx may export a process entry record but
does not need an export table. CuSL uses `symbol.tab` directly.

### 6.6 `symbol.tab`

```c
struct CuSymbolTable {
    u32 magic;                 // 'CUSY' = 0x59535543
    u16 version;
    u16 entry_size;            // 32
    u32 count;
    u32 flags;
    u32 reserved;
    u32 reserved2;
};                             // 24 bytes

struct CuSymbol {
    u32 name;                  // string offset
    u32 section;               // 0xFFFFFFFF = undefined
    u64 value;                 // offset within section or absolute address
    u64 size;
    u16 kind;                  // 1=FUNCTION, 2=OBJECT, 3=TLS, 4=SECTION
    u16 binding;               // 1=LOCAL, 2=GLOBAL, 3=WEAK
    u32 flags;                 // 1=HIDDEN, 2=PROTECTED, 4=IFUNC
};                             // 32 bytes
```

### 6.7 `reloc.tab`

```c
struct CuRelocTable {
    u32 magic;                 // 'CURL' = 0x4C525543
    u16 version;
    u16 entry_size;            // 32
    u32 count;
    u32 flags;
    u32 reserved;
    u32 reserved2;
};                             // 24 bytes

struct CuReloc {
    u32 type;
    u32 symbol;                // symbol.tab index, 0xFFFFFFFF = none
    u32 section;               // target section index
    u16 width;                 // 32 or 64
    u16 flags;                 // 1=GOT, 2=PLT, 4=TLS
    u64 offset;                // offset within target section
    i64 addend;
};                             // 32 bytes
```

Relocation types:

| Value | Name | Computation |
|-------|------|-------------|
| 1 | `ABS64` | `S + A` |
| 2 | `ABS32` | `S + A`, truncated to 32 bits |
| 3 | `PC32` | `S + A - P` |
| 4 | `PLT32` | `S + A - P`, call/jump |
| 5 | `RELATIVE64` | `B + A` |
| 6 | `GOTPCREL` | `G + A - P` (optional, v1.1) |
| 7 | `TLS64` | TLS offset (reserved) |

Unknown types are fatal. `B` is the load base, `S` the resolved symbol value,
`P` the relocated field address, `A` the addend, and `G` the GOT slot address.

### 6.8 `depend.tab`

```c
struct CuDependTable {
    u32 magic;                 // 'CUDD' = 0x44445543
    u16 version;
    u16 entry_size;            // 24
    u32 count;
    u32 flags;
    u32 reserved;
    u32 reserved2;
};                             // 24 bytes

struct CuDependency {
    u32 soname;                // string offset
    u32 flags;                 // 1=WEAK, 2=REQUIRED
    u64 min_version;
    u64 max_version;           // 0 = no maximum
};                             // 24 bytes
```

Dependencies are resolved in declaration order. Cycles are rejected. The v1
user-mode search path is `/disk1/lib`, then the kernel's built-in CuDL set.

### 6.9 `capability.tab`

```c
struct CuCapabilityTable {
    u32 magic;                 // 'CUCP' = 0x50435543
    u16 version;
    u16 entry_size;            // 16
    u32 count;
    u32 flags;
    u32 reserved;
    u32 reserved2;
};                             // 24 bytes

struct CuCapability {
    u32 name;                  // string offset
    u32 flags;                 // 1=REQUIRED, 2=AUDIT
    u64 value;                 // capability-specific
};                             // 16 bytes
```

Well-known capability names: `block`, `console`, `irq`, `vmm`, `heap`, `pit`,
`serial`, `fs`, `time`, `network`, `user`, `dma`. A CuKM whose required
capability is not granted by loader policy is rejected before any code runs.
User-mode images may carry capabilities for their initial sandbox; a loader
that does not implement user capabilities rejects the table.

### 6.10 `process.tab` — CuEx

```c
struct CuProcess {
    u32 magic;                 // 'CUPR' = 0x52505543
    u16 version;
    u16 flags;                 // 1=ARGS, 2=ENV, 4=STDIO, 8=ASLR
    u32 stack_size;
    u32 heap_size;
    u32 argv_max;
    u32 env_max;
    u32 uid;
    u32 gid;
    u64 entry;                 // virtual address, must equal header entry_point
    u32 interpreter;           // string offset: dynamic loader soname, 0 = static
    u32 reserved;
};                             // 48 bytes
```

`stack_size` and `heap_size` are recommendations; zero means the loader
default. `entry` must equal `CuHeader.entry_point` when both are non-zero.

### 6.11 `soname.tab` — CuDL

```c
struct CuSoname {
    u32 magic;                 // 'CUSN' = 0x4E535543
    u32 name;                  // string offset
    u64 version;               // library version, opaque to the loader
    u32 flags;
    u32 reserved;
};                             // 24 bytes
```

The soname is the key used by `depend.tab` and by the dynamic linker's loaded
library map. Two CuDL files with the same soname and different build IDs are
not loaded in the same address space.

### 6.12 `module.tab` — CuKM

```c
struct CuModule {
    u32 magic;                 // 'CUMD' = 0x444D5543
    u16 version;
    u16 flags;                 // 1=GPL, 2=MULTI_LOAD, 4=PERSISTENT
    u32 name;                  // string offset
    u32 version_string;        // string offset
    u32 author;                // string offset
    u32 license;               // string offset
    u32 description;           // string offset
    u32 load_symbol;           // string offset: load entry symbol
    u32 unload_symbol;         // string offset: unload symbol, 0 = none
    u32 param_offset;          // byte offset to CuModuleParam[]
    u32 param_count;
    u32 reserved0;
    u64 kernel_abi;            // must equal the running module ABI
    u64 vermagic;              // build-id-derived compatibility token
    u8  reserved[16];
};                             // 80 bytes
```

Module parameters:

```c
struct CuModuleParam {
    u32 name;                  // string offset
    u32 description;           // string offset
    u32 type;                  // 1=BOOL, 2=INT, 3=UINT, 4=STRING, 5=BYTES
    u32 flags;                 // 1=READ_ONLY, 2=REQUIRED
    u64 default_value;
};                             // 24 bytes
```

`load_symbol` and `unload_symbol` name functions in the module. The kernel
calls `load()` after mapping and relocation; a non-zero return fails the
load. `unload()` is called before unmapping when present.

---

## 7. Binary image tables

### 7.1 `binary/binary.tab` — sections

```c
struct CuBinaryTable {
    u32 magic;                 // 'CUBT' = 0x54425543
    u16 version;
    u16 entry_size;            // 64
    u32 count;
    u32 flags;
    u64 image_base;
    u32 entry_section;         // 0xFFFFFFFF = none
    u32 reserved;
};                             // 32 bytes

struct CuSection {
    u32 name;                  // string offset
    u32 flags;
    u64 vaddr;
    u64 offset;                // offset within the payload member
    u64 file_size;
    u64 mem_size;
    u32 align;                 // power of two, >= 16
    u32 member;                // TOC index of the payload member
    u64 reserved;
    u64 reserved2;
};                             // 64 bytes
```

Section flags:

| Bit | Name |
|-----|------|
| `0x0001` | `ALLOC` |
| `0x0002` | `LOAD` |
| `0x0004` | `READ` |
| `0x0008` | `WRITE` |
| `0x0010` | `EXEC` |
| `0x0020` | `ZERO_FILL` |
| `0x0040` | `TLS` |
| `0x0080` | `MERGE` |

Rules:

- `file_size <= mem_size`.
- `offset + file_size <= payload.stored_size` for raw payloads.
- `align` is a power of two; `vaddr` and `offset` are congruent modulo
  `align`.
- `WRITE` and `EXEC` must not both be set. A CuEx/CuDL/CuKM with a `W+X`
  section is rejected.
- A `ZERO_FILL` section has `file_size == 0`; the loader allocates and zeroes
  `mem_size`.
- The payload member must be `REQUIRED|HASHED` and raw in the kernel profile.
- Sections must not overlap in virtual address space.
- `image_base` must agree with `CuHeader.image_base` and `process.tab` when
  present.

### 7.2 `binary/function.bin`

A bundle of function code or the single linked image for a CuEx/CuDL/CuKM.
The name is a convention; a writer may instead emit one member per segment,
for example `binary/text.bin`, `binary/data.bin`, and `binary/rodata.bin`.
`binary.tab` references the actual member by TOC index, so the loader never
assumes a file name.

### 7.3 `binary/function.binary.tab` — functions

```c
struct CuFunctionTable {
    u32 magic;                 // 'CUFN' = 0x4E465543
    u16 version;
    u16 entry_size;            // 48
    u32 count;
    u32 flags;
    u32 reserved;
    u32 reserved2;
};                             // 24 bytes

struct CuFunction {
    u32 name;                  // string offset
    u32 symbol;                // symbol.tab index, 0xFFFFFFFF = none
    u32 section;
    u32 flags;
    u64 offset;                // within section
    u64 size;
    u32 stack_size;
    u32 frame_size;
    u32 resource;              // function.resource.tab index, 0xFFFFFFFF = none
    u32 reserved;
};                             // 48 bytes
```

Function flags:

| Bit | Name |
|-----|------|
| `0x0001` | `ENTRY` |
| `0x0002` | `EXPORTED` |
| `0x0004` | `LEAF` |
| `0x0008` | `NORETURN` |
| `0x0010` | `HOT` |
| `0x0020` | `COLD` |
| `0x0040` | `ASSEMBLY` |
| `0x0080` | `INIT` |
| `0x0100` | `FINI` |

Functions must be sorted by `(section, offset)` and must not overlap. At most
one function may carry `ENTRY`; its virtual address is derived from the
section and offset. This table is what enables per-function profiles,
stack/heap accounting, and future unwinding.

### 7.4 `binary/function.resource.tab` — per-function resources

```c
struct CuFunctionResourceTable {
    u32 magic;                 // 'CUFR' = 0x52465543
    u16 version;
    u16 entry_size;            // 32
    u32 count;
    u32 flags;
    u32 reserved;
    u32 reserved2;
};                             // 24 bytes

struct CuFunctionResource {
    u32 stack_bytes;           // worst-case stack, 0 = unknown
    u32 heap_bytes;            // worst-case heap, 0 = unknown
    u32 capability_mask;       // bitmask of capability.tab indices
    u32 cleanup_symbol;        // symbol.tab index, 0xFFFFFFFF = none
    u64 reserved;
    u32 flags;                 // 1=NO_RETURN, 2=MAY_BLOCK, 4=MAY_SLEEP
    u32 reserved2;
};                             // 32 bytes
```

A function's resource record is optional. A loader or static analyzer uses it
to enforce stack limits and capability checks when the target policy requires
them; v1 kernel/user loaders record it but do not enforce stack limits.

### 7.5 `resource/resource.tab` — resources

```c
struct CuResourceTable {
    u32 magic;                 // 'CURS' = 0x53525543
    u16 version;
    u16 entry_size;            // 40
    u32 count;
    u32 flags;
    u32 default_locale;        // string offset, 0 = none
    u32 reserved0;
    u32 reserved1;
    u32 reserved2;
};                             // 32 bytes

struct CuResource {
    u32 id;                    // stable numeric identifier
    u32 name;                  // string offset, 0 = unnamed
    u32 type;                  // string offset: MIME type or type name
    u32 member;                // TOC index of the payload
    u64 offset;                // offset within the payload member
    u64 size;                  // resource length
    u32 flags;                 // 1=COMPRESSED, 2=SHARED, 4=READONLY
    u32 reserved;
};                             // 40 bytes
```

Resources are addressed by `id`, not by file name. Payload members live under
`resource/` (`resource/icon.png`, `resource/strings/en-US.tab`, ...). The
`type` string is a MIME type where one exists; `application/octet-stream` is
the fallback. Resource IDs are globally unique within a file; duplicate IDs
are a format error. A resource may reference a member with `offset == 0` and
`size == stored_size`, or a slice of a bundle member.

---

## 8. `object/object.tab` — CuSL archives

CuSL is a static archive. It is never loaded at runtime and has no entry
point, imports, dependencies, or capabilities.

```c
struct CuObjectTable {
    u32 magic;                 // 'CUOB' = 0x424F5543
    u16 version;
    u16 entry_size;            // 40
    u32 count;
    u32 flags;
    u32 reserved;
    u32 reserved2;
};                             // 24 bytes

struct CuObject {
    u32 name;                  // string offset: member path, e.g. object/foo.o
    u32 flags;                 // 1=HAS_CODE, 2=HAS_DATA, 4=HAS_TLS, 8=HAS_RELOC
    u64 offset;                // normally 0
    u64 size;                  // object size
    u32 align;                 // power of two, >= 8
    u32 symbol_start;          // first symbol.tab index
    u32 symbol_count;
    u32 reserved;
};                             // 40 bytes
```

- Object members are `object/<name>.o` and contain ELF64 `ET_REL` in v1.
- A native `CuOBJ` format may be added later as `object/<name>.cuobj` with a
  flag; the container does not need to change.
- The global `symbol.tab` covers all objects. `CuSymbol.section` is an object
  index for a defined symbol and `CuSymbol.value` is the offset within that
  object.
- Members are sorted by name, which also gives deterministic archive bytes.
- `cutool ar` and `cutool link` implement packing, symbol indexing, and
  linking on the host. The kernel never parses CuSL.

---

### 8.1 Record sizes

A C/C++ implementation should assert these sizes at compile time:

| Record | Size |
|--------|------|
| `CuHeader` | 256 |
| `CuTocEntry` | 64 |
| `CuVersion` | 64 |
| `CuHash` | 128 |
| `CuImportTable` | 32 |
| `CuLibraryRef` / `CuCapability` | 16 |
| `CuImport` / `CuExport` / `CuSymbol` / `CuReloc` / `CuFunctionResource` | 32 |
| `CuExportTable` / `CuSymbolTable` / `CuRelocTable` / `CuDependTable` / `CuCapabilityTable` / `CuFunctionTable` / `CuFunctionResourceTable` / `CuObjectTable` | 24 |
| `CuDependency` / `CuSoname` / `CuModuleParam` | 24 |
| `CuProcess` | 48 |
| `CuFunction` | 48 |
| `CuSection` | 64 |
| `CuBinaryTable` / `CuResourceTable` | 32 |
| `CuResource` / `CuObject` | 40 |
| `CuModule` | 80 |

## 9. Format profiles

### 9.1 CuEx — executable

Required members: `magic`, `version`, `hash`, `process.tab`, and exactly one
payload member under `binary/` (by convention `binary/a.bin`) **unless**
`binary/binary.tab` is present, in which case the section table names the
payload members. `import.tab`, `export.tab`, `symbol.tab`, `reloc.tab`,
`depend.tab`, `capability.tab`, `binary/function.binary.tab`, and
`resource/resource.tab` are optional but, if present, must validate.

Rules:

- `kind = 1`, header flag `EXECUTABLE`.
- **Simple profile:** no `binary/binary.tab`. The single `binary/*.bin`
  payload is mapped read+execute at `image_base` (non-PIE) or at the
  loader-chosen base (PIE). `process.tab.entry` is the entry virtual address.
- **Sectioned profile:** `binary/binary.tab` is present; sections define
  permissions, including zero-fill. If `binary/function.binary.tab` is also
  present, exactly one function carries `ENTRY` and its address equals
  `process.tab.entry`.
- `process.tab.entry` must agree with `header.entry_point` when both are
  non-zero.
- `import.tab.count == 0` unless the header has `DYNAMIC`; a dynamic CuEx
  names its interpreter in `process.tab.interpreter`.
- A static CuEx has no `depend.tab`.
- A non-PIE CuEx must use user canonical addresses and a non-zero
  `image_base`.
- A PIE CuEx must have `PIE` and `image_base == 0`; the loader picks the base
  and applies `RELATIVE64` relocations.

Loading sequence:

1. Probe the first 8 bytes and the fixed header; require `CUEX`.
2. Validate `version`, header digest, TOC, strings, and feature bits.
3. Validate the `hash` member and, if policy requires, the signature.
4. Resolve every required member and verify its digest.
5. Create the user address space; map the single simple-profile image, or the
   loadable sections with their flags.
6. Apply relocations after all CuDL dependencies are mapped.
7. Build the initial stack (`argc`, `argv`, `envp`, aux vector) and the
   syscall entry context.
8. Jump to `entry_point`.

### 9.2 CuDL — dynamic library

Required members: `magic`, `version`, `hash`, `soname.tab`, `export.tab`,
`depend.tab`, `binary/binary.tab`, and the payload members.

Rules:

- `kind = 2`, header flag `DYNAMIC`; `PIE` is required.
- `soname.tab` is required and its name is the resolution key.
- `export.tab` declares the global name → (symbol, address) map.
- `import.tab` entries resolve against already-loaded CuDL files or the
  kernel syscall table. An unresolved non-weak import fails the load.
- `depend.tab` is resolved before relocation, in declaration order.
- `INIT` functions run after relocation; `FINI` functions run at unload.
- `BIND_NOW` is recommended; without it, v1 still resolves eagerly and a
  lazy PLT is an optimization, not a correctness requirement.
- A library with the same soname and a different build ID is rejected rather
  than loaded twice.

### 9.3 CuSL — static link library

Required members: `magic`, `version`, `hash`, `object/object.tab`,
`symbol.tab`, and one or more `object/<name>.o` members.

Rules:

- `kind = 3`; no `entry_point`, no `import.tab`, no `depend.tab`.
- `binary.tab`, `function.*.tab`, and `resource.tab` are not required.
- A CuSL may carry `binary/function.binary.tab` and
  `binary/function.resource.tab` as a function-level index across its
  objects. When present, every function must resolve to an object symbol and
  offset in the object table; the tables must not contradict each other.
- Compression is allowed (`deflate`, `zstd`, `lzma`) because only host tools
  read CuSL.
- A CuSL may be linked into a CuEx, CuDL, or CuKM by `cutool link`; the output
  is a new CuPack file, not a container mutation.

### 9.4 CuKM — kernel module

Required members: `magic`, `version`, `hash`, `module.tab`,
`capability.tab`, `binary/binary.tab`, and the payload members.

Rules:

- `kind = 4`, header flag `KERNEL`.
- `module.tab.kernel_abi` equals the running kernel's module ABI.
- `PIE` must not be set; the kernel chooses the module base and rewrites
  `RELATIVE64` relocations. `image_base` is the preferred base and may be
  overridden. The kernel computes `delta = chosen_base - image_base` and
  applies it to `entry_point` and to `RELATIVE64` relocations.
- `import.tab` resolves only against the exported kernel symbol table; user
  libraries are never visible.
- `capability.tab` is checked against loader policy before any code runs.
- `load_symbol` is called after mapping and relocation; a non-zero result
  fails the load and releases every allocation.
- `unload_symbol` is called before unmapping when present.
- Module dependencies are mounted in dependency order; cycles are rejected.
- Kernel profile: raw members only, no compression, no encryption.
- Segments map into the kernel's module region; modules share kernel page
  tables and are never user-mode address spaces.
- `capability.tab` is mandatory even when empty, so policy is explicit.

Loading sequence:

1. Verify header, magic, `version`, `hash`, and `kernel_abi`.
2. Check required capabilities against policy.
3. Verify every required member's digest; require raw blocks.
4. Allocate executable/non-executable regions with the kernel `vmm` API.
5. Resolve imports and apply relocations.
6. Call `load()`; on failure unmap and release everything.
7. Record the module in the kernel module table.

---

## 10. Validation summary

A conforming reader performs these checks, in this order, before it exposes
any bytes to a loader:

1. File is at least 256 bytes; magic matches one of the four values; `kind`
   matches the magic; `header_size == 256`; `format_major == 1`.
2. `file_size` equals the actual file size; all header offsets and sizes are
   in bounds; `toc_offset == 256`; `toc_entry_size == 64`; `data_offset` is
   8-byte aligned and after the string table.
3. `header_digest` matches (with the digest field zeroed).
4. TOC fits in the file; names are in bounds and valid; names are strictly
   sorted; no duplicates; no overlaps; alignments are powers of two; offsets
   are aligned.
5. String table is in bounds; every string offset/length is in bounds; no
   embedded NUL inside a declared string.
6. Required members for the kind are present; `magic`, `version`, and `hash`
   are present and consistent.
7. Every `HASHED` member's 16-byte digest matches; `hash.root_digest` matches;
   `hash.file_digest` matches; `hash.covered_size` and signature fields are in
   bounds.
8. `version.required_features` is understood; header flags are understood;
   `abi_major` matches the loader and `abi_minor` is not newer.
9. Table magic, version, entry size, count, and offsets are valid; every
   index and string reference is in bounds.
10. Sections are W^X-clean and non-overlapping; function ranges are inside
    sections and non-overlapping; resources and object references are valid.
11. Imports resolve or are weak; dependencies are acyclic; capabilities are
    granted; `kernel_abi` matches.

Any failure is fatal for the image being loaded. A verifier may report all
failures it finds, but a loader stops at the first one that prevents safe
mapping.

---

## 11. Determinism and reproducible builds

- Write the TOC sorted by member-name bytes.
- Write ordinary members in TOC order, then `hash`, then `signature`, with
  zero padding.
- Use `build_time = 0` unless the caller supplies a timestamp; honor
  `SOURCE_DATE_EPOCH` in host tools.
- Use a stable string-table order (first use in TOC order).
- Do not embed absolute host paths, user names, or filesystem timestamps.
- `build_id` is the first 16 bytes of SHA-256 over the normalized inputs
  (member names, stored bytes, and the version record with `build_id` zeroed)
  or a caller-supplied reproducible identifier.

## 12. Security notes

- The container is not encrypted. Encryption, if ever added, is a transport
  concern (MXA or an outer layer), not a CuPack feature.
- Truncated 128-bit TOC digests detect corruption and casual tampering; they
  are not a signature. Authenticity requires the optional Ed25519 signature
  over `file_digest` and `root_digest`.
- A loader must bound every count and size before allocation, use checked
  arithmetic for `offset + size`, and never trust a member's declared
  `logical_size` beyond a configured maximum.
- A loader must zero BSS and any padding it exposes to user mode.
- A host extractor must apply the same containment rules as MXA: no absolute
  paths, no `..`, no drive/device names, no case-insensitive collisions.
- A loader that cannot honor `RELRO` or `BIND_NOW` must reject images that
  require them rather than weaken the policy silently.

## 13. Host tool plan — `cutool`

`cutool` is a Python reference implementation built on the same fixed-layout
records. It is a host-side tool; the kernel never depends on it.

| Command | Output |
|---------|--------|
| `cutool ex -o app.cuex app.elf` | CuEx from a linked ELF |
| `cutool dl -o lib.cudl lib.elf` | CuDL with soname, exports, imports |
| `cutool ar -o lib.cusl a.o b.o` | CuSL archive plus symbol index |
| `cutool km -o mod.cukm mod.elf` | CuKM from a relocatable kernel object |
| `cutool pack --kind ex\|dl\|sl\|km DIR -o FILE` | Pack a prepared member tree |
| `cutool info FILE [--json]` | Probe and print header, TOC, and tables |
| `cutool list FILE` | List members |
| `cutool cat FILE MEMBER` | Write one member to stdout |
| `cutool extract FILE DIR` | Extract with containment checks |
| `cutool verify FILE [--no-hash]` | Validate every rule in section 10 |
| `cutool sign FILE KEY` | Add an Ed25519 signature member |
| `cutool strip FILE` | Remove `debug/` members and set `STRIPPED` |

The tool must re-open its own output with the reader and run the full
validator before reporting success. It must never emit an image with a
`W+X` section, an out-of-bounds table, or an unresolved required member.

## 14. Kernel-side plan

1. `head/AMD64/cuformat.hpp` — on-disk structures, constants, `static_assert`
   sizes, and a small `Span`/bounds-checking helper. No heap use in the
   header.
2. `source/module/cuformat.cpp` — a reader that validates the header, TOC,
   strings, hashes, and the common tables, then exposes member views. It uses
   `fat32::lookup`/`fat32::read_at` or `File::read_at` for random access.
3. `source/module/cuformat.cpp` — SHA-256 (or a documented decision to trust
   the disk until crypto lands). Per-block hashes in the TOC are checked
   first; the root hash is checked when the image is signed or policy
   demands it.
4. A shell command `cuinfo FILE` that probes a file on `/disk1`, validates
   `magic`/`version`/`hash`, and prints the TOC, sections, functions, imports,
   dependencies, and capabilities. This is the natural next milestone before
   user mode.
5. Later: address-space objects, a user-mode loader, the dynamic linker, and
   the kernel module loader.

## 15. Open decisions

1. **Signature algorithm and key distribution.** v1 reserves Ed25519; who
   signs, where keys live, and whether the kernel verifies at all are policy
   decisions.
2. **TLS and unwind formats.** The bit and table slots exist, but the record
   layouts are deferred to a later format minor.
3. **Native object format.** CuSL uses ELF64 `ET_REL` in v1 so existing
   compilers work. A `CuOBJ` format can be added as a new object member type
   without changing the container.
4. **Compression on the load path.** CuDL may use zstd only when the loader
   advertises it. The kernel profile stays raw until a decompressor lands.
5. **Resource localization.** `default_locale` and per-resource `type` are
   present; a variant table (locale → member) is a later addition.
6. **Module base selection.** A fixed high-half window is simplest; first-fit
   virtual allocation needs an address-space object first.
7. **Simple vs. sectioned CuEx.** The simple profile is one R+X image. A
   future profile may allow separate read-only and read-write images without
   a full section table.

## 16. Why this layout rather than the MXA draft

MXA is a good distribution container: CBOR metadata, block-level hashes,
compression, and random access. It is a poor choice for the *load path* in a
freestanding kernel because it needs a CBOR decoder, a block index, and a
decompressor before the first byte of code is mapped.

CuPack keeps the MXA properties that matter — content addressing, per-member
hashes, deterministic layout, optional compression, optional signatures — but
stores them as fixed records. The two designs compose:

```
[CuPack file]  →  [MXA transport, optional]  →  [ISO / disk / network]
```

`MXA-DRAFT.md` remains in this directory for the container-level details
(probe path, block hashing, extraction containment) that a transport layer
still needs.

## 17. Beta v1 CuKM fixed-base profile and CuMB bundle

The Beta v1 kernel loader implements a deliberately narrow, normative profile
of the formats above.  The host writer (`tools/cutool`) and the kernel reader
share the C structures in `sdk/include/cu/module_format.h`.

### 17.1 CuKM v1 profile

- Header: the 256-byte fixed layout in section 3.  `format_major = 1`,
  `format_minor = 0`, `kind = 4`, `header_size = 256`, `flags = KERNEL`.
- `pml4` module window: AMD64 slot base `0xFFFFFFFFD0000000`, 32 slots of
  8 MiB.  `CuHeader.image_base` must equal `slot_base + slot * 8 MiB`, and
  every segment must lie inside that slot.
- `PIE` is not set and there are no relocations.  The loader rejects any
  `reloc.tab` or relocation member.  A future minor profile may add
  `RELATIVE64`; it is not valid in v1.
- TOC entry size is 64 bytes; names are sorted UTF-8, NUL-terminated in the
  string table.  Compression is 0 in v1.
- Required members: `module.tab`, `capability.tab`, `binary/binary.tab`, and
  one `binary/seg<N>.bin` member per segment.
- `module.tab` is the 80-byte record in section 6.12.  `kernel_abi` must equal
  1.  `load_symbol` names `cu_module_load`; the loader uses
  `CuHeader.entry_point`, which must point into an executable segment.
- `capability.tab` is a 32-byte record: magic `'CUCP'`, version 1, and a
  64-bit capability mask.  The loader checks the module descriptor's
  declared capabilities against this mask.
- `binary/binary.tab` is a 16-byte header (`'CUBT'`, version 1, count,
  40-byte entry size) followed by 40-byte segment records:
  flags, name string offset, virtual address, file size, memory size, align.
  Flags are READ=1, WRITE=2, EXEC=4, BSS=8.  W+X records are rejected.
- The CuKM header digest is SHA-256 over the 256-byte header with
  `header_digest` zeroed.  The enclosing CuMB entry carries SHA-256 over the
  whole CuKM; v1 does not require per-member digests.

### 17.2 CuMB bundle

CuMB is the transport embedded in the kernel image.  It is not a CuPack
container and is intentionally simpler than the earlier MXA draft.

- Header: 128 bytes, magic `"CuMB"`, version 1, header size 128, entry size
  128, TOC offset 128, total size.
- Entry: 128 bytes: NUL-padded name (48 bytes), flags (1=required,
  2=optional), slot, image offset, image size, SHA-256 of the image, reserved.
- Images are 16-byte aligned and non-overlapping; names and slots are unique.
  Every image is a complete CuKM and is validated before execution.
- The kernel never executes directly from the bundle.  It maps each segment
  into the module's fixed slot, applies final RX/R/RW/NX permissions after
  copying, and only then calls `cu_module_load`.

This profile is the loader contract for Beta v1.  Extending it requires a
format-minor bump, a new `cutool verify` rule, and corresponding kernel
validation; the loader rejects unknown versions and flags.
