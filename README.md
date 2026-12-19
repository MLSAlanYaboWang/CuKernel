# CuKernel

CuKernel is an original 64-bit kernel bring-up project with two architectural
targets. The AMD64 target is the main line: **stage 1** covers firmware
handoff, the transition to long mode, the core CPU descriptor tables,
interrupt delivery, basic devices, and a small physical frame allocator;
**stage 2** adds a kernel-owned page-table API, a page-backed kernel heap, a
block layer, and a FAT32/VFAT filesystem. The AArch64 target is a bring-up
port that boots under QEMU `virt` either directly with a device tree or
through AArch64 UEFI `BOOTAA64.EFI`, runs from a 48-bit identity map,
installs exception vectors, and reuses the shared heap, page-table, FAT32,
file, shell, framebuffer, and desktop modules over virtio-mmio devices.

The AMD64 kernel is written for `x86_64-unknown-none-elf`. It has no host C
library, no C++ runtime, no external kernel sources, and no third-party
bootloader. Both BIOS and UEFI boot paths are supported, and the build emits
bootable ISO images for each. The AArch64 kernel is written for
`aarch64-unknown-none-elf`. The build emits a Linux-style Image that QEMU
boots with the device tree pointer in `x0`, a UEFI PE/COFF application with
an ESP and ISO, plus an ELF for symbols and maps.

## Cooper 2026Y12M

The 2026Y12M release (codename **Cooper**) packages the desktop, CuFont/TrueType
and CuShell/ABI standardization work:

- **Slot API/ABI**: [`docs/SLOT_API_ABI.md`](docs/SLOT_API_ABI.md) documents
  every fixed slot (0..21) and the reserved slots 22..31; 
  [`docs/MODULE_ABI.md`](docs/MODULE_ABI.md) is the normative core/module
  boundary; [`docs/SLOT_SYMBOLS.md`](docs/SLOT_SYMBOLS.md) lists reserved and
  occupied symbol names per slot.
- **CuShell**: command names are canonical with an uppercase first letter
  (lookup stays case-insensitive); CuSh keywords are `Set`, `Unset`, `Echo`,
  `If`, `Call`, `Exit`, `Cd`, `Run`.  Untargeted commands are pushed to the
  minimum-depth shell among the fixed 10 shells; push never expands a queue and
  round-robin wraps `9 -> 0`.  See [`docs/CUSHELL.md`](docs/CUSHELL.md).
- **Desktop & fonts**: shared AMD64/AArch64 desktop, `Courier.CuFt` 8x16, and
  TrueType `.ttf` loading.
- Kernel banner: `CuKernel 2026Y12M (Cooper)`; `$OS_VERSION` is `2026Y12M`.

## Beta 1.2.0 — desktop and dynamic images

Beta 1.2.0 completes the user-mode image path and adds the first desktop
assets:

- **argv**: CuEx images start with a native `argc`/`argv` stack vector on
  AMD64 and AArch64; `Run`, `Spawn`, and CuCm dispatch pass real arguments.
- **PIE and CuDL**: `RELATIVE64`, `ABS64`, `ABS32`, `PC32`, and `PLT32`
  relocations; import, export, and dependency tables; recursive CuDL loading
  from `/disk1/lib` and `/system/lib`; weak-symbol handling; cycle detection.
  CuDL imports are bound, not just recorded.
- **CuFont**: CuFont v1 (`.cufo`), raw 8x16 binary **CuFt**
  (`Courier.CuFt`, 16 bytes per character for 0x00..0xFF), and TrueType
  `.ttf` loading with on-load glyph rasterization and proportional advances.
- **Desktop**: shared AMD64/AArch64 compositor with icon pack loading
  (`resource/*.cuic` from `cudesktop.cukm`), Start menu, taskbar clock,
  drag/raise/minimize/maximize/close windows, three clickable themes, and
  live System/Files/Network/Controls/Devices/Threads/Processes apps.
  Desktop fonts load from `Courier.CuFt` or `desktop.ttf` on `/disk1` when
  present.
- **CuDv and CuDriver**: the `.cudv` dual-architecture driver package, the
  kernel `drivers` registry, and the optional `cu.driver` standard module.
- **CuInstaller**: an on-demand CuKM (slot 21, not in the boot bundle).
  `LoadModule CuInstaller` takes over the console, formats a target data
  disk as CuFS, copies the live `/disk1` tree, and writes
  `system/install.log`.
- **Tests**: `tests/dynamic/` is an end-to-end PIE + CuDL fixture that also
  prints `argc`/`argv`.

The full plan and status are in [`docs/BETA-1.2.0.md`](docs/BETA-1.2.0.md).
AArch64 now has a UEFI GOP loader and framebuffer desktop; see the plan and
status there.

## Beta 1.1.0 — CooperOS MVP

Beta 1.1.0 adds the host and guest tools the distribution needs:

- **CuSh** scripts (`.cush`) with variables, conditions, `call`, `exit`, and
  `AutoRun.cush` execution when `AutoRun=True` in `settings.cfg`.
- **CuCm** command modules (`.cucm`): MXA archives with `description`,
  `x86_64/<name>.bin`, and `aarch64/<name>.bin`.  The shell resolves them
  from the current directory, `/system/commands`, and installed applications,
  and enters the arch payload through the CuEx/PoEx loader.
- **CuPk** packages (`.cupk`) and the `cuco` toolkit: build, inspect, verify,
  dependency resolution, install/remove into `software/application`, plus
  CuIc icon archives and `.zip`/`.mxa` packing.
- **CuFS v1**: a native 4 KiB-block filesystem with a formatter, checker,
  host reader/writer, and a kernel mount path planned for the disk installer.
- **CuEx arch/sys fields**: CuMagic bytes 44..47 carry target architecture
  and system ABI; the loader rejects mismatches before mapping.
- **Native file syscalls**: `open/read/write/close/seek/stat/list/mkdir/
  unlink/getcwd/chdir/rename/truncate` on `int 0x80`, in addition to
  `exit/write/ticks/sleep`.
- **AArch64 parity**: CuMemory owns the AArch64 heap through the same module
  ABI, the EL0 loader runs AArch64 CuEx images with the native syscall set,
  and the virtio-net-mmio driver completes the network path on the second
  architecture.
- **CuFS v1 in the kernel**: a native driver mounts CuFS volumes as
  `/disk1..4`, and the filesystem front end dispatches between FAT32 and CuFS
  so the CooperOS system volume boots directly from CuFS.
- **Processes and threads**: `CuThread` creates real kernel threads and
  `CuProcess` spawns, waits for, and collects CuEx/PoEx processes; both
  architectures share the implementation.
- **CuNetwork**: ARP, IPv4/IPv6, ICMP/ICMPv6, UDP connections, and device
  drivers for NE2000 (AMD64) and virtio-net-mmio (AArch64).
- **Standard module set**: 19 release services in slots 0..18 plus the
  optional `cu.hello` probe; see `docs/MODULE_SET.md`.

The repository root is standardized: `include/` (headers), `src/` (kernel),
`sdk/`, `tests/`, `tools/` (`cutool`, `popack`, `cuco`, `binarycast`, `cufs`,
`linker`, `mxa`, vendored `vendor/`), `docs/` (specifications), `dist/`
(outputs), and `build/` (intermediates).  The full plan is in
[`docs/BETA-1.1.0.md`](docs/BETA-1.1.0.md).

```sh
python build.py --modules ..\CuKernel-Standard-Modules --test
python build.py --arch aarch64 --test
python -m unittest discover -s tools/cuco/tests -v
python tools/cufs/selftest.py
python tools/binarycast/selftest.py
python tools/linker/selftest.py
python tools/cufont/selftest.py
python tests/dynamic/run_test.py
python tests/drivers/run_test.py
```

## Beta v1 modularization (0.3.0B)

Beta v1 splits the project into three sibling Git repositories:

- `CuKernel` — core only: boot, arch primitives, boot memory, CuKM/CuMB
  loading, service registry, capabilities, module lifecycle, early log,
  panic and syscall entry.
- `CuKernel-Standard-Modules` — the 19 standard modules, built as fixed-slot
  CuKM images (`sdk/`, `tools/build.py`, `module.json` per module).
- `CuKernel-Standard-Modules-Attack-Test` — robustness, fault-injection and
  fuzz cases; expected outcomes are clean rejection or Rescue.

AMD64 modules load from the embedded CuMB bundle into 8 MiB slots at
`0xFFFFFFFFD0000000`. The bundle, CuKM headers and members are SHA-256
checked; segments are mapped RX/R/RW/NX and W+X images are rejected. The
SDK C ABI is documented in [`docs/MODULE_ABI.md`](docs/MODULE_ABI.md) and the
fixed-base profile in [`docs/formats/SPEC.md`](docs/formats/SPEC.md).

Current B1 progress:

- `cu.hello` — runtime probe and service/lifecycle test.
- `cu.memory` — owns the 64 MiB AMD64 kernel heap; the core keeps only a small
  boot heap for module loading and rebinds `heap::` after `cu.memory` starts.
- PoEx/PoDL user packages — recursive nested CuEx containers with per-member
  SHA-256, unique names, overlap/stack checks and a four-level depth limit.
  PoDL packages libraries into the same user address space; CuDL relocations
  and symbol binding remain a later loader milestone.

Build with the sibling module repository:

```sh
python build.py --modules ..\CuKernel-Standard-Modules --test
python build.py --test-uefi
python build.py --arch aarch64 --test
```

## Current status

Verified in QEMU 6.2.0 with a 256 MiB PC using SeaBIOS and EDK2:

- 512-byte stage 1 loaded by the firmware at `0x7C00`
- stage 2 loaded from LBA 1 through BIOS `INT 13h` (extended or
  geometry-queried CHS reads)
- A20 enabled and tested
- E820 firmware memory map collected
- PAE, `EFER.LME`, paging, and long mode enabled
- BIOS path: VBE controller query, 32-bit packed/direct-colour mode selection
  (1024x768, 800x600, or 640x480), linear framebuffer published in
  `BootInfo`, and a 2 MiB-page identity mapping for the framebuffer
- BIOS path: first 1 GiB identity-mapped with 2 MiB pages; UEFI path: 512 GiB
  identity-mapped with 1 GiB leaves
- kernel mapped at `0xFFFFFFFF80100000` with a higher-half alias
- GDT with 64-bit code/data, user selectors, and a 64-bit TSS
- dedicated double-fault IST stack
- 256-entry IDT with 32 exception and 16 IRQ gates installed
- 8259 PIC remapped to vectors `0x20`–`0x2F`
- PIT at 100 Hz and a scancode-set-1 keyboard driver
- PS/2 mouse on IRQ12 plus UHCI and xHCI USB HID mice (USB 1.1 and USB 3.0
  ports), with relative boot reports, absolute report-protocol axes parsed
  from the HID report descriptor, signed handling, and screen clamping
- linear framebuffer text console on both firmware paths (VBE on BIOS, GOP on
  UEFI) with a VGA text fallback, plus COM1 serial mirroring
- `Gui` desktop: gradient background, draggable windows, close buttons,
  taskbar restore, and a software mouse pointer; Esc returns to the shell
- formatted panic path with an interrupt-frame register dump
- E820-driven 4 KiB physical frame bitmap allocator for the mapped 1 GiB
- kernel-owned PML4 installed in `CR3` after the allocator starts
- 4 KiB and 2 MiB mapping API with huge-page splitting, unmapping, TLB
  invalidation, and page-table frame reclamation
- boot-time page-table self-test covering translation, splitting, access, and
  teardown
- lazily grown 64 MiB virtual kernel heap with 16-byte alignment, first-fit
  splitting, adjacent-block coalescing, and a boot-time self-test
- UEFI PE/COFF loader that converts `GetMemoryMap` into the same `cu::BootInfo`
  ABI, queries GOP for framebuffer details, calls `ExitBootServices`, and
  enters the kernel unchanged
- bootable BIOS and UEFI ISO images built directly by `build.py` using El
  Torito floppy emulation and an EFI System Partition entry
- ATA PIO and AHCI block layer with boot-disk and ESP detection
- FAT32 formatter and driver with VFAT long names and multi-volume mounts
  (`/disk1`, `/disk2`, … in non-boot probe order)
- FAT32 file writes with cluster-chain growth, truncate/extend, directory-entry
  updates, both FAT copies, and FSInfo free-space accounting
- kernel `File` object supporting read, write, seek, and truncate, plus
  `Format`, `Disks`, `ListDirectories`, `ListFiles`, `FileSystemTree`,
  `Mkdir`, `Rmdir`, `MkFile`, `RmFile`, `Write`, `Append`, `Cat`, and
  `DiskTest` shell commands
- hard-disk read/write self-test that writes 8 KiB, unmounts and remounts,
  verifies every byte, truncates, extends, and re-verifies across remounts
- interactive serial/display shell (`Help`, `Info`, `Mem`, `Vm`, `Heap`,
  `Format`, `Disks`, `ListDirectories`, `ListFiles`, `FileSystemTree`,
  `Mkdir`, `Rmdir`, `MkFile`, `RmFile`, `Write`, `Append`, `Cat`, `Run`,
  `Sector`, `DiskTest`, `Ticks`, `Clear`, `Reboot`, `Halt`, plus the `Gui`
  desktop)
- warm kernel reload (`ReloadKernel [path]`) on both targets: the new image
  restarts the kernel in place and automatically refreshes the boot record
  and firmware memory map (AMD64 copies both to stable low pages; AArch64
  reparses the device tree) before reinitializing every subsystem
- CuEx user-mode execution path: kernel-side MXA/CuEx reader, a per-process
  user PML4 with 4 KiB mappings, ring-3 entry through `IRETQ`, and `int 0x80`
  `exit`/`write` syscalls; `Run /disk1/app.cuex` loads and executes the image

### AArch64 bring-up status

Verified in QEMU 11.1.0 with `-machine virt,gic-version=2 -cpu cortex-a57`:

- Linux-style Image loaded at `0x40080000`; QEMU jumps to the kernel text at
  `0x40100000` and supplies the device tree in `x0`
- flattened device tree parsed into the same `cu::BootInfo` memory map ABI
- 4 KiB granule, 48-bit VA, four-level tables; 4 GiB identity map with the
  0..1 GiB peripheral window marked as device memory
- TTBR0 identity map plus TTBR1 top-half window, with kernel-owned tables
  installed after the frame allocator starts
- PL011 console and polled serial input; ANSI color escape sequences
- exception vector table with register save/restore, GICv2, and the EL1
  generic timer
- shared bitmap frame allocator, kernel heap, and page-table self-test
- virtio-mmio block and network drivers (legacy and modern transports)
  feeding the shared FAT32/CuFS, `File`, `net`, and shell modules
- EL0 user-mode loader with the native Cu syscall table, per-process address
  spaces, and `cu.process` spawn/wait support
- CuMemory binds the module heap exactly like AMD64
- PSCI system reset

The AArch64 target now boots through UEFI (`BOOTAA64.EFI`) with a GOP
framebuffer and a view-only desktop.  It still has no PS/2 or USB pointer,
ACPI, or SMP.  The direct `-kernel` path has no framebuffer and stays serial
only.  It executes from the identity map; the higher-half constant is
published in `BootInfo` and used for the heap and module windows.

### Scope boundaries

Stage 2 currently covers the page-table API, the kernel heap, both firmware
boot paths, block storage, FAT32 and native CuFS volumes, a network stack,
kernel threads and user processes, and the CuEx/PoEx user-mode path on both
architectures. The loader accepts PIE and fixed-base images, applies
`RELATIVE64`/`ABS64`/`ABS32`/`PC32`/`PLT32` relocations, resolves imports and
exports, loads CuDL dependencies recursively, places a native `argc`/`argv`
stack at 2 TiB, and implements the native Cu syscall table (exit, write,
open, read, close, seek, stat, args, mkdir, unlink, list, getcwd, chdir,
ticks, sleep, getpid, arch, sys, rename, truncate). PIE executables are based
at 1 TiB and CuDL libraries at 1 TiB + 4 GiB. NX is disabled because the
kernel's
inherited page tables have not been audited for bit 63, so writable user pages
are still executable; the loader does not create a W+X segment. There is no
preemptive user scheduler or user page-fault mapper. The build produces a raw BIOS disk image, a
BIOS El Torito ISO, a UEFI PE/COFF application with its FAT ESP, a UEFI El
Torito ISO, and a 64 MiB data disk image at `build/data.img` for the
filesystem. The AArch64 build produces a Linux-style Image and an ELF with
symbols.

## Build

### Toolchain used for the verified build

| Tool | Version | Location |
| --- | --- | --- |
| Clang/Clang++ | 21.1.8 | `F:\LLVM\bin` (also discoverable through `CXX`) |
| LLD (ELF) | 21.1.8 | `F:\LLVM\bin` (also `LD`) |
| lld-link (PE/COFF) | 21.1.8 | `F:\LLVM\bin` (also `LLD_LINK`) |
| llvm-objcopy | 21.1.8 | `F:\LLVM\bin` (also `OBJCOPY`) |
| NASM | 3.02 | `DevTools\NASM\nasm.exe` |
| QEMU x86_64 | 6.2.0 | `DevTools\QEMU\qemu-system-x86_64.exe` |
| QEMU AArch64 | 11.1.0 | `DevTools\QEMU\qemu-aarch64` (also `QEMU_AARCH64`) |
| EDK2 firmware | QEMU 6.2 bundle | `DevTools\QEMU\share\edk2-*.fd` |
| Python | 3.14 | `python` on `PATH` |

`build.py` discovers these paths directly and supports environment overrides:
`CXX`, `LD`, `LLD_LINK`, `OBJCOPY`, `NASM`, `QEMU`, `QEMU_AARCH64`,
`OVMF_CODE`, and `OVMF_VARS`. See `tools/vendor/README.md`.

### Commands

```sh
python build.py                 # build both firmware paths, ISOs, and data disk
python build.py --run           # build, then boot the raw BIOS image
python build.py --uefi          # build, then boot the UEFI ESP under EDK2
python build.py --test          # BIOS raw, BIOS ISO, and AHCI storage tests
python build.py --test-ahci     # AHCI storage test only
python build.py --test-uefi     # UEFI ESP and ISO tests
python build.py --test-reload   # BIOS raw in-place kernel reload test
python build.py --test --test-uefi  # all five boot/storage paths
python build.py --arch aarch64        # build the AArch64 Image and ELF
python build.py --arch aarch64 --run  # build, then boot AArch64 under QEMU virt
python build.py --arch aarch64 --test # build, then run the AArch64 smoke test
```

The BIOS QEMU commands add `-usb -device usb-mouse,id=usbmouse`; the kernel
enumerates it through UHCI in addition to the emulated PS/2 mouse. Remove
those two options to test the PS/2-only path. To exercise xHCI/USB 3.0
instead, boot a `q35` machine with
`-device qemu-xhci,id=xhci -device usb-mouse,bus=xhci.0,id=usbmouse`.

```sh
python build.py --arch aarch64 --test-reload  # AArch64 reload test
python build.py --arch aarch64 --test-uefi-aarch64  # AArch64 UEFI + GOP test
python build.py --clean         # remove build products
```

On Windows, `run-aarch64.bat [DATA]` launches the AArch64 QEMU image without
needing to type the QEMU command. It builds the image if it is missing,
creates a blank `build/data.img` if needed, and accepts an optional raw image
or VMDK as the data disk.

With `mingw32-make`:

```sh
mingw32-make
mingw32-make run
mingw32-make uefi
mingw32-make test
mingw32-make test-ahci
mingw32-make test-uefi
mingw32-make test-reload
mingw32-make aarch64
mingw32-make run-aarch64
mingw32-make test-aarch64
mingw32-make test-uefi-aarch64
mingw32-make test-reload-aarch64
mingw32-make clean
```

### Output

```text
dist/BIOS/CuKernel.img         bootable raw BIOS disk image (1.44 MiB)
dist/BIOS/CuKernel.elf         ELF64 with symbols
dist/BIOS/CuKernel.map         linker map
dist/UEFI/BOOTX64.EFI          AMD64 UEFI PE/COFF application
dist/UEFI/BOOTAA64.EFI         AArch64 UEFI PE/COFF application
dist/UEFI/CuKernel-aarch64-esp.img  AArch64 FAT16 EFI System Partition
dist/UEFI/CuKernel-esp.img     FAT16 EFI System Partition
build/data.img                   64 MiB data disk for /disk1
dist/ISO/BIOS/CuKernel.iso     BIOS El Torito ISO
dist/ISO/UEFI/CuKernel.iso     AMD64 UEFI El Torito ISO
dist/ISO/UEFI/CuKernel-aarch64.iso  AArch64 UEFI El Torito ISO
dist/AArch64/CuKernel.img      AArch64 Linux-style Image for QEMU -kernel
dist/AArch64/CuKernel.elf      AArch64 ELF with symbols
dist/AArch64/CuKernel.map      AArch64 linker map
dist/desktop/cudesktop.cukm     CuDesktop launcher and CuIc icon resources
```

Boot the raw image manually with:

```sh
tools/vendor/QEMU/qemu-system-x86_64.exe \
  -machine pc -m 256M \
  -drive file=dist/BIOS/CuKernel.img,format=raw,if=ide \
  -drive file=build/data.img,format=raw,if=ide,index=1 \
  -usb -device usb-mouse,id=usbmouse \
  -serial stdio
```

Boot the BIOS ISO:

```sh
tools/vendor/QEMU/qemu-system-x86_64.exe \
  -machine pc -m 256M \
  -cdrom dist/ISO/BIOS/CuKernel.iso -boot order=d \
  -drive file=build/data.img,format=raw,if=ide,index=1 \
  -usb -device usb-mouse,id=usbmouse \
  -serial stdio
```

Boot the UEFI ISO under the bundled EDK2 firmware:

```sh
tools/vendor/QEMU/qemu-system-x86_64.exe \
  -machine pc -m 256M \
  -drive if=pflash,format=raw,readonly=on,file=tools/vendor/QEMU/share/edk2-x86_64-code.fd \
  -drive if=pflash,format=raw,file=build/uefi/vars.fd \
  -cdrom dist/ISO/UEFI/CuKernel.iso -boot order=d \
  -drive file=build/data.img,format=raw,if=ide,index=1 \
  -serial stdio
```

Boot the AArch64 Image under QEMU virt:

```sh
tools/vendor/QEMU/qemu-aarch64/qemu-system-aarch64.exe \
  -machine virt,gic-version=2 -cpu cortex-a57 -m 256M \
  -kernel dist/AArch64/CuKernel.img \
  -drive if=none,id=data0,file=build/data.img,format=raw \
  -device virtio-blk-device,drive=data0 \
  -serial stdio -display none
```

Boot the AArch64 UEFI ESP under the bundled EDK2 AArch64 firmware:

```sh
tools/vendor/QEMU/qemu-aarch64/qemu-system-aarch64.exe \
  -machine virt,gic-version=2 -cpu cortex-a57 -m 256M \
  -drive if=pflash,format=raw,readonly=on,file=tools/vendor/QEMU/qemu-aarch64/share/edk2-aarch64-code.fd \
  -drive if=none,id=esp,file=build/uefi-aarch64/esp.img,format=raw \
  -device virtio-blk-device,drive=esp \
  -drive if=none,id=data0,file=build/data.img,format=raw \
  -device virtio-blk-device,drive=data0 \
  -device ramfb -serial stdio -display none
```

On Windows, `run-aarch64.bat` wraps the direct `-kernel` command. It builds
`dist/AArch64/CuKernel.img` if it is missing, creates a blank
`build/data.img` if needed, and accepts an optional data image or VMDK:

```bat
run-aarch64.bat
run-aarch64.bat build\data.vmdk
```

On the direct `-kernel` path the AArch64 port has no framebuffer, so its
output stays on the serial console.  The UEFI path supplies a GOP
framebuffer for the desktop; the shell itself remains on PL011 serial.

`build/data.img` starts blank. At the shell, run `format diskN` to create and
mount the Nth non-boot disk at `/diskN`; every non-boot disk with a valid
FAT32 volume is mounted automatically at boot (`/disk1`, `/disk2`, … in probe
order). Create/populate a disk on the host with `tools/images/fat32_put.py
--format` before booting. For VMware, wrap each raw image with
`tools/images/make_vmdk.py` and attach the resulting `.vmdk`; the first attached
data disk is `/disk1`, the second `/disk2`, and so on.

`build/uefi/vars.fd` is a writable copy of `edk2-i386-vars.fd`; `build.py`
creates it for the UEFI test targets.

### Release channels

Each release carries a channel letter:

| Letter | Name | Purpose |
| --- | --- | --- |
| A | alpha | internal testing |
| B | beta | public testing; uses Git. Not active while the project is alpha. |
| R | blister copper | release candidate |
| C | copper | official release |
| W | waxed copper | long-term support |
| Z | bronze | archival |

The current tree is **2026Y12M** (Cooper, beta channel B, public testing).

## Boot chain

### Disk contract

| LBA | Contents |
| --- | --- |
| 0 | 512-byte stage 1 with `0x55AA` signature |
| 1–64 | stage 2, padded to a fixed 32 KiB slot |
| 65+ | flat kernel image, padded to 512-byte sectors |

### Stage 1 (`src/boot/BIOS/stage1.asm`)

Uses BIOS `INT 13h` extended reads for hard disks (and for the raw image
path). When the boot drive is a floppy (`DL < 0x80`), as with El Torito floppy
emulation, it falls back to CHS reads using 1.44 MiB geometry. It loads the
fixed stage-2 slot into `0x0000:0x8000`, preserves the BIOS boot drive, and
jumps there.

### Stage 2 (`src/boot/BIOS/stage2.asm`)

1. Initializes COM1 for early diagnostics.
2. Enables and verifies A20.
3. Collects up to 120 E820 entries into `0x6100`.
4. Publishes a `cu::BootInfo` record at `0x6000`.
5. Reads the kernel image from LBA 65 into a low-memory staging buffer.
6. Queries VBE, selects a 32-bit 1024x768/800x600/640x480 linear mode, calls
   `4F02h` with the linear-framebuffer bit, and publishes the geometry and
   pixel layout in `BootInfo`. A missing or unsupported controller is
   non-fatal and leaves the VGA text fallback.
7. Builds PML4/PDPT/PD tables with 2 MiB pages:
   - identity map `0x0000000000000000`–`0x0000000040000000`
   - higher-half map `0xFFFFFFFF80000000`–`0xFFFFFFFFC0000000`
   - the VBE framebuffer range, cache-disabled, in its own 1 GiB region
8. Enables PAE, `EFER.LME`, and paging, then enters 64-bit mode.
9. Copies the kernel to physical `0x00100000` and jumps to
   `0xFFFFFFFF80100000` with `RDI = 0x6000`.

Kernel reads are verified: `build.py` passes the first eight bytes of the flat
image, and stage 2 retries the alternate read path (extended versus CHS) when
verification fails. CHS reads query the drive geometry with `INT 13h AH=08h`
instead of assuming 1.44 MiB geometry, and a failure prints
`kernel image read or verification failed` rather than hanging.

### UEFI loader (`src/boot/UEFI/loader.cpp`)

The UEFI path is a freestanding PE/COFF application built for
`x86_64-unknown-windows` and linked with `lld-link`. It embeds the flat kernel
image as read-only data and reproduces the stage-2 contract:

1. Allocates page tables and a BootInfo block below 1 GiB.
2. Locates the Graphics Output Protocol and records the linear framebuffer
   address, size, dimensions, stride, and RGBX/BGRX format.
3. Calls `GetMemoryMap` and `ExitBootServices`.
4. Translates UEFI descriptors into `cu::MemoryMapEntry` records, splitting
   firmware ranges and marking loader-owned pages reserved.
5. Copies the embedded kernel to physical `0x00100000`.
6. Identity-maps the first 512 GiB with 1 GiB leaves and maps the 1 GiB
   higher-half window at `0xFFFFFFFF80000000` with 2 MiB leaves.
7. Enters `0xFFFFFFFF80100000` with `RDI` pointing at BootInfo.

`entry.asm` performs the `CLI`, `CR3` switch, and final jump. The BootInfo block
and page tables stay below 1 GiB so the kernel's first-1-GiB identity map still
reaches them after `vmm::initialize()` installs its own PML4. No kernel source
is UEFI-specific.

The build produces a partitioned FAT16 EFI System Partition for direct disk
boot and a superfloppy FAT16 image for the El Torito EFI entry. The UEFI ISO
also carries a standard `/EFI/BOOT/BOOTX64.EFI` tree, so firmware that scans
the ISO filesystem can find the loader without using the catalog. The BIOS ISO
uses 1.44 MiB floppy emulation; the stages switch to CHS reads for floppy drive
numbers and query the firmware geometry, so a different emulated geometry still
loads the kernel correctly.

### AArch64 boot path (`src/module/AArch64/entry.S`)

QEMU loads the Linux-style Image at `0x40080000`, jumps to the kernel text at
the header's `text_offset` (`0x40100000`), and passes the flattened device
tree in `x0`. The entry stub saves that pointer, clears `.bss`, installs a
32 KiB stack, and calls `aarch64_early_main`.

`aarch64_early_main` (`src/module/AArch64/boot.cpp`) builds a four-level
table whose level-1 entries map the first 4 GiB: the `0`–`1 GiB` peripheral
window is device memory and the remaining blocks are normal memory. It
programs `MAIR_EL1`, `TCR_EL1`, `TTBR0_EL1`, and `SCTLR_EL1`, points
`VBAR_EL1` at the exception vector table, enables the MMU, parses the device
tree into `cu::BootInfo`, and returns that record to `kernel_main`.

`vmm::initialize()` then allocates kernel-owned top-level tables from the
frame allocator, mirrors the identity map with 1 GiB blocks, enables TTBR1 for
the top-half heap window, and runs the same mapping, splitting, and unloading
self-test shape as the AMD64 port. The ELF is linked at its physical address,
so execution continues from the identity map after the tables are replaced.

The AArch64 UEFI path (`src/boot/UEFI/aarch64_loader.cpp`) embeds the flat
kernel in `BOOTAA64.EFI`, copies it to `0x40100000`, queries GOP, converts the
UEFI memory map to the same E820-shaped records, calls `ExitBootServices`,
builds a 4 KiB-granule identity table, and enters the kernel with `x0`
pointing at `BootInfo`. `aarch64_early_main` recognizes the `CuK1` magic and
skips the device-tree path. `vmm::initialize()` maps the GOP framebuffer as
device memory, so the shared desktop and CuFont renderer work on both
architectures.

### Kernel entry (`src/module/AMD64/entry.asm`)

The entry stub installs a 32 KiB stack, zeroes `.bss`, forwards the `BootInfo`
pointer, and calls `kernel_main`. `src/boot/linker.ld` places the loaded
image at virtual `0xFFFFFFFF80100000` with LMA `0x00100000`.

### Low-memory map used by the BIOS path

The UEFI loader allocates its own page tables and BootInfo block below 1 GiB
instead of using these fixed addresses.

| Address | Use |
| --- | --- |
| `0x1000` | PML4 |
| `0x2000` | low PDPT |
| `0x3000` | shared page directory |
| `0x4000` | higher-half PDPT |
| `0x6000` | `cu::BootInfo` |
| `0x6100` | E820 entries |
| `0x8000` | stage 2 (resident code must stay below `0xE000`) |
| `0xE000` | VBE controller information (512 bytes) |
| `0xE200` | VBE mode information (256 bytes) |
| `0xF000` | framebuffer page directory |
| `0x10000` | kernel staging |
| `0x100000` | kernel physical image |

## Source style

[`STYLE.md`](STYLE.md) defines the `.hpp`, `.cpp`, and `.asm` conventions:
headers omit parameter names, implementations name every parameter with the
opening brace on its own line, and assembly indents local labels and their
instructions by hierarchy.

## Kernel interfaces

Public declarations are under `include/`; implementations are under
`src/module/`. Architecture-selected headers live in `include/AMD64` and
`include/AArch64`; the build adds the matching directory to the include path.
Portable implementations (`lib.cpp`, `memory.cpp`, `heap.cpp`, `fat32.cpp`,
`file.cpp`, and `shell.cpp`) are shared, while architecture-specific modules
live in `src/module/AMD64` and `src/module/AArch64`.

AMD64 headers:

- `include/AMD64/types.hpp` — fixed-width types, address constants
- `include/AMD64/bootinfo.hpp` — loader/kernel ABI and E820 types
- `include/AMD64/gdt.hpp` — selectors and descriptor-table entry points
- `include/AMD64/idt.hpp` — IDT API
- `include/AMD64/interrupts.hpp` — `InterruptFrame`, vector constants, names
- `include/AMD64/pic.hpp`, `pit.hpp`, `keyboard.hpp`, `mouse.hpp`, `serial.hpp`
- `include/AMD64/hid.hpp` — shared HID report-descriptor parser and mouse layout
- `include/AMD64/usb.hpp` — USB mouse dispatch and HID report type
- `include/AMD64/xhci.hpp` — xHCI controller and HID mouse polling
- `include/AMD64/console.hpp` — framebuffer/VGA console and formatting API
- `include/AMD64/framebuffer.hpp` — pixel, rectangle, line, and glyph primitives
- `include/AMD64/gui.hpp` — desktop entry point and availability check
- `include/AMD64/memory.hpp` — frame allocator and firmware-map access
- `include/AMD64/vmm.hpp` — kernel page tables and mapping API
- `include/AMD64/heap.hpp` — kernel heap and statistics
- `include/AMD64/block.hpp` — IDE/AHCI block devices and sector I/O
- `include/AMD64/fat32.hpp` — FAT32/VFAT format, mount, path, read, and write
  operations
- `include/AMD64/file.hpp` — kernel file handle backed by FAT32
- `include/AMD64/panic.hpp` — fatal diagnostics
- `include/AMD64/shell.hpp` — interactive shell
- `include/version.hpp` — version and build-stage macros, shared by both targets

AArch64 headers mirror the shared interfaces (`types.hpp`, `bootinfo.hpp`,
`cpu.hpp`, `console.hpp`, `serial.hpp`, `memory.hpp`, `vmm.hpp`, `heap.hpp`,
`block.hpp`, `fat32.hpp`, `file.hpp`, `shell.hpp`, `gui.hpp`, `panic.hpp`) and
add `dtb.hpp`, `gic.hpp`, and `exceptions.hpp`. The AArch64 `gui.hpp` is a stub
that reports the desktop as unavailable. `include/timer.hpp` is the
architecture-neutral timer API.

The loader ABI is an 80-byte packed version-2 `cu::BootInfo` with the `"CuK1"`
magic. In addition to the memory map, kernel location, and higher-half base, it
carries an optional linear framebuffer address, size, width, height, stride,
and pixel format, supplied by UEFI GOP or the BIOS VBE mode setter. Firmware entries use the standard 24-byte E820 layout. Both
loaders produce the same record; the UEFI loader converts UEFI descriptors into
it and marks its own BootInfo and page-table ranges reserved.

## Virtual memory

`src/module/AMD64/vmm.cpp` takes ownership of address translation after
`memory::initialize()`:

1. Allocates a fresh PML4, PDPTs, and page directories from the frame
   allocator. The loader's tables at `0x1000`–`0x4FFF` remain reserved but are
   no longer referenced.
2. Mirrors the stage-2 layout: 2 MiB pages covering the first 1 GiB in both
   the identity subtree (`PML4[0]`) and the higher-half subtree (`PML4[511]`,
   PDPT entry 510). The subtrees are independent, so an operation on one alias
   never changes the other.
3. Maps an optional linear framebuffer (BIOS VBE or UEFI GOP) identity-style
   with caching disabled, loads the new PML4 into `CR3`, and verifies the
   kernel, identity, higher-half, and framebuffer translations.
4. Runs a self-test at `0xFFFFFFFFC0000000`: install a 2 MiB mapping, split it
   by mapping a 4 KiB page inside it, verify both translations and a
   read/write, unmap, and reclaim the temporary tables. Initialization fails,
   and `kernel_main` panics, if any step does not hold.

`include/AMD64/vmm.hpp` exposes `map_page`, `map_huge_page`, `map_range`,
`unmap_page`, `unmap_range`, `translate`, `is_mapped`, `pml4_frame`, and
`table_frames`.

The caller chooses the virtual region; there is no virtual address allocator
yet. `map_page` splits a covering 2 MiB or 1 GiB entry and replaces an existing
4 KiB leaf. `unmap_page` splits a huge entry when needed and returns empty page
tables to the frame allocator. The PML4 and PDPTs are retained. Translations
are invalidated with `INVLPG`, or with a `CR3` reload when a huge entry was
split.

The API is not synchronized: initialization runs with interrupts disabled and
the shell is single-threaded. Page-table frames are accessed through the
identity map. SMP locking and a dedicated direct physical map are later-stage
work.

### AArch64 translation tables

`src/module/AArch64/vmm.cpp` implements the same mapping API over AArch64
stage-1 tables with a 4 KiB granule and 48-bit virtual addresses. TTBR0 holds
the identity map and TTBR1 holds the top-half window used by the heap. The
implementation allocates intermediate tables from the frame allocator, splits
1 GiB and 2 MiB blocks on demand, returns empty tables when a page is
unmapped, and invalidates translations with `TLBI VAE1IS`.

The self-test maps and frees a 4 KiB page at 4 GiB, maps a 2 MiB block at
5 GiB, splits it by mapping a page inside it, and unmaps the whole range. A
failure is fatal during boot.

## Kernel heap

`src/module/heap.cpp` provides the kernel heap. It reserves a 64 MiB
virtual window at `0xFFFFFFFFC0400000`, maps 64 KiB growth chunks from the
frame allocator on demand, and serves allocations from an address-ordered free
list using first-fit splitting and adjacent-block coalescing. Allocations are
16-byte aligned, zero-sized requests return `nullptr`, and newly mapped pages
are zeroed before use.

`heap::initialize()` runs a self-test covering alignment, growth forced by a
256 KiB allocation, content preservation across growth, and full coalescing
after free. A failure panics during boot. `heap::statistics()` reports mapped,
used, free, largest-free, and block counts; the shell `heap` command prints
them.

Each heap operation disables interrupts and restores the caller's flags. The
heap is single-CPU; locking for SMP is later-stage work.

## Console

The console keeps a cell buffer in kernel memory sized from the active
backend and renders each cell either to the legacy VGA text buffer at
`0xB8000` or to the linear framebuffer described by BootInfo. On BIOS, stage 2
queries VBE (`INT 10h` `4F00h`/`4F01h`/`4F02h`), selects the first supported
32-bit packed or direct-colour mode at 1024x768, 800x600, or 640x480, and
records the physical base, size, stride, and mask layout in `BootInfo`. UEFI
keeps using the Graphics Output Protocol. If no linear framebuffer is
available, the console falls back to the fixed 80x25 VGA text backend and
mirrors everything to COM1.

The framebuffer backend derives `columns()` and `rows()` from the dimensions
using the 10x16 glyph cell size (for example 80x37 at 800x600 and 102x48 at
1024x768) and clears the full framebuffer, so the shell TUI fills the screen
instead of leaving unused margins. Rendering uses an embedded 10x16 monospaced
bitmap font rasterized from Consolas Bold at 13 px, a software cursor, and
full redraws when scrolling. RGBX and BGRX pixels are supported; bitmask and
blt-only GOP modes fall back to serial output.

Stage 2 identity-maps the VBE framebuffer with 2 MiB pages and caching
disabled, and re-applies that mapping after it rebuilds the page tables for
long mode. `vmm::initialize()` then adds 4 KiB cache-disabled mappings in the
kernel-owned PML4 before switching `CR3`, so the console starts writing during
early boot and keeps working after the page tables are replaced. The AArch64
port uses a PL011 serial console with ANSI color escapes; the UEFI path adds
a GOP framebuffer used by the desktop, while the shell stays on serial.

## GUI

`GUI` (or `Gui`) is a shell meta-command that switches to the CooperOS
desktop drawn through the shared `gui.cpp` compositor on both architectures.
The top bar shows the desktop title, active theme, and handoff resolution;
the taskbar carries a Start menu (System, Files, Network, Controls, Devices,
Threads, Processes, Exit to CuShell), task buttons, and an uptime clock.
Windows are draggable, raisable, minimizable, maximizable, and closable.  The
System window reports display, pointer, loaded font, console, kernel, and
boot ABI; Files is a file manager that browses `/disk1` (click a folder to
enter it, `[UP] ..` to go up, files show their size, and long directories
page through `>> Next page`); Network shows device/IP/frame counters;
Controls switches between Midnight, Dawn, and Forest themes; Devices lists
block devices with mount state, CuDv driver packages, and the network link;
Threads lists kernel threads with state, stack size, current marker, and
paging; Processes lists CuEx processes with thread id, state, and exit code.
Icons come from `cudesktop.cukm` (`resource/*.cuic`) with built-in fallback
tiles.

- Mouse: the 8042 auxiliary port streams three-byte packets on IRQ12, and a
  USB HID mouse is polled through UHCI or xHCI. Boot mice send relative
  deltas; report-protocol devices (VMware's virtual mouse, QEMU `usb-tablet`)
  send absolute axes that are scaled to the framebuffer. All sources feed the
  same position and button state; the System window labels the active source
  (`PS/2 IRQ12`, `USB HID`, or `PS/2 + USB HID`). The GUI saves and restores
  the pixels under the 12x19 arrow.
- Windows: click to raise, drag the title bar to move (clamped below the top
  bar and above the taskbar), close with the red `[x]`, and restore from the
  taskbar button.
- Input: `Esc` (from the PS/2 keyboard or serial console) exits the desktop,
  clears the screen, and the shell repaints its TUI. Other keys are drained so
  they do not leak into the shell input line.

The desktop runs entirely on the framebuffer primitives: `pixel`,
`fill_rect`, `draw_rect`, `line`, and the shared 10x16 glyphs. Repaints are
throttled to every other 100 Hz tick while dragging, and pointer movement only
restores and redraws the small cursor rectangle.

## USB input

USB input has two host-controller backends behind the same HID mouse
interface: UHCI (USB 1.1) and xHCI (USB 3.0). `usb.cpp` tries UHCI first and,
when it finds no UHCI mouse, hands off to `xhci.cpp`. Both feed
`usb::poll_mouse()`, so the GUI sees PS/2 and USB input through one interface.

The UHCI path supports both relative boot mice and report-protocol devices
with absolute axes. In particular, VMware's virtual USB mouse presents HID
class 3 / protocol 0 with 16 button bits and 16-bit absolute X/Y; it is
decoded from its HID report descriptor and the GUI scales the axes to the
framebuffer. QEMU's `usb-tablet` uses the same absolute path.

In VMware the virtual machine must expose a USB controller and a virtual HID
mouse. The current BIOS/UEFI VMX files use `usb.present = "TRUE"` and the
`VMware Virtual USB Mouse`; the kernel enumerates it on UHCI and reports
`[ok] USB HID mouse`. Enabling only the xHCI controller while leaving the
mouse on an EHCI-only host controller does not provide a path (EHCI is not
implemented).

### UHCI (`src/module/AMD64/usb.cpp`)

It scans PCI for base class `0x0C`, subclass `0x03`, and programming interface
`0x00`, enables I/O and bus-master access, and uses BAR4 as the register block.

- Two frames come from the physical frame allocator: one 4 KiB frame list and
  one 4 KiB schedule page holding two queue heads, the setup/report/scratch
  buffers, and a pool of 48 transfer descriptors. All addresses are physical
  and identity-reachable.
- Frame-list entries alternate between the control and interrupt queue heads,
  so control transfers run at 500 Hz and the interrupt endpoint is polled at
  500 Hz without depending on the Vf bit.
- Control transfers build a SETUP TD, one DATA TD per endpoint packet, and a
  STATUS TD in the opposite direction. The 11-bit maximum-length field is
  encoded as `n - 1` (zero-length is `0x7FF`), IN data TDs set Short Packet
  Detect, and low-speed devices set the low-speed status bit. Completion
  polls the ACTIVE bit (bit 23) and checks the stall/babble/CRC/bitstuff error
  bits.
- Enumeration reads the first eight device-descriptor bytes at address 0,
  issues `SET_ADDRESS`, reads the full device descriptor, reads the
  configuration descriptor in two steps, and collects every HID class
  interface with an interrupt IN endpoint.
- For each candidate it fetches the HID report descriptor and parses the
  input items: button bits, X/Y bit offsets, signedness, relative/absolute
  mode, logical ranges, and any report ID. The first interface that declares
  X/Y axes is selected; the report length becomes the interrupt transfer
  length. If no descriptor parses, a protocol-2 interface falls back to the
  3-byte boot report and `SET_PROTOCOL(0)`.
- `SET_IDLE(0)` is then sent and one interrupt TD stays armed. Relative
  reports update `MouseReport::dx/dy`; absolute reports are normalized to
  0..32767 in `MouseReport::x/y` and scaled to the framebuffer by `mouse.cpp`.
- Report-protocol parsing covers VMware's virtual mouse (absolute, 16
  buttons) and QEMU's `usb-tablet`; boot mice in either protocol also work.

### xHCI (`src/module/AMD64/xhci.cpp`)

It scans for base class `0x0C`, subclass `0x03`, programming interface `0x30`,
and maps BAR0 (32- or 64-bit memory BAR) identity-style with caching disabled,
so the register block is reachable even when it sits above the 1 GiB identity
map.

- The controller is reset, `CONFIG.MaxSlotsEn` is set, and the DCBAA, command
  ring, event ring, ERST, input/device contexts, EP0 ring, and interrupt ring
  are allocated as 4 KiB frames (256 TRBs per ring, 64-byte aligned).
- Ports are reset with `PORTSC.PR`; the speed ID selects the initial EP0 max
  packet. Enumeration uses Enable Slot, Address Device, Evaluate Context when
  `bMaxPacketSize0` changes, and Configure Endpoint commands.
- Control transfers write Setup, Data, and Status TRBs with the control word in
  dword 3; the first TRB is published with an invalid cycle bit and flipped
  only after the whole TD is in the ring. The interrupt endpoint is a single
  Normal TRB with IOC and is re-armed after every completion. Its transfer
  length is the report size from the shared HID layout (or the boot 3-byte
  fallback), and completions are decoded by the same relative/absolute logic
  as UHCI.
- Event consumption tracks the consumer cycle and writes ERDP after each event.
  Transfer-event length is the residual byte count, so the actual report size
  is `requested - residual`. USB 2.0 devices on an xHCI USB2 port and USB 3.0
  devices on a SuperSpeed port both use the same path.

EHCI is not implemented. A machine whose only USB controller is EHCI and that
does not expose a UHCI or xHCI function keeps using PS/2 or shows no pointer.
Both controller backends share `include/AMD64/hid.hpp`, so boot/relative mice and
absolute report-protocol devices (VMware's virtual mouse, QEMU's `usb-tablet`)
work on either UHCI or xHCI.

## Storage and filesystem

`block::initialize()` probes the four IDE PIO channels and, via PCI BAR5, an
AHCI controller. Each device exposes 512-byte sector reads and writes. The boot
disk is recognized by the stage-1 boot string or by an MBR partition of type
`0xEF` (EFI System Partition); `data_device(index)` returns the Nth non-boot
device, and each valid FAT32 volume is mounted at `/disk<index+1>` (up to four
volumes). `format diskN` formats and mounts the Nth data disk; it refuses to
touch a boot device. The AArch64 port provides the
same block interface over virtio-mmio (legacy and modern transports), so the
FAT32, `File`, and shell layers are shared unchanged.

`fat32::format()` writes an MBR with one type-`0x0C` partition, the FAT32 boot
sector, FSInfo and its backup, both FAT copies, and a zeroed root cluster.
`fat32::mount()` loads the first FAT into the heap and validates the BPB. The
driver implements short 8.3 names plus VFAT long-name entries for ASCII paths,
with `~N` short-name generation, `.`/`..` entries, cluster-chain allocation and
freeing, and directory growth.

Because the whole FAT is held in the kernel heap, the formatter chooses the
smallest cluster size that keeps the FAT within an 8 MiB budget (an 8 GiB
volume gets 4 KiB clusters and an 8 MiB FAT; the 64 MiB test disk stays at
512-byte clusters). Volumes whose FAT would exceed the budget — larger than
roughly 64 GiB at the maximum 32 KiB cluster size, or foreign volumes with an
oversized FAT — are rejected with a reason instead of attempting an allocation
the 64 MiB heap cannot satisfy. A disk smaller than about 33 MiB is likewise
rejected because FAT32 requires at least 65,525 clusters.

`File` wraps a volume-neutral entry and provides `open`, `close`, `read`,
`write`, `seek`, `truncate`, `size`, `tell`, `kind`, and `name`. It is the
handle the user-mode loader and `cu.process` use. Rename is implemented in
the `fs` front end; directory-entry timestamps remain deferred.

Writes go straight to the block device and are durable when the call returns:
IDE PIO issues `FLUSH CACHE` at the end of every write, AHCI issues a
`FLUSH CACHE` command after its batched transfers, and both FAT copies are
updated whenever a FAT sector changes. `write_at` grows the cluster chain,
handles unaligned and multi-cluster writes with read-modify-write, and updates
the short directory entry's first-cluster and size fields. `truncate` updates
the directory entry before releasing clusters, and zeros the unused tail of the
final cluster so a later extend cannot expose truncated bytes. FSInfo free and
next-free counters are maintained as advisory state and re-derived from the FAT
at mount time.

Shell operations:

```text
format diskN    format the Nth data disk and mount /diskN
disks           list block devices and the mount state
ListDirectories [path]  list directories (default: current directory)
ListFiles [path]        list files with their full paths
FileSystemTree [path]   print a recursive directory tree
mkdir <path>    create a directory
rmdir <path>    remove an empty directory
mkfile <path>   create an empty file
rmfile <path>   remove a file
write <path> <text>   create or overwrite a file with text
append <path> <text>  append text to a file
cat <path>      print a file
disktest        run the read/write/truncate/extend self-test
```

Known limitations: long names are ASCII-only, directory-entry timestamps are
not written, the in-memory FAT caps readable/formattable volumes at roughly
64 GiB, and serial RX interrupts are not enabled yet, so the shell polls the
UART actively instead of halting.

## Interrupt behavior

There are 32 exception stubs and 16 IRQ stubs. Exceptions push a uniform
`cu::InterruptFrame`; hardware interrupts push an error-code placeholder first.
The dispatch path prints the vector name, error code, `CR2`, `RIP`, `CS`,
`RFLAGS`, and the general-purpose registers, then halts. `#DF` runs on IST1.

The timer and keyboard IRQs are enabled. Other PIC lines remain masked.

On AArch64, a 16-entry vector table saves `x0`–`x30` plus `ELR_EL1` and
`SPSR_EL1`; GICv2 interrupts are acknowledged and completed, the EL1 generic
timer is enabled at 100 Hz, and PSCI `SYSTEM_RESET` handles `reboot`.

## Shell

The shell reads both COM1 and the PS/2 keyboard. It supports line editing with
backspace, preserves shift/caps-lock behavior, and ignores extended keys.

Paths are built from whitespace-separated components, so `Mkdir . a` creates
`./a` and `Mkdir .. a` creates `../a`. Quote a component that contains spaces,
for example `Mkdir "/disk1/Hello Directory"`. `.` is the current directory,
`..` is its parent, and `...` is a writable in-memory cache file belonging to
that directory. The cache is not stored on FAT32, does not appear in
`ListFiles` or `FileSystemTree`, and disappears when the shell exits. Commands
that take more than one path (`Cp`,
`Mv`, `Write`, `Append`) consume one token per path, so quote names that
contain spaces there.

Canonical command names start with an uppercase letter; matching is
case-insensitive for legacy scripts.  Ten fixed shells (0..9) run command
queues; untargeted lines are pushed to a minimum-depth shell (push never
expands a queue, round-robin ties wrap `9 -> 0`).  See `docs/CUSHELL.md`.

```text
Help    show this command list
Info    boot information and kernel version
Mem     firmware memory map and allocator state
Vm      page tables, CR3, and kernel address translations
Heap    kernel heap usage and free-list statistics
Format  format diskN and mount it at /diskN
Disks   list block devices and mounted volumes
ListDirectories  list directories in a path
ListFiles        list files in a path with their full paths
FileSystemTree   print a recursive directory tree
ListTasks        list background tasks
ListConnects     list UDP connections
Mkdir   create a directory
Rmdir   remove an empty directory
MkFile  create an empty file
RmFile  remove a file
Write   create/overwrite a file: Write PATH TEXT
Append  append text to a file: Append PATH TEXT
Cat     print a file: Cat PATH
DiskTest run the hard-disk read/write self-test
Ticks   PIT ticks and elapsed wall time
Clear   clear the text console
Gui     open the VBE/GOP desktop; Esc returns to the shell
ReloadKernel [path]  warm-reload the kernel and refresh boot data
Reboot  reset the machine through the keyboard controller
Halt    stop the processor
Wait    drain all ten shell queues; Terminals / Ps lists them
```

## Kernel hot reload

`ReloadKernel [path]` replaces the running kernel image in place, without a
machine reset, and starts the new image at its normal entry point. With no
argument the AMD64 port reads the flat image from boot LBA 65 (the image that
booted the machine), falling back to the running image when the firmware path
has no kernel LBA; the AArch64 port always reloads the running Image from
memory, because QEMU supplies AArch64 kernels with `-kernel`. A
path may point at a flat image that is already stored in the mounted FAT32
volume. On AArch64 the loader understands both a Linux-style Image (it skips
the 64-byte header plus `text_offset` padding) and a raw flat payload.

The reload is staged entirely in memory before anything is overwritten:

1. The image is read into the kernel heap and size-checked (the flat AMD64
   image must start with the `CLI; CLD` entry bytes).
2. The boot record and its memory map are copied to stable low pages, and a
   minimal identity/higher-half page table plus the trampoline are built
   below 1 MiB (AMD64). AArch64 reserves contiguous frames for the
   trampoline and payload, outside the destination range.
3. The trampoline installs the reload page table, copies the image over the
   kernel at `0x100000` (AMD64) or `0x40100000` (AArch64), flushes caches, and
   jumps to the kernel entry.

The AMD64 handoff uses these low pages (all below 1 MiB and outside the
firmware map): `0x8000` `BootInfo` copy, `0x10000` memory map, `0x9000`–`0xB000`
reload page tables, `0xC000` trampoline, and `0x20000`–`0x98000` staged
image. Installing the reload page table before the copy is required: the
destination covers the old kernel's `.bss`, heap, and page tables, and a
translation re-walk during the copy would otherwise fault.

The new kernel therefore restarts from scratch and automatically refreshes
its kernel data: it reads the staged `cu::BootInfo` and memory map on AMD64,
or reparses the device tree on AArch64, then reinitializes the console, GDT/TSS
or vectors, frame allocator, page tables, heap, block devices, FAT32 mounts,
threads, and the shell. The post-reload banner reports the refreshed record
(for example `firmware map: 6 entries at 0x10000` instead of the firmware
address `0x6100`). Every intermediate live pointer from the old kernel is
discarded; only the staged boot data (the `BootInfo`/memory map on AMD64, or
the reserved device tree on AArch64) and the copied image survive the
handoff.

The UEFI loader embeds the kernel in its PE/COFF image and does not publish a
kernel LBA, so a no-argument reload falls back to the running image there. To
reload a different image on UEFI, use the path form and place the flat image
on the data volume. The shell acquires the filesystem lock while reading the
path, so the source file is stable while it is staged.

## Verification performed

- `python build.py --test` boots the raw BIOS image, the BIOS ISO, and a
  q35/AHCI disk configuration. Each run validates the banner, subsystem
  initialization, serial command handling, E820 output, page-table
  translations, heap statistics, FAT32 format/mount, long-name directory and
  file creation/listing/deletion, text writes and reads, and PIT tick output.
- The `disktest` command writes 8229 bytes of a deterministic pattern in
  deliberately unaligned chunks, unmounts and remounts to force every byte back
  from the device, verifies the content, truncates to 777 bytes and re-verifies
  across a second remount, seeks to offset 1000 and extends the file, then
  re-verifies the extension across a third remount before deleting it.
- `python build.py --test-uefi` boots both the UEFI ESP and the UEFI ISO under
  the bundled EDK2 firmware and exercises the same storage command sequence
  plus the UEFI loader's serial progress and GOP framebuffer reporting.
- The test harness waits for the TUI shell's ready marker and follows every
  command with the synchronous `Wait` meta command. Input is paced to the
  polled 115200-baud UART because the TUI redraws the input row after each
  keystroke and a 16-byte FIFO would otherwise drop command bytes.
- Every boot runs the page-table self-test before interrupts are enabled; a
  failed mapping, split, access, or teardown panics instead of continuing.
- Every boot runs the heap self-test; it verifies alignment, growth under a
  256 KiB allocation, content preservation across growth, and full coalescing
  after free. The `heap` command reports a single coalesced free block after
  initialization.
- The `vm` command reports `CR3`, the page-table frame count, and the live
  translations used by the kernel.
- QEMU monitor `sendkey` typed `help` through the PS/2 keyboard path.
- QEMU monitor `nmi` exercised the exception dispatcher; the kernel printed
  `vector 2: Non-maskable Interrupt`, the register frame, and halted safely.
- The `reboot` command reset the VM through the 8042 controller.
- A 2 GiB guest boot through the BIOS path confirmed that the frame allocator
  caps itself to the 1 GiB region covered by the stage-2 page tables.
- The UEFI loader booted with a 19-entry converted UEFI memory map; the kernel,
  page tables, heap, and shell all initialized without kernel-side UEFI code.
- The BIOS stages were also booted from a padded 2.88 MiB floppy image to
  confirm the `AH=08h` geometry query and signature-checked fallback work with
  a non-1.44 MiB geometry.
- The padded raw BIOS image and both ISOs were booted on q35/AHCI with 2 GiB
  RAM and a second disk present. The raw image is padded to 1.44 MiB because
  some SATA/AHCI firmware refuses very small disks.
- The A20 probe was corrected to read the low alias: the previous check read
  the high alias and always reported enabled, so the enable path could be
  skipped when firmware left A20 off.
- Port `0xE9` traces were captured for every path; all report `sig=ok`,
  `copy=ok`, and the kernel banner.
- The VGA text buffer constant was corrected from `u16` to `uptr`: `0xB8000`
  previously truncated to `0x8000`, so the kernel console wrote to low memory
  and the BIOS screen appeared hung even though the kernel was running.
- QEMU screendumps confirm the BIOS VBE and UEFI GOP framebuffer consoles
  both display the kernel banner and shell. The UEFI loader reports
  framebuffer `0x80000000`, 800x600 BGRX under the bundled EDK2 firmware.
- The BIOS path selects Bochs VBE mode `0x0144` (1024x768x32, direct colour,
  linear framebuffer at `0xFD000000`), shows the text console on the linear
  framebuffer, and renders the `Gui` desktop. Scripted QMP runs move the PS/2
  pointer, raise a window, drag it by the title bar, close the Controls
  window, restore it from the taskbar, and exit with Esc. The same desktop
  was exercised under EDK2 at 800x600.
- QEMU runs with `-usb -device usb-mouse` (UHCI) and with
  `-machine q35 -device qemu-xhci -device usb-mouse,bus=xhci.0` (xHCI) both
  report `[ok] USB HID mouse`; the GUI labels the pointer `PS/2 + USB HID`,
  and scripted interactions produced 29 HID reports through each controller's
  interrupt endpoint while the PS/2 path remained available.
- `usb-tablet` exercises the absolute report path on both controllers: QMP
  absolute events at `(0,0)`, `(16384,16384)`, and `(6000,24000)` of 32767
  placed the GUI cursor at `(1,2)`, `(512,385)`, and `(188,563)` on a
  1024x768 screen through UHCI and through xHCI. VMware's virtual USB mouse
  reports the same absolute HID layout (protocol 0, 16 buttons, 16-bit X/Y)
  and enumerates as `[ok] USB HID mouse` in a VMware virtual machine.
- A host-side inspection of the formatted data disk confirmed the MBR
  partition, FAT32 BPB, FAT entries, FSInfo signatures, and a `UEFI SATA`
  VFAT long-name entry whose checksum matches its generated `UEFISA~1` short
  name.
- Storage commands were exercised over IDE PIO, AHCI, BIOS, and UEFI. Format
  completes in roughly seven seconds over polled IDE PIO and faster over AHCI
  with batched sector commands.
- `llvm-readobj` confirms the kernel load segment has VMA
  `0xFFFFFFFF80100000`, LMA `0x00100000`, and a separate zero-fill `.bss`
  segment.
- `python build.py --arch aarch64 --test` boots the Image under QEMU virt with
  a virtio-blk data disk and exercises the same storage command sequence:
  device-tree memory map, MMU self-test, heap self-test, FAT32 format and
  mount, long-name files and directories, text writes and reads, `disktest`,
  and timer ticks.
- `llvm-readobj` confirms the AArch64 kernel text is linked at `0x40100000`,
  the vector table symbol is 2 KiB aligned, and the two `PT_LOAD` segments
  carry matching virtual and physical addresses. The generated Image carries
  the `ARM\x64` header, `text_offset` `0x80000`, and a `code0` branch to the
  entry.
- `python build.py --test-reload` boots the raw BIOS image, runs shell
  commands, issues `ReloadKernel`, and confirms a second kernel banner, a
  second shell, and a post-reload `mem` report. The refreshed boot record
  shows `entries at 0x10000` instead of the firmware's `0x6100`, proving the
  new kernel consumed the staged BootInfo and memory map rather than stale
  pointers.
- `python build.py --arch aarch64 --test-reload` performs the same check
  under QEMU virt; the reloaded kernel reparses the device tree and republishes
  the same usable/reserved map before the shell returns.
- A reload from a mounted volume was exercised on both targets by injecting
  `dist/AArch64/CuKernel.img` and the AMD64 flat image into a FAT32 data
  image with `tools/images/fat32_put.py` and issuing
  `ReloadKernel /disk1/CuKernel.img` / `ReloadKernel /disk1/CuKernel.bin`.
  The AArch64 path skipped the Linux Image header and copied only the payload;
  a raw `llvm-objcopy -O binary` payload without that header also reloaded
  successfully.
- The no-argument reload was exercised on the UEFI ESP. Its loader embeds the
  kernel and publishes no kernel LBA, so the read from LBA 65 failed the
  signature check and the reload fell back to the running image; the new
  kernel still reported the refreshed map at `0x10000`.
- Beta 1.2: `tests/dynamic/app.cuex` plus `libtest.cudl` booted from a FAT32
  data image and printed `argc=3`, `argv[0]=/disk1/app.cuex`,
  `argv[1]=alpha`, `argv[2]=beta`, and `dynamic: lib value=47`, then exited
  with code 47. This exercises PIE relocations, the dependency loader, import
  binding, and the argument stack in one run.
- Beta 1.2: `Gui` loaded `cudesktop.cukm` from the data volume, reported the
  icon pack, and a QEMU screendump showed the Courier 9x16 window text and the
  four `.cuic` icons (System, Files, Network, Controls).
- Beta 1.2: the kernel bundle grew to 21 images; `modules` reported 21 and
  `modtest` reported 20 passes, including `cu.driver` and the optional
  `cu.hello` probe.
- Beta 1.2: `drivers` scanned a `demo.cudv` package and printed its name,
  version, architecture, payload size, and description.
- `python tools/cufont/selftest.py` validates Courier.CuFt (4096 bytes,
  blank controls/space, glyph shapes, embedded copy match), the Courier 9x16
  metrics and two-plane merge, and canonical `.cufo` bytes.
- Beta 1.2 CuInstaller: `LoadModule CuInstaller` took over the console,
  listed the disks, formatted a 64 MiB target as CuFS, copied `/disk1`
  (`CuInstaller.cukm`, `AutoRun.cush`, `system/readme.txt`, `settings.cfg`,
  `users.tab`), wrote `system/install.log`, and returned to the shell.  A
  second boot of the target volume listed the copied tree and printed
  `hello from installer source`.

## Debugging boot

The AMD64 boot paths write compact traces to QEMU's debug console (I/O port
`0xE9`). The BIOS trace is mirrored to COM1 as well, and the UEFI loader
already prints to COM1. The test targets add `-debugcon file:...` and leave
logs in `build/`:

```text
build/debug-bios-raw.log
build/debug-bios-iso.log
build/debug-uefi-esp.log
build/debug-uefi-iso.log
```

Example BIOS traces:

```text
1S2 drive=0x80
S2 e820=0x0006
S2 load ext sig=ok OK
S2 copy=ok
S2 jump
```

```text
1S2 drive=0x00
S2 e820=0x0006
S2 load chs geo 12/02
sig=ok OK
S2 copy=ok
S2 jump
```

`geo 12/02` is hexadecimal: 18 sectors per track, 2 heads. Stage 2 verifies the
first eight kernel bytes before and after the copy, so `sig=bad` or a missing
`copy=ok` identifies a bad read or an A20/copy failure.

The BIOS stage also leaves VGA markers that survive a hang and are cleared when
the kernel console initializes:

```text
row 4: a = building tables, b = tables built, c = paging enabled,
       d = protected mode
row 5: L = long mode, C = copy verified, J = about to jump,
       X = copy verification failed
```

For manual QEMU runs, add the sink yourself:

```sh
tools/vendor/QEMU/qemu-system-x86_64.exe ... \
  -debugcon file:build/debug.log -serial stdio
```

The AArch64 target has no port-I/O debug console; the PL011 serial port is
its only trace path, and `-serial stdio` captures it.

VMware can attach a serial port to a file; the BIOS trace is mirrored to COM1,
and the UEFI loader prints there, so this captures the same progress and
failure messages without needing port `0xE9`. The BIOS VGA markers remain
visible in a screenshot even when serial output is not configured.

## Binary formats

The CuEx, CuDL, CuSL, and CuKM formats are specified in
[`docs/formats/SPEC.md`](docs/formats/SPEC.md). They share one fixed
CuPack container: a 256-byte header, a sorted table of contents, a UTF-8
string table, and named members such as `import.tab`, `binary/binary.tab`,
and `resource/resource.tab`. The earlier MXA-based container draft is kept
in `docs/formats/MXA-DRAFT.md` as a transport reference.

The first host tool for the MXA profile lives in
[`tools/linker`](tools/linker/README.md). It links ELF64 `ET_REL`
objects into an MXA-packaged **CuEx** whose segments are members named
`seg/<n>`, alongside `root/magic`, `root/manifest`, and `root/strings`. It
supports static non-PIE linking and a limited PIE mode, reopens and validates
its own output with `MxaReader`, and can also unfold the member tree:

```sh
python tools/linker/culinker.py obj/ -o CuEx/app.cuex --entry _start
```

CuEx and CuDL are implemented at the writer/linker level and by the
kernel-side reader/loader. `tools/binarycast` converts ELF/PE/ar inputs to
CuEx, CuDL and CuSL, and `tools/cutool` / `tools/popack` write CuKM/CuMB and
PoEx/PoDL. PIE images, relocations, imports, exports, and dependencies are
loaded and bound; PE IAT slots carry `ABS64` relocations for binding.

`tools/images/fat32_put.py` creates a FAT32 data image (using the same MBR/FAT
layout as `fat32::format`) and injects CuEx files into it. Each attached data
image is mounted at `/disk1`, `/disk2`, … in probe order:

```sh
python tools/images/fat32_put.py --format build/data.img tests/cuex/Cpp/build/main.cuex
```

VMware does not accept a bare `.img`; wrap it as a VMDK and attach
`build/data.vmdk` instead:

```sh
python tools/images/make_vmdk.py build/data.img
```

Boot with `build/data.img` (or its VMDK) as a data disk and run the image.
With several data disks, use the mount the kernel printed at boot, for example
`run /disk2/main.cuex`:

```text
cukernel> run /disk1/main.cuex
run: entering ring 3
hello from a CuEx C++ program
run: program exited with code 91
```

The loader maps PIE executables at 1 TiB, CuDL libraries at 1 TiB + 4 GiB,
and the initial stack with `argc`/`argv` at 2 TiB. It applies relocations
after every dependency is mapped, resolves imports across loaded images, and
implements the native file/console syscall table described in
`sdk/include/cu/syscall.h`. NX is disabled until the inherited kernel page
tables are audited for bit 63; the loader still never creates a W+X segment.
The kernel-side MXA reader checks container bounds, offsets, and raw block
lengths, but it does not verify the SHA-256 digests yet. See
[`tools/linker/README.md`](tools/linker/README.md) for the host side, the
static example under `tests/cuex/Cpp/`, and the PIE + CuDL example under
`tests/dynamic/`.

## Next stage

1. Turn the current loader into an address-space object: arbitrary user bases,
   demand-mapped user pages, a full `envp`/aux vector, and teardown after a
   user fault.
2. Enable NX after auditing the inherited page tables; add GOT-based PIC
   relocations and a lazy PLT.
3. Add kernel threads and a preemptive scheduler; then user-level processes and
   threads.
4. Add APIC/IOAPIC, SMP startup, per-CPU state, and locking; then multicore
   scheduling.
5. Add serial RX interrupts (removing the shell's active polling), FAT32
   writes/rename/timestamps, and persistent filesystem image tooling.
6. Grow the AArch64 port: a framebuffer text console, pointer/input devices,
   ACPI, GICv3 and interrupt-driven virtio, SMP startup, and the same
   user-mode stages as
   AMD64.

## Originality

All CuKernel source in this repository was written for this project. The code
uses architectural interfaces (BIOS `INT 13h`, `INT 15h/E820`, UEFI boot
services and GOP, El Torito, x86-64 paging, IDT/GDT/TSS, 8259 PIC, 8254 PIT,
PS/2, 16550 UART) and standard ABI/layout definitions. It does not incorporate
code from another kernel or bootloader. The framebuffer console font bitmaps
were rasterized from Consolas Bold for this project; they can be replaced with
any 10x16 bitmap font if a different license is preferred.
