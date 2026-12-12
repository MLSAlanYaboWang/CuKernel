# Bundled development tools

This directory exists so the project can be rebuilt without hunting for a
system-wide emulator install.

## QEMU

`QEMU/qemu-system-x86_64.exe` is QEMU 6.2.0, staged as a portable Windows
runtime. The required Windows DLLs and x86 PC firmware (`bios*.bin`,
`vgabios*.bin`, option ROMs, keymaps) are included beside it in the same
layout the executable expects:

```text
tools/vendor/QEMU/
  qemu-system-x86_64.exe
  qemu-system-x86_64w.exe
  *.dll
  share/
  lib/
```

Use it directly or let `build.py` find it:

```sh
tools/vendor/QEMU/qemu-system-x86_64.exe --version
python build.py --test
```

The non-`w` executable is used by default so serial output reaches the
terminal. Set `QEMU` to another executable to override it.

UEFI tests use the EDK2 firmware included with the QEMU runtime:
`share/edk2-x86_64-code.fd` for the firmware and `share/edk2-i386-vars.fd` as
the writable NVRAM template. Override them with `OVMF_CODE` and `OVMF_VARS` if
needed.

## QEMU AArch64

The bundled 6.2 runtime is x86-only. `QEMU/qemu-aarch64/` holds QEMU 11.1.0
with `qemu-system-aarch64.exe` and the Windows runtime files it needs.
`build.py` looks there, then in a standard QEMU install under
`C:\Program Files\qemu`, and on `PATH`; `QEMU_AARCH64` overrides the path.
The official QEMU package can also be installed with:

```sh
winget install --id SoftwareFreedomConservancy.QEMU --exact
```

The AArch64 tests use QEMU's `virt` machine with GICv2, a cortex-a57 CPU, and
a virtio-mmio block device:

```sh
python build.py --arch aarch64 --test
```

The root `run-aarch64.bat [DATA]` is a Windows launcher for the same QEMU
command; it builds the image if missing and accepts an optional raw or VMDK
data disk.

QEMU is licensed under GPLv2; the license texts are alongside the executable.
Corresponding source is available from <https://www.qemu.org/download/>. EDK2
license texts are in `QEMU/share/edk2-licenses.txt`.

## NASM

`NASM/nasm.exe` is NASM 3.02 and is used for both the 16-bit boot stages and
the ELF64 kernel assembly. `tools/vendor/NASM/ndisasm.exe` is included for
disassembly. NASM is distributed under the BSD 2-Clause license; see
`NASM/LICENSE`.

## LLVM

LLVM 21.1.8 is already installed system-wide at `F:\LLVM`. The build uses:

- `F:\LLVM\bin\clang++.exe`
- `F:\LLVM\bin\ld.lld.exe`
- `F:\LLVM\bin\lld-link.exe`
- `F:\LLVM\bin\llvm-objcopy.exe`

It was not copied into `DevTools` because the LLVM installation is much larger
than the QEMU runtime and the binaries are already on this machine. Override
any of these with `CXX`, `LD`, `LLD_LINK`, and `OBJCOPY` if needed.

## Python

The driver requires Python 3.10+ (it was verified with Python 3.14). No
third-party Python packages are required.

## FAT32 image injection

`fat32_put.py` creates a FAT32 data image with the same MBR/FAT layout as
`fat32::format`, or injects files into an image the kernel already formatted.
Each attached data image is mounted at `/disk1`, `/disk2`, … in probe order,
so this is how host-built CuEx files reach the guest:

```sh
# Fresh 64 MiB image with one CuEx file in /disk1
python tools/images/fat32_put.py --format build/data.img tests/cuex/Cpp/build/main.cuex

# Add a file to an existing image, or place one in an existing /disk1/lib
python tools/images/fat32_put.py build/data.img path/to/app.cuex
python tools/images/fat32_put.py build/data.img path/to/lib.cudl --path /lib

# A second data image mounts as /disk2
python tools/images/fat32_put.py --format build/data2.img path/to/other.cuex
```

On Git Bash, prefix a leading-slash path with `MSYS_NO_PATHCONV=1` if the
shell rewrites it to a Windows path.

Boot with the image as a data disk; the kernel auto-mounts it, `ListFiles /diskN`
shows the file, and `run /diskN/app.cuex` loads and executes a non-PIE CuEx.
Use `disks` to see which `/diskN` maps to which block device. The tool refuses
to overwrite an existing name (use the kernel's `rmfile` first), supports VFAT
long names, and updates both FAT copies and the primary/backup FSInfo sectors.

## VMware VMDK

VMware does not accept a bare raw `.img` as a virtual disk. Wrap the FAT32
data image in a VMDK descriptor:

```sh
python tools/images/make_vmdk.py build/data.img
python tools/images/make_vmdk.py build/data.img --adapter ide
```

This writes `build/data.vmdk` (the descriptor) and `build/data-flat.vmdk`
(the flat extent). Attach **`build/data.vmdk`** in VMware and choose "Keep
Existing Format" if asked. The default `ddb.adapterType` is `lsilogic`, which
works for SATA/SCSI; use `--adapter ide` for an IDE controller. Re-run the tool
after changing `build/data.img`, or pass `--link` to hardlink the raw image so
both names refer to the same bytes.

The kernel mounts non-boot disks in probe order: `/disk1` is the first data
disk, `/disk2` the second, and so on. An existing 8 GiB VMware data disk and a
new 64 MiB VMDK can coexist; run `disks` in the shell to see which is which,
then use the matching `run /diskN/app.cuex`. For a single CuEx run test, a
64 MiB VMDK is sufficient.

## Storage persistence check

`storage_persist_check.py` boots the raw BIOS image with a fresh 64 MiB data
disk, formats it, writes a small file, and then inspects `build/data.img`
directly. It verifies the payload bytes and the FAT32 short directory entry
(size and first cluster) in the host image, proving writes reach the disk
rather than staying in a kernel or QEMU cache. Run it after a build:

```sh
python tools/images/storage_persist_check.py
```

`storage_large_check.py` reproduces the VMware layout: the kernel boots from a
small image and the only non-boot disk is a multi-gigabyte SATA disk. It
formats that disk over AHCI, runs the in-kernel `disktest`, and checks the
chosen FAT geometry. The default is 8 GiB; use `--size-mib` to test another
size:

```sh
python tools/images/storage_large_check.py --size-mib 8192
python tools/images/storage_large_check.py --size-mib 16   # expect a clear reason
```
