# MXA — Modern eXchange Archive

A dependency-free Python reference implementation of the **MXA Format
Specification v1.0 (draft)**: a content-addressable archive container with
random access, per-block hashes, a whole-file manifest hash, CBOR metadata, and
pluggable compression.

MXA is a *container*. It stores bytes and a file tree; it never interprets the
payload. A static library, dynamic library, executable, or any other payload
format is just a set of members inside the archive.

```
[ZIP optional outer layer]
   └── [MXA container]
          └── [Payload: SL / DL / Ex]
```

## What is implemented

| Area | Status |
|------|--------|
| Fixed header (40 B), Header/Metadata/Index CBOR, Footer (64 B) | yes |
| Canonical CBOR (RFC 8949 §4.2), writer default and reader validation | yes |
| Per-block SHA-256, per-member SHA-256, whole-file `manifest_sha256` | yes |
| Probe path (§10) — reads at most the `root/magic` block | yes |
| Fixed-header-only fast probe (§4.2) — `read_fixed_header()` | yes |
| Extract path (§11), including the `MMAP_OK` mmap fast path | yes |
| Compression: raw, zstd, deflate, lzma | yes |
| Deterministic/reproducible writing | yes |
| Writer (§12) with canonical single-pass layout | yes (buffered) |
| Encryption (`ENCRYPTED`, `enc_algo`) | detected and refused, not implemented |
| Multi-volume (`MULTIVOLUME`) | detected and refused, not implemented |
| Signature verification (`SIGNED`, `signature_offset`) | surfaced, not verified |
| Footer recovery (§9.2) | not implemented (optional MUST-report best effort) |

## Requirements

- Python **3.10+**
- zstd support: built in on **Python 3.14+** (`compression.zstd`); on older
  interpreters install the optional dependency: `pip install "mxa[zstd]"`.
  Without zstd, use `--compression none|deflate|lzma`.

There are no other third-party dependencies; CBOR is implemented in-tree.

## Install / run

```console
$ python -m mxa --version
mxa 0.1.0

$ python -m mxa create payload.mxa ./tree --compression zstd
created payload.mxa (8.4 KiB)

$ python -m mxa info payload.mxa --list-members
Archive:    payload.mxa (8.4 KiB)
Version:    1
Features:   CANONICAL_CBOR
Algorithms: hash=sha256 compression=zstd encryption=none
...
Payload:    root/magic 4 bytes 7f454c46  '.ELF'
```

Installing the package (`pip install .`) adds an `mxa` console script with the
same interface.

### Commands

| Command | Purpose |
|---------|---------|
| `mxa create OUT DIR [--prefix P] [--compression A] [--level N] [--block-size 64KiB] [--created ISO] [--no-canonical] [--mtime source] [--mode source]` | Pack a directory tree |
| `mxa info ARCHIVE [--json] [--full] [-l]` | Probe without full verification |
| `mxa list ARCHIVE [--json] [-l]` | List members |
| `mxa cat ARCHIVE MEMBER [--no-verify]` | Write one member to stdout |
| `mxa extract ARCHIVE DEST [MEMBER...] [--no-verify] [--preserve-mode] [--preserve-mtime]` | Extract with containment checks |
| `mxa verify ARCHIVE [--no-manifest]` | Check all hashes and the trailer manifest |

`mxa info` follows the probe path: fixed header → Header → Metadata → Index,
then reads (or decompresses) **only** the single `root/magic` block. It does not
read the Footer unless `--full` is given, so a corrupt trailer does not prevent
probing.

`create` honours `SOURCE_DATE_EPOCH` when `--created` is absent, for
reproducible-build pipelines.

## Python API

```python
from mxa import MxaReader, SourceMember, build_archive, create_archive

# In memory
blob = build_archive(
    {
        "a.txt": b"hello",
        "root/magic": b"\x7fELF\x02\x01\x01",
    },
    compression="zstd",
    created="2026-11-12T10:00:00Z",
)

# Or write atomically to a path
create_archive(
    "example.mxa",
    [SourceMember("root/magic", b"\x7fELF", mime="application/octet-stream")],
    compression="none",
)

with MxaReader("example.mxa") as archive:
    print(archive.fixed)            # FixedHeader dataclass
    print(archive.header)           # decoded Header CBOR dict
    print(archive.members)          # tuple[Member, ...]
    print(archive.block_entries)    # tuple[BlockEntry, ...]
    print(archive.probe()["members"])

    data = archive.read_member("a.txt")       # verifies block + member hashes
    view = archive.read_block_mmap(0)         # memoryview, MMAP_OK blocks only
    archive.extract("out/")                   # safe path resolution
    archive.verify()                          # everything, incl. manifest
```

Lower-level helpers:

```python
from mxa import read_fixed_header
from mxa.cbor import dumps, loads, is_canonical
from mxa import format as fmt

fixed = read_fixed_header("example.mxa")  # only 40 bytes are read
assert fmt.MAGIC == b"MXA\0\0\0\0\0"
```

## Writer behaviour

The writer buffers the archive in memory, then lays it out in one pass:

1. Members are validated and sorted by UTF-8 path bytes (§6.3); duplicates are
   rejected.
2. Members are split into 64 KiB (default) uncompressed chunks. Each chunk is
   compressed and kept compressed only if strictly smaller; otherwise it is
   stored raw.
3. `root/magic` is special-cased into **one uncompressed `MMAP_OK` block**
   aligned to 4096 bytes, so the §10 probe can read it with a seek and no
   decompression. This overrides `--compression` for that member only.
4. Data starts at a 4096-byte boundary. Blocks with `MMAP_OK` are aligned to
   4096; all inter-block padding is zero. Padding is not counted in any length
   field.
5. Header/Metadata/Index are canonical CBOR by default. Header length and
   offsets are solved by fixed-point iteration, so no CBOR placeholder or
   backfill pass is needed.
6. The footer manifest hash covers fixed header, Header, Metadata, the whole
   block region (padding included), Index, the zeroed footer prefix, and the
   footer magic, exactly as in §9.1.

Output is byte-identical for identical inputs when `created` and `tool` are
fixed, member metadata is omitted (the default), and the same compression
library/version is used. zstd output is deterministic per library version but
may differ across zstd releases.

## Reader validation

Every §13 rejection rule is implemented and tested:

- magic, version, `header_offset == 40`, non-zero `header_length`, bounds;
- unknown/reserved feature-flag and block-flag bits;
- Footer magic and agreement of Footer index offset/length with the Header;
- Metadata/Header offsets, `meta_offset + meta_length <= data_offset`;
- strict path rules (relative, no `.`/`..`/empty segments, ≤4096 UTF-8 bytes);
- `files[]` strictly sorted by path bytes;
- block offsets inside `[data_offset, index_offset)`, `clen == 8 + length`;
- block, member, and manifest hashes;
- canonical-CBOR enforcement when `CANONICAL_CBOR` is set.

Additional reader safety:

- decompression output is capped at the declared `ulen` (zstd frames are also
  checked for their declared content size);
- extraction resolves each member under the destination and rejects escapes,
  Windows drive-relative/device/trailing-dot names, and case-insensitive
  collisions;
- raw blocks must have `len == ulen`; every block's `id` must equal its index.

## Specification notes and choices

- **Header `comp_algo` names.** The spec defines numeric `algo_id` values but
  not the Header's string values. This implementation writes `"raw"`, `"zstd"`,
  `"deflate"`, or `"lzma"` (the CLI accepts `none` as an alias for raw).
- **Data start alignment.** The spec requires 4096 alignment only for
  `MMAP_OK` blocks; the writer always starts the data region on a 4096 boundary
  to match the §16 example and make the first block mmap-friendly.
- **Empty members** have `blocks: []` and the SHA-256 of the empty string.
- **Block IDs** are assigned in metadata order (the sorted path order).
- **Manifest gap.** Bytes between the end of Metadata and the start of the data
  region are not part of the §9.1 byte stream (the spec lists Metadata then
  data blocks); inter-block padding *is* covered. Both behaviours are tested.
- **Strict header copy check.** `Header.index_offset` must equal the fixed
  header's `index_offset_fast`, and `Header.data_offset` must equal
  `first_block_offset`, per the field descriptions in §4.2/§5.
- **§9.1 footer byte range.** Item 6 names bytes `0x00..0x30` but lists
  `signature_offset`, which lives at `0x30..0x38`. This implementation reads it
  as all 56 bytes before the footer magic (including `signature_offset`) with
  `manifest_sha256` zeroed; the alternative would leave the signature offset
  uncovered and make the byte stream discontinuous.
- **`MMAP_OK` and payload alignment.** The spec aligns the *block header* to
  4096 bytes, so the payload starts at `offset + 8` and is not page-aligned.
  `read_block_mmap()` maps from the platform allocation granularity below the
  payload and returns a sliced view, still without copying the payload.
- Unsupported hash algorithms (anything other than `sha256`) are refused.

## Tests

```console
$ python -m unittest discover -s tests -v
...
Ran 105 tests in 2.5s
OK
```

Coverage includes the CBOR codec, the §16 worked example, all four compression
modes, multi-block and empty members, mmap extraction, reproducible output,
probe isolation (a corrupted non-magic block does not break `info`), padding
handling, every §13 rejection rule, and the CLI.

## Layout

```
mxa/
  cbor.py      RFC 8949 codec (canonical encoder, bounded decoder)
  errors.py    exception hierarchy
  format.py    structures, constants, paths, compression, manifest hash
  writer.py    block planning and container assembly
  reader.py    probing, member/block access, verification, extraction
  cli.py       argparse front end
tests/
```

## Limitations

This is a reference implementation, not a hardened production archive tool.
It holds archives in memory, supports one hash algorithm, and does not
implement encryption, multi-volume containers, signature verification, or
footer recovery. Decompression limits are size-based, not CPU-based. Use the
spec's reserved-field rules and the tests here as a baseline for a C/Rust
implementation in the CuKernel toolchain.
