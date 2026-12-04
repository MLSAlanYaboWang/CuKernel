# UEFI boot path

`loader.cpp` is a freestanding PE/COFF UEFI application. It reproduces the
BIOS stage-2 contract so the kernel remains loader-neutral:

1. Allocate page tables and a BootInfo block below 1 GiB.
2. Query the Graphics Output Protocol for the linear framebuffer address,
   size, dimensions, stride, and RGBX/BGRX format.
3. Read the firmware memory map and call `ExitBootServices`.
4. Translate the UEFI memory descriptors into the kernel's E820-style
   `cu::MemoryMapEntry` records, splitting and marking loader-owned pages
   reserved.
5. Copy the embedded flat kernel image to physical `0x00100000`.
6. Build 1 GiB identity leaves for the first 512 GiB and a 1 GiB higher-half
   window at `0xFFFFFFFF80000000`.
7. Enter `0xFFFFFFFF80100000` with `RDI` pointing at the same version-2
   `cu::BootInfo` used by the BIOS path. The record carries the optional
   framebuffer fields, which the kernel's console uses instead of VGA text.

The kernel is embedded in the application as a read-only blob and the PE image
is linked with base zero. No kernel source is firmware-specific; the loader
only supplies a framebuffer description in BootInfo. `entry.asm` performs the
CR3 switch and final jump.

The build emits `binary/UEFI/BOOTX64.EFI`, a partitioned FAT16 ESP at
`binary/UEFI/CuKernel-esp.img` for direct disk boot, and an El Torito ISO at
`binary/ISO/UEFI/CuKernel.iso`. The ISO's boot image is a superfloppy FAT16
filesystem (no MBR) with `/EFI/BOOT/BOOTX64.EFI`; the same path is present in
the ISO9660 directory tree.
