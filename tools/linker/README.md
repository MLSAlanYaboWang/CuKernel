# CuLinker

`CuLinker` links ELF64 relocatable objects (`ET_REL`) into an MXA-packaged
**CuEx** image. It is the host-side half of the CuEx path described in
[`docs/formats/MXA-DRAFT.md`](../../docs/formats/MXA-DRAFT.md).

The tool is a dependency-free Python 3 program with a Windows `.cmd` launcher:

```bat
DevTools\CuLinker\CuLinker.cmd obj\ -o CuEx\app.cuex --entry _start
```

or directly:

```sh
python tools/linker/culinker.py obj/ -o CuEx/app.cuex --entry _start
```

## Status

| Format | Status |
|--------|--------|
| CuEx | writer/linker implemented by CuLinker |
| CuDL | `--dynamic --soname NAME` (PIE, exports/imports/dependencies) |
| CuSL | not implemented |
| CuKM | not implemented |

CuEx is emitted as an MXA container with these members:

```
root/magic      64-byte CuMagic
root/manifest   CuManifest + segment/symbol/reloc tables
root/strings    shared UTF-8 string table
seg/0           first loadable segment
seg/1           ...
```

Every segment is a member whose path looks like a folder (`seg/<n>`), which is
the layout requested by the MXA draft. `--keep-tree DIR` also writes the
unpacked member tree to disk for inspection.

## Usage

```sh
# Link a directory of objects; output defaults to CuEx/<name>.cuex
python tools/linker/culinker.py obj/

# Pick the entry symbol and a user-mode image base
python tools/linker/culinker.py obj/ -o CuEx/app.cuex --entry _start

# Position-independent image (limited; see below)
python tools/linker/culinker.py obj/ -o CuEx/app.cuex --pie --entry _start

# Define a linker symbol
python tools/linker/culinker.py obj/ --defsym __bss_start=0x402000

# Write both the .cuex archive and an unfolded member tree
python tools/linker/culinker.py obj/ -o CuEx/app.cuex --keep-tree CuEx/app.tree

# Link the current kernel objects as a kernel-image experiment
python tools/linker/culinker.py build/obj-amd64 \
  --entry kernel_entry \
  --image-base 0xFFFFFFFF80000000 \
  --allow-kernel-addresses \
  -o CuEx/CuKernel.cuex
```

Exit status is `0` on success, `2` on a link or validation error.

## Options

| Option | Meaning |
|--------|---------|
| `-o`, `--output PATH` | output `.cuex`; default `CuEx/<first-input-stem>.cuex` |
| `--entry SYMBOL` | entry symbol; default tries `_start`, `main`, `kernel_entry` |
| `--image-base ADDR` | non-PIE link address; default `0x400000` |
| `--pie` | position-independent layout; `image_base == 0` |
| `--defsym NAME=VALUE` | define an absolute (non-PIE) or image-relative (PIE) symbol |
| `--build-id HEX` | override the deterministic 64-bit build id |
| `--timestamp ISO` | MXA creation time; `now`, ISO 8601, or `SOURCE_DATE_EPOCH` |
| `--keep-tree DIR` | write `root/...`, `seg/...`, and `layout.txt` |
| `--allow-kernel-addresses` | permit non-PIE addresses outside the user canonical range |
| `--dynamic`, `--cudl` | emit a CuDL (implies `--pie`, requires `--soname`) |
| `--soname NAME` | CuDL soname used by `depend.tab` |
| `--needed SONAME` | record a dependency and allow unresolved imports |
| `--no-verify` | skip reopening the output with `MxaReader` |
| `-v`, `--verbose` | print segment layout |
| `-q`, `--quiet` | suppress progress output |

Inputs may be individual `.o` files or directories; directories are searched
recursively for `*.o`. Duplicate paths are removed and all inputs are sorted,
so the same set of objects produces the same bytes.

## What is linked

- ELF64, little-endian, `ET_REL`, `EM_X86_64`.
- Sections with `SHF_ALLOC` are placed into one of four segments:
  - `R-X` for `.text`, `.text.*`, `.init`, `.fini`, `.plt`, `.plt.*`, and any
    section carrying `SHF_EXECINSTR` (NASM does not set the flag on a bare
    `section .text.boot`, so the conventional names are also recognized);
  - `R--` for `.rodata`, `.eh_frame`, allocated notes, and other read-only
    sections;
  - `RW-` for `.data`, `.got`, `.init_array`, `.fini_array`, and other writable
    sections;
  - `RW-B` for `SHT_NOBITS` / `.bss`, written as a zero-length member with
    `mem_size` in the segment record.
- `SHF_TLS` sections are rejected in v1.
- `SHF_WRITE|SHF_EXECINSTR` sections are rejected (W^X).

Supported relocations:

| ELF type | Handling |
|----------|----------|
| `R_X86_64_NONE` | ignored |
| `R_X86_64_64` | resolved; becomes `RELATIVE64` in PIE mode |
| `R_X86_64_PC32` | resolved at link time |
| `R_X86_64_PLT32` | treated as PC32 |
| `R_X86_64_32` | resolved; rejected in PIE mode for image-relative symbols |
| `R_X86_64_32S` | resolved with sign-extension check |
| `R_X86_64_PC64` | resolved at link time |
| GOT / dynamic types | rejected with an explicit error |

`R_X86_64_32S` follows the ELF rule that the low 32 bits, sign-extended, must
reproduce the 64-bit value. This is what lets the kernel code model use
`0xFFFFFFFF80xxxxxx` addresses, and it also accepts ordinary user addresses.

## Entry, symbols, and linker-defined names

The entry is stored as `entry_segment` plus `entry_offset` in `CuMagic`. The
entry segment must be executable.

The manifest symbol table contains defined global and weak symbols. Local
symbols are resolved inside their object and are not exported. The following
linker symbols are available to input objects:

```
__text_start / __text_end
__rodata_start / __rodata_end
__data_start / __data_end
__bss_start / __bss_end
__image_base / __image_end / __kernel_end / _end
```

In non-PIE mode these are absolute addresses. In PIE mode they are
image-relative offsets, so they can be used in PC-relative code and in
`RELATIVE64`-eligible 64-bit fields. `--defsym` values follow the same rule.

## Output validation

Unless `--no-verify` is passed, CuLinker writes the archive to a temporary
file, reopens it with `MxaReader`, runs the full MXA verification, and then
checks the CuEx payload:

- `CuMagic` fields, magic, kind, version, ABI, and sizes;
- `CuManifest` header, table bounds, record sizes, and zero import/export/
  dependency/capability tables;
- segment flags, alignment, W^X, member sizes, and non-overlap;
- entry segment/offset;
- symbol string references and ranges;
- relocation types, target bounds, and symbol indices.

Only a fully validated archive is moved into place.

## Determinism

- The output uses `compression="none"`, `canonical=True`, and a fixed MXA tool
  string.
- `created` defaults to `SOURCE_DATE_EPOCH` or `1970-01-01T00:00:00Z`.
- Members are sorted by the MXA writer.
- Segments are laid out in fixed order (RX, R, RW, BSS) and named `seg/<n>`.
- Strings are emitted in first-use order after segment names.
- The 64-bit `build_id` is a SHA-256 digest of segment metadata/bytes and the
  symbol table, so identical inputs give identical output.

## Putting a CuEx on the data disk

The kernel mounts non-boot FAT32 disks at `/disk1`, `/disk2`, … in probe
order. `tools/images/fat32_put.py`
creates a FAT32 image with the same MBR/FAT layout as `fat32::format` and
injects host files into it:

```sh
python tools/images/fat32_put.py --format build/data.img tests/cuex/Cpp/build/main.cuex
```

The same command also works on an image the kernel already formatted:

```sh
python tools/images/fat32_put.py build/data.img path/to/app.cuex
python tools/images/fat32_put.py build/data.img path/to/lib.cudl --path /lib
```

For VMware, wrap the raw image first; VMware does not accept a bare `.img`:

```sh
python tools/images/make_vmdk.py build/data.img
```

Attach `build/data.vmdk` (not `build/data.img`) as the data disk. The default
descriptor uses `lsilogic` (SATA/SCSI); pass `--adapter ide` for an IDE
controller. Keep the existing format if VMware asks.

Attach the image as the second IDE disk and boot:

```sh
tools/vendor/QEMU/qemu-system-x86_64.exe -machine pc -m 256M \
  -drive file=dist/BIOS/CuKernel.img,format=raw,if=ide \
  -drive file=build/data.img,format=raw,if=ide,index=1 \
  -serial stdio
```

At the shell:

```text
cukernel> ListFiles /disk1
      7496  /disk1/main.cuex
cukernel> run /disk1/main.cuex
run: entering ring 3
hello from a CuEx C++ program
run: program exited with code 91
```

With multiple data disks, `disks` shows which device maps to `/diskN`; use
that path in `run`, for example `run /disk2/main.cuex`.

The Beta 1.2 kernel loader accepts PIE images, relocations, imports, exports,
and dependencies.  A PIE CuEx is based at 1 TiB; CuDL libraries take 64 MiB
slots at 1 TiB + 4 GiB.  The stack is at 2 TiB with `argc`/`argv` on entry,
dependencies load from `/disk1/lib` and `/system/lib`, and the native Cu
syscall table is available.  NX is not enabled yet, so writable user pages
remain executable even though the loader never creates a W+X segment.

Link user programs for this loader with a high image base and the large code
model so no 32-bit absolute relocations remain:

```sh
clang++ --target=x86_64-unknown-none-elf -ffreestanding -fno-pic -fno-pie \
  -mcmodel=large -mgeneral-regs-only -c app.cpp -o app.o
python tools/linker/culinker.py app.o -o CuEx/app.cuex \
  --entry _start --image-base 0x10000000000
```

`tests/cuex/Cpp/build.cmd` is a complete example that writes through syscall 1
and exits through syscall 0.

## Notes on the draft layout

The draft gives `CuSegment` fields that add up to **40 bytes** (`name`, `flags`,
`vaddr`, `file_size`, `mem_size`, `align`, `reserved`), so CuLinker uses 40-byte
segment records. `CuSymbol` and `CuReloc` are 32 bytes. `CuMagic` has 48 bytes
of named fields; CuLinker pads it to the required 64 bytes with zeros.
`CuManifest` has 96 bytes including the natural 4-byte alignment padding before
the `u64 build_id`.

## Kernel objects

The current `build/obj-amd64` objects are compiled with `-mcmodel=kernel` and assume
high-half addresses. They cannot be linked as an ordinary user-mode CuEx at
`0x400000`; a 32-bit relocation such as `__kernel_end + 0x7FF00FFF` intentionally
relies on `0xFFFFFFFF80xxxxxx` arithmetic. Use
`--image-base 0xFFFFFFFF80000000 --allow-kernel-addresses` for a kernel-image
experiment, and remember that a strict CuEx loader will reject a non-PIE image
outside the user canonical range. A future CuKM writer is the proper home for
kernel modules.
