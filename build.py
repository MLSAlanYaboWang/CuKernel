#!/usr/bin/env python3
"""CuKernel build driver.

The build is deliberately self-contained: no host C library, no C++ runtime,
and no generated dependencies. It links a higher-half ELF, converts the loaded
image to a flat binary, assembles the two-stage BIOS disk image, builds the
UEFI PE/COFF loader with the kernel embedded in it, and writes El Torito ISO
images for both firmware paths.
"""

from __future__ import annotations

import argparse
import os
import shutil
import struct
import subprocess
import sys
import threading
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent
HEAD = ROOT / "include"
MODULE = ROOT / "src" / "module"
COMMON_MODULE = MODULE
AMD64_MODULE = MODULE / "AMD64"
AARCH64_MODULE = MODULE / "AArch64"
BOOT = ROOT / "src" / "boot"
BIOS_BOOT = BOOT / "BIOS"
UEFI_BOOT = BOOT / "UEFI"
AARCH64_BOOT = BOOT / "AArch64"
BUILD = ROOT / "build"
OBJ = BUILD / "obj"
BOOT_OUT = BUILD / "boot"
DIST = ROOT / "dist"
BINARY = DIST / "BIOS"
IMAGE = BINARY / "CuKernel.img"
ELF = BINARY / "CuKernel.elf"
MAP = BINARY / "CuKernel.map"
UEFI_BUILD = BUILD / "uefi"
UEFI_BINARY = DIST / "UEFI"
UEFI_APP = UEFI_BINARY / "BOOTX64.EFI"
UEFI_AARCH64_BUILD = BUILD / "uefi-aarch64"
UEFI_AARCH64_APP = UEFI_BINARY / "BOOTAA64.EFI"
AARCH64_ESP = UEFI_AARCH64_BUILD / "esp.img"
AARCH64_ESP_SUPER = UEFI_AARCH64_BUILD / "esp-eltorito.img"
ISO_UEFI_AARCH64 = DIST / "ISO" / "UEFI" / "CuKernel-aarch64.iso"
ESP_IMAGE = UEFI_BUILD / "esp.img"
ESP_SUPER_IMAGE = UEFI_BUILD / "esp-eltorito.img"
ESP_COPY = UEFI_BINARY / "CuKernel-esp.img"
ISO_BIOS = DIST / "ISO" / "BIOS" / "CuKernel.iso"
ISO_UEFI = DIST / "ISO" / "UEFI" / "CuKernel.iso"
DATA_IMAGE = BUILD / "data.img"
DATA_IMAGE_BYTES = 64 * 1024 * 1024

SDK = ROOT / "sdk"
CUTOOL = ROOT / "tools" / "cutool" / "cutool.py"
MODULES_OUT = BUILD / "modules"
MODULE_BUNDLE = BUILD / "module_bundle.bin"
MODULE_BUNDLE_ASM = BUILD / "module_bundle.asm"

AARCH64_BINARY = DIST / "AArch64"
AARCH64_ELF = AARCH64_BINARY / "CuKernel.elf"
AARCH64_MAP = AARCH64_BINARY / "CuKernel.map"
AARCH64_IMAGE = AARCH64_BINARY / "CuKernel.img"
AARCH64_TEXT_OFFSET = 0x80000

COMMON_SOURCES = (
    "lib.cpp",
    "memory.cpp",
    "fat32.cpp",
    "cufs.cpp",
    "fs.cpp",
    "file.cpp",
    "fileio.cpp",
    "setting.cpp",
    "cuformat.cpp",
    "thread.cpp",
    "process.cpp",
    "snapshot.cpp",
    "module_api.cpp",
    "net.cpp",
    "shell.cpp",
    "common/sha256.cpp",
    "common/cupack.cpp",
    "common/bundle.cpp",
    "common/poformat.cpp",
    "cufont.cpp",
    "cufont_ttf.cpp",
    "gui.cpp",
    "cuic.cpp",
    "driver.cpp",
)
AMD64_SOURCES = (
    "heap_shim.cpp",
    "module_loader.cpp",
    "block.cpp",
    "console.cpp",
    "framebuffer.cpp",
    "gdt.cpp",
    "gui_platform.cpp",
    "idt.cpp",
    "interrupts.cpp",
    "kernel.cpp",
    "keyboard.cpp",
    "mouse.cpp",
    "net_platform.cpp",
    "panic.cpp",
    "pic.cpp",
    "pit.cpp",
    "reload.cpp",
    "serial.cpp",
    "thread_arch.cpp",
    "timer.cpp",
    "usb.cpp",
    "user.cpp",
    "vmm.cpp",
    "xhci.cpp",
)
AMD64_ASM_SOURCES = (
    "cpu.asm",
    "descriptors.asm",
    "entry.asm",
    "interrupts.asm",
    "io.asm",
    "reload.asm",
    "thread.asm",
    "user.asm",
)
AARCH64_SOURCES = (
    "block.cpp",
    "boot.cpp",
    "console.cpp",
    "dtb.cpp",
    "framebuffer.cpp",
    "gic.cpp",
    "gui_platform.cpp",
    "heap.cpp",
    "kernel.cpp",
    "keyboard.cpp",
    "module_loader.cpp",
    "net_platform.cpp",
    "panic.cpp",
    "reload.cpp",
    "serial.cpp",
    "thread_arch.cpp",
    "timer.cpp",
    "user.cpp",
    "vmm.cpp",
)
AARCH64_ASM_SOURCES = (
    "cpu.S",
    "entry.S",
    "reload.S",
    "thread.S",
    "user.S",
    "vectors.S",
)

STAGE2_SECTORS = 64
KERNEL_LBA = 1 + STAGE2_SECTORS
MAX_STAGE2_BYTES = STAGE2_SECTORS * 512
# VBE scratch blocks and the framebuffer page directory live at 0xE000.. in
# the zero-filled tail of the stage-2 slot, so resident code must stop before
# 0xE000 (0x6000 bytes from the 0x8000 load address).
MAX_STAGE2_RESIDENT_BYTES = 0x6000
MAX_KERNEL_BYTES = 480 * 1024
MIN_DISK_BYTES = 1474560

UEFI_AARCH64_CPPFLAGS = [
    "--target=aarch64-unknown-windows",
    "-std=c++20",
    "-O2",
    "-ffreestanding",
    "-nostdinc++",
    "-fno-exceptions",
    "-fno-rtti",
    "-fno-threadsafe-statics",
    "-fno-stack-protector",
    "-fno-builtin",
    "-fno-asynchronous-unwind-tables",
    "-fno-unwind-tables",
    "-mgeneral-regs-only",
    "-mno-outline-atomics",
    "-Wall",
    "-Wextra",
    "-Wpedantic",
    "-Werror",
    "-D__CUKERNEL_UEFI__",
]

UEFI_CPPFLAGS = [
    "--target=x86_64-unknown-windows",
    "-std=c++20",
    "-O2",
    "-ffreestanding",
    "-nostdinc++",
    "-fno-exceptions",
    "-fno-rtti",
    "-fno-threadsafe-statics",
    "-fno-stack-protector",
    "-fno-builtin",
    "-fno-asynchronous-unwind-tables",
    "-fno-unwind-tables",
    "-mno-red-zone",
    "-Wall",
    "-Wextra",
    "-Wpedantic",
    "-Werror",
    "-D__CUKERNEL_UEFI__",
]


AMD64_CPPFLAGS = [
    "--target=x86_64-unknown-none-elf",
    "-std=c++20",
    "-O2",
    "-ffreestanding",
    "-nostdinc++",
    "-fno-exceptions",
    "-fno-rtti",
    "-fno-threadsafe-statics",
    "-fno-use-cxa-atexit",
    "-fno-stack-protector",
    "-fno-pic",
    "-fno-pie",
    "-fno-builtin",
    "-fno-asynchronous-unwind-tables",
    "-fno-unwind-tables",
    "-mno-red-zone",
    "-mcmodel=kernel",
    "-mgeneral-regs-only",
    "-mno-mmx",
    "-mno-sse",
    "-mno-sse2",
    "-mno-avx",
    "-mno-avx2",
    "-mno-80387",
    "-Wall",
    "-Wextra",
    "-Wpedantic",
    "-Werror",
    "-I",
    str(HEAD),
    "-I",
    str(HEAD / "AMD64"),
    "-I",
    str(SDK / "include"),
    "-D__CUKERNEL__",
]

AARCH64_CPPFLAGS = [
    "--target=aarch64-unknown-none-elf",
    "-std=c++20",
    "-O2",
    "-ffreestanding",
    "-nostdinc++",
    "-fno-exceptions",
    "-fno-rtti",
    "-fno-threadsafe-statics",
    "-fno-use-cxa-atexit",
    "-fno-stack-protector",
    "-fno-pic",
    "-fno-pie",
    "-fno-builtin",
    "-fno-asynchronous-unwind-tables",
    "-fno-unwind-tables",
    "-mgeneral-regs-only",
    "-mno-outline-atomics",
    "-Wall",
    "-Wextra",
    "-Wpedantic",
    "-Werror",
    "-I",
    str(HEAD),
    "-I",
    str(HEAD / "AArch64"),
    "-I",
    str(SDK / "include"),
    "-D__CUKERNEL__",
    "-D__CUKERNEL_AARCH64__",
]


def log(message: str) -> None:
    print(f"[build] {message}")


def run(arguments: list[str]) -> None:
    print("  " + " ".join(arguments))
    subprocess.run(arguments, check=True)


def locate(env_name: str, executable: str, candidates: list[Path]) -> Path:
    override = os.environ.get(env_name)
    if override:
        path = Path(override)
        if path.exists():
            return path
        raise SystemExit(f"{env_name} points at a missing file: {path}")

    for candidate in candidates:
        if candidate.exists():
            return candidate

    found = shutil.which(executable)
    if found:
        return Path(found)

    raise SystemExit(
        f"required tool not found: {executable}\n"
        f"install it under tools/vendor or put it on PATH, or set {env_name}"
    )


def tools() -> dict[str, Path]:
    return {
        "cxx": locate("CXX", "clang++", [Path(r"F:\LLVM\bin\clang++.exe")]),
        "nasm": locate(
            "NASM",
            "nasm",
            [
                ROOT / "tools" / "vendor" / "NASM" / "nasm.exe",
                Path(r"F:\Program Files\nasm\nasm.exe"),
            ],
        ),
        "ld": locate("LD", "ld.lld", [Path(r"F:\LLVM\bin\ld.lld.exe")]),
        "lld_link": locate(
            "LLD_LINK", "lld-link", [Path(r"F:\LLVM\bin\lld-link.exe")]
        ),
        "objcopy": locate(
            "OBJCOPY", "llvm-objcopy", [Path(r"F:\LLVM\bin\llvm-objcopy.exe")]
        ),
    }


def find_qemu() -> Path | None:
    override = os.environ.get("QEMU")
    if override:
        path = Path(override)
        return path if path.exists() else None

    candidates = [
        ROOT / "tools" / "vendor" / "QEMU" / "qemu-system-x86_64.exe",
        ROOT / "tools" / "vendor" / "qemu" / "qemu-system-x86_64.exe",
        ROOT / "tools" / "vendor" / "QEMU" / "qemu-system-x86_64w.exe",
    ]
    for candidate in candidates:
        if candidate.exists():
            return candidate

    found = shutil.which("qemu-system-x86_64")
    if found:
        return Path(found)
    return None


def find_qemu_aarch64() -> Path | None:
    override = os.environ.get("QEMU_AARCH64")
    if override:
        path = Path(override)
        return path if path.exists() else None

    candidates = [
        ROOT / "tools" / "vendor" / "QEMU" / "qemu-aarch64" / "qemu-system-aarch64.exe",
        ROOT / "tools" / "vendor" / "QEMU" / "qemu-system-aarch64.exe",
        ROOT / "tools" / "vendor" / "qemu-aarch64" / "qemu-system-aarch64.exe",
        Path(r"C:\Program Files\qemu\qemu-system-aarch64.exe"),
        Path(r"C:\Program Files (x86)\qemu\qemu-system-aarch64.exe"),
    ]
    for candidate in candidates:
        if candidate.exists():
            return candidate

    found = shutil.which("qemu-system-aarch64")
    if found:
        return Path(found)
    return None


def prepare_data_disk() -> None:
    DATA_IMAGE.parent.mkdir(parents=True, exist_ok=True)
    try:
        with open(DATA_IMAGE, "wb") as handle:
            handle.truncate(DATA_IMAGE_BYTES)
    except PermissionError:
        # A running QEMU instance holds the volume open. Keep the existing
        # image instead of failing the whole build.
        if not DATA_IMAGE.exists():
            raise


def prepare_directories(architecture: str) -> None:
    if BUILD.exists():
        for entry in BUILD.iterdir():
            if entry.name == DATA_IMAGE.name or entry.name.startswith("obj-"):
                continue
            if entry.is_dir():
                shutil.rmtree(entry)
            else:
                entry.unlink()
    OBJ.mkdir(parents=True, exist_ok=True)
    BOOT_OUT.mkdir(parents=True, exist_ok=True)
    if architecture == "amd64":
        BINARY.mkdir(parents=True, exist_ok=True)
        UEFI_BUILD.mkdir(parents=True, exist_ok=True)
        UEFI_BINARY.mkdir(parents=True, exist_ok=True)
        ISO_BIOS.parent.mkdir(parents=True, exist_ok=True)
        ISO_UEFI.parent.mkdir(parents=True, exist_ok=True)
    else:
        AARCH64_BINARY.mkdir(parents=True, exist_ok=True)
    prepare_data_disk()


def build_module_bundle(modules_path: Path, architecture: str = "amd64") -> Path:
    """Build the standard modules and pack them into the embedded CuMB."""
    module_build = modules_path / "tools" / "build.py"
    if not module_build.exists():
        raise SystemExit(f"module build driver not found: {module_build}")
    log(f"building standard modules from {modules_path}")
    run([
        sys.executable,
        str(module_build),
        "--kernel", str(ROOT),
        "--out", str(MODULES_OUT),
        "--arch", architecture,
        "--cutool", str(CUTOOL),
    ])
    manifest = MODULES_OUT / "bundle.json"
    if not manifest.exists():
        raise SystemExit(f"module bundle manifest not found: {manifest}")
    run([
        sys.executable,
        str(CUTOOL),
        "bundle",
        "--manifest", str(manifest),
        "-o", str(MODULE_BUNDLE),
    ])
    return MODULE_BUNDLE


def assemble_bundle(tool_paths: dict[str, Path], architecture: str) -> Path:
    """Embed the CuMB blob into a read-only ELF section."""
    bundle_text = str(MODULE_BUNDLE).replace("\\", "/")
    if architecture == "aarch64":
        source = BUILD / "module_bundle.S"
        source.write_text(
            '    .section .rodata.module_bundle,"a"' + chr(10) +
            "    .global cu_module_bundle_start" + chr(10) +
            "    .global cu_module_bundle_end" + chr(10) +
            "cu_module_bundle_start:" + chr(10) +
            f'    .incbin "{bundle_text}"' + chr(10) +
            "cu_module_bundle_end:" + chr(10),
            encoding="utf-8",
        )
        target = OBJ / "module_bundle.S.o"
        log("CC module_bundle.S")
        run([str(tool_paths["cxx"]), *AARCH64_CPPFLAGS, "-c", str(source),
             "-o", str(target)])
        return target
    MODULE_BUNDLE_ASM.write_text(
        "BITS 64" + chr(10) +
        "section .rodata.module_bundle align=16" + chr(10) +
        "global cu_module_bundle_start" + chr(10) +
        "global cu_module_bundle_end" + chr(10) +
        "cu_module_bundle_start:" + chr(10) +
        f'incbin "{bundle_text}"' + chr(10) +
        "cu_module_bundle_end:" + chr(10),
        encoding="utf-8",
    )
    target = OBJ / "module_bundle.asm.o"
    log("ASM module_bundle.asm")
    run([str(tool_paths["nasm"]), "-f", "elf64", "-Ox", str(MODULE_BUNDLE_ASM),
         "-o", str(target)])
    return target

def compile_sources(
    cxx: Path,
    directory: Path,
    names: tuple[str, ...],
    flags: list[str],
    prefix: str,
) -> list[Path]:
    objects: list[Path] = []
    for name in names:
        source = directory / name
        target = OBJ / f"{prefix}{source.stem}.cpp.o"
        log(f"C++ {prefix}{source.name}")
        run([str(cxx), *flags, "-c", str(source), "-o", str(target)])
        objects.append(target)
    return objects


def compile_kernel(cxx: Path, architecture: str) -> list[Path]:
    if architecture == "amd64":
        flags = AMD64_CPPFLAGS
        arch_directory = AMD64_MODULE
        arch_sources = AMD64_SOURCES
    else:
        flags = AARCH64_CPPFLAGS
        arch_directory = AARCH64_MODULE
        arch_sources = AARCH64_SOURCES

    common = compile_sources(cxx, COMMON_MODULE, COMMON_SOURCES, flags, "common-")
    architecture_objects = compile_sources(
        cxx, arch_directory, arch_sources, flags, f"{architecture}-"
    )
    return common + architecture_objects


def assemble_module(nasm: Path, cxx: Path, architecture: str) -> list[Path]:
    objects: list[Path] = []
    if architecture == "amd64":
        for name in AMD64_ASM_SOURCES:
            source = AMD64_MODULE / name
            target = OBJ / f"amd64-{source.stem}.asm.o"
            log(f"ASM {source.name}")
            run([str(nasm), "-f", "elf64", "-Ox", str(source), "-o", str(target)])
            objects.append(target)
        return objects

    for name in AARCH64_ASM_SOURCES:
        source = AARCH64_MODULE / name
        target = OBJ / f"aarch64-{source.stem}.S.o"
        log(f"ASM {source.name}")
        run([str(cxx), *AARCH64_CPPFLAGS, "-c", str(source), "-o", str(target)])
        objects.append(target)
    return objects


def link_kernel(ld: Path, objects: list[Path], architecture: str) -> None:
    if architecture == "amd64":
        log("linking higher-half kernel")
        arguments = [
            str(ld),
            "-m",
            "elf_x86_64",
            "-T",
            str(BOOT / "linker.ld"),
            "-o",
            str(ELF),
            "--Map=" + str(MAP),
            "--build-id=none",
            "-nostdlib",
            "-static",
            "-z",
            "max-page-size=0x1000",
            *[str(obj) for obj in objects],
        ]
    else:
        log("linking AArch64 kernel")
        arguments = [
            str(ld),
            "-m",
            "aarch64elf",
            "-T",
            str(AARCH64_BOOT / "linker.ld"),
            "-o",
            str(AARCH64_ELF),
            "--Map=" + str(AARCH64_MAP),
            "--build-id=none",
            "-nostdlib",
            "-static",
            "-z",
            "max-page-size=0x1000",
            *[str(obj) for obj in objects],
        ]
    run(arguments)


def flatten_kernel(objcopy: Path) -> bytes:
    flat = BUILD / "CuKernel.bin"
    log("flattening loadable image")
    run([str(objcopy), "-O", "binary", str(ELF), str(flat)])
    data = flat.read_bytes()
    if not data:
        raise SystemExit("kernel image is empty")
    if len(data) > MAX_KERNEL_BYTES:
        raise SystemExit(
            f"kernel image is {len(data)} bytes; stage-2 staging limit is "
            f"{MAX_KERNEL_BYTES} bytes"
        )
    return data


def assemble_boot(nasm: Path, kernel: bytes) -> tuple[bytes, bytes]:
    sectors = (len(kernel) + 511) // 512
    if len(kernel) < 8:
        raise SystemExit("kernel image is too small to carry a signature")
    signature_low = int.from_bytes(kernel[0:4], "little")
    signature_high = int.from_bytes(kernel[4:8], "little")

    stage2 = BOOT_OUT / "stage2.bin"
    stage1 = BOOT_OUT / "stage1.bin"

    log(f"assembling stage 2 ({sectors} kernel sectors)")
    run(
        [
            str(nasm),
            "-f",
            "bin",
            f"-DKERNEL_SECTORS={sectors}",
            f"-DKERNEL_IMAGE_SIZE={len(kernel)}",
            f"-DKERNEL_SIGNATURE_LOW={signature_low:#x}",
            f"-DKERNEL_SIGNATURE_HIGH={signature_high:#x}",
            "-o",
            str(stage2),
            str(BIOS_BOOT / "stage2.asm"),
        ]
    )

    log("assembling stage 1")
    run(
        [
            str(nasm),
            "-f",
            "bin",
            "-o",
            str(stage1),
            str(BIOS_BOOT / "stage1.asm"),
        ]
    )

    stage1_data = stage1.read_bytes()
    stage2_data = stage2.read_bytes()

    if len(stage1_data) != 512:
        raise SystemExit(f"stage 1 is {len(stage1_data)} bytes, expected 512")
    if stage1_data[510:512] != b"\x55\xAA":
        raise SystemExit("stage 1 is missing the BIOS boot signature")
    if len(stage2_data) > MAX_STAGE2_BYTES:
        raise SystemExit(
            f"stage 2 is {len(stage2_data)} bytes; fixed slot is "
            f"{MAX_STAGE2_BYTES} bytes"
        )
    if len(stage2_data) > MAX_STAGE2_RESIDENT_BYTES:
        raise SystemExit(
            f"stage 2 is {len(stage2_data)} bytes; VBE scratch starts at "
            f"0xE000, so resident code must stay under "
            f"{MAX_STAGE2_RESIDENT_BYTES} bytes"
        )

    return stage1_data, stage2_data


def write_disk_image(stage1: bytes, stage2: bytes, kernel: bytes) -> None:
    log("writing BIOS disk image")
    pad_kernel = (-len(kernel)) % 512
    image = bytearray()
    image.extend(stage1)
    image.extend(stage2)
    image.extend(b"\x00" * (MAX_STAGE2_BYTES - len(stage2)))
    image.extend(kernel)
    image.extend(b"\x00" * pad_kernel)
    # Some firmware refuses to boot very small disks from SATA/AHCI. Pad to a
    # normal 1.44 MiB medium; the boot contract at LBA 0..65 is unchanged.
    if len(image) < MIN_DISK_BYTES:
        image.extend(b"\x00" * (MIN_DISK_BYTES - len(image)))
    IMAGE.write_bytes(image)

    print()
    print(f"  image       : {IMAGE}")
    print(f"  size        : {len(image)} bytes")
    print(f"  kernel      : {len(kernel)} bytes")
    print(f"  kernel LBA  : {KERNEL_LBA}")
    print(f"  stage 2     : {len(stage2)} / {MAX_STAGE2_BYTES} bytes")
    print(f"  ELF symbols : {ELF}")
    print()


def build_uefi_fat_image(
    efi_bytes: bytes, path: Path, partitioned: bool = True,
    efi_name: str = "BOOTX64.EFI",
) -> None:
    """Write a FAT16 EFI System Partition containing one boot application.

    The partitioned form is used for direct disk boot. El Torito EFI images
    conventionally start with the FAT boot sector at offset zero, so the ISO
    uses the superfloppy form.
    """
    sector = 512
    total_sectors = 8192
    volume_start = 2048 if partitioned else 0
    volume_sectors = total_sectors - volume_start
    sectors_per_cluster = 1
    reserved_sectors = 1
    fat_count = 2
    root_entries = 512
    root_sectors = (root_entries * 32 + sector - 1) // sector

    fat_sectors = 1
    while True:
        data_sectors = (
            volume_sectors
            - reserved_sectors
            - fat_count * fat_sectors
            - root_sectors
        )
        cluster_count = data_sectors // sectors_per_cluster
        needed = ((cluster_count + 2) * 2 + sector - 1) // sector
        if needed <= fat_sectors:
            break
        fat_sectors = needed

    data_sectors = (
        volume_sectors
        - reserved_sectors
        - fat_count * fat_sectors
        - root_sectors
    )
    cluster_count = data_sectors // sectors_per_cluster
    if cluster_count < 4085 or cluster_count >= 65525:
        raise SystemExit(f"ESP image has {cluster_count} clusters; FAT16 needs 4085-65524")
    bytes_per_cluster = sectors_per_cluster * sector

    fat = [0] * (cluster_count + 2)
    fat[0] = 0xFFF8
    fat[1] = 0xFFFF
    next_cluster = 2

    def allocate(data_length: int) -> int:
        nonlocal next_cluster
        count = max(1, (data_length + bytes_per_cluster - 1) // bytes_per_cluster)
        first = next_cluster
        for index in range(count):
            fat[first + index] = (
                first + index + 1 if index + 1 < count else 0xFFFF
            )
        next_cluster += count
        if next_cluster > cluster_count + 2:
            raise SystemExit("UEFI application does not fit in the ESP image")
        return first

    file_cluster = allocate(len(efi_bytes))
    efi_directory_cluster = allocate(bytes_per_cluster)
    boot_directory_cluster = allocate(bytes_per_cluster)

    def directory_entry(
        name: str, attribute: int, cluster: int, size: int
    ) -> bytes:
        entry = bytearray(32)
        if name == ".":
            raw_name = b"." + b" " * 10
        elif name == "..":
            raw_name = b".." + b" " * 9
        else:
            base, extension = name.split(".", 1) if "." in name else (name, "")
            raw_name = (
                base.upper().ljust(8)[:8] + extension.upper().ljust(3)[:3]
            ).encode("ascii")
        entry[0:11] = raw_name
        entry[11] = attribute
        struct.pack_into("<H", entry, 26, cluster & 0xFFFF)
        struct.pack_into("<I", entry, 28, size)
        return bytes(entry)

    def directory_data(entries: list[bytes]) -> bytes:
        data = b"".join(entries)
        if len(data) > bytes_per_cluster:
            raise SystemExit("ESP directory exceeds one cluster")
        return data.ljust(bytes_per_cluster, b"\x00")

    root_directory = directory_data(
        [directory_entry("EFI", 0x10, efi_directory_cluster, 0)]
    )
    efi_directory = directory_data(
        [
            directory_entry(".", 0x10, efi_directory_cluster, 0),
            directory_entry("..", 0x10, 0, 0),
            directory_entry("BOOT", 0x10, boot_directory_cluster, 0),
        ]
    )
    boot_directory = directory_data(
        [
            directory_entry(".", 0x10, boot_directory_cluster, 0),
            directory_entry("..", 0x10, efi_directory_cluster, 0),
            directory_entry(efi_name, 0x20, file_cluster, len(efi_bytes)),
        ]
    )

    fat_bytes = bytearray(fat_sectors * sector)
    for index, value in enumerate(fat):
        struct.pack_into("<H", fat_bytes, index * 2, value)

    boot_sector = bytearray(sector)
    boot_sector[0:3] = b"\xEB\x3C\x90"
    boot_sector[3:11] = b"CUKERNEL"
    struct.pack_into("<H", boot_sector, 11, sector)
    boot_sector[13] = sectors_per_cluster
    struct.pack_into("<H", boot_sector, 14, reserved_sectors)
    boot_sector[16] = fat_count
    struct.pack_into("<H", boot_sector, 17, root_entries)
    struct.pack_into("<H", boot_sector, 19, volume_sectors)
    boot_sector[21] = 0xF8
    struct.pack_into("<H", boot_sector, 22, fat_sectors)
    struct.pack_into("<H", boot_sector, 24, 32)
    struct.pack_into("<H", boot_sector, 26, 64)
    struct.pack_into("<I", boot_sector, 28, volume_start)
    struct.pack_into("<I", boot_sector, 32, volume_sectors)
    boot_sector[36] = 0x80
    boot_sector[38] = 0x29
    struct.pack_into("<I", boot_sector, 39, 0x43554B31)
    boot_sector[43:54] = b"CUKERNEL   "
    boot_sector[54:62] = b"FAT16   "
    boot_sector[510:512] = b"\x55\xAA"

    disk = bytearray(total_sectors * sector)
    if partitioned:
        partition = bytearray(16)
        partition[1:4] = b"\xFE\xFF\xFF"
        partition[4] = 0xEF
        partition[5:8] = b"\xFE\xFF\xFF"
        struct.pack_into("<I", partition, 8, volume_start)
        struct.pack_into("<I", partition, 12, volume_sectors)
        disk[446:462] = partition
        disk[510:512] = b"\x55\xAA"

    volume_offset = volume_start * sector
    disk[volume_offset : volume_offset + sector] = boot_sector

    fat_offset = volume_offset + reserved_sectors * sector
    for index in range(fat_count):
        start = fat_offset + index * fat_sectors * sector
        disk[start : start + len(fat_bytes)] = fat_bytes

    root_offset = (
        volume_offset
        + (reserved_sectors + fat_count * fat_sectors) * sector
    )
    disk[root_offset : root_offset + len(root_directory)] = root_directory

    data_offset = (
        volume_offset
        + (reserved_sectors + fat_count * fat_sectors + root_sectors) * sector
    )

    def write_cluster(cluster: int, data: bytes) -> None:
        offset = data_offset + (cluster - 2) * bytes_per_cluster
        disk[offset : offset + len(data)] = data

    write_cluster(efi_directory_cluster, efi_directory)
    write_cluster(boot_directory_cluster, boot_directory)
    write_cluster(file_cluster, efi_bytes)
    path.write_bytes(disk)


def build_iso9660(
    path: Path,
    boot_image: bytes,
    platform_id: int,
    media_type: int,
    volume_id: str,
    boot_label: str,
    efi_image: bytes | None = None,
    efi_name: str = "BOOTX64.EFI",
) -> None:
    """Write an ISO9660 image with one El Torito boot entry.

    When efi_image is supplied the image also carries a standard
    /EFI/BOOT/BOOTX64.EFI tree, so firmware that scans the ISO filesystem
    instead of using the El Torito entry can still find the loader.
    """
    sector_size = 2048
    pvd_lba = 16
    boot_record_lba = 17
    terminator_lba = 18
    catalog_lba = 19
    root_lba = 20
    efi_lba = 21
    boot_dir_lba = 22
    path_l_lba = 23
    path_m_lba = 24
    data_lba = 25

    boot_sectors = (len(boot_image) + sector_size - 1) // sector_size
    efi_sectors = (
        (len(efi_image) + sector_size - 1) // sector_size
        if efi_image is not None
        else 0
    )
    efi_data_lba = data_lba + boot_sectors
    total_sectors = data_lba + boot_sectors + efi_sectors
    disk = bytearray(total_sectors * sector_size)

    now = time.gmtime()
    pvd_date = (
        f"{now.tm_year:04d}{now.tm_mon:02d}{now.tm_mday:02d}"
        f"{now.tm_hour:02d}{now.tm_min:02d}{now.tm_sec:02d}00"
    ).encode("ascii") + b"\x00"
    directory_date = bytes(
        [
            max(0, min(255, now.tm_year - 1900)),
            now.tm_mon,
            now.tm_mday,
            now.tm_hour,
            now.tm_min,
            now.tm_sec,
            0,
        ]
    )

    def both_u32(value: int) -> bytes:
        return struct.pack("<I", value) + struct.pack(">I", value)

    def both_u16(value: int) -> bytes:
        return struct.pack("<H", value) + struct.pack(">H", value)

    def directory_record(
        identifier: bytes, extent: int, size: int, is_directory: bool
    ) -> bytes:
        length = 33 + len(identifier) + (1 if len(identifier) % 2 == 0 else 0)
        record = bytearray(length)
        record[0] = length
        record[1] = 0
        record[2:10] = both_u32(extent)
        record[10:18] = both_u32(size)
        record[18:25] = directory_date
        record[25] = 0x02 if is_directory else 0x00
        record[26] = 0
        record[27] = 0
        record[28:32] = both_u16(1)
        record[32] = len(identifier)
        record[33 : 33 + len(identifier)] = identifier
        return bytes(record)

    def path_table(byte_order: str, entries: list[tuple[bytes, int, int]]) -> bytes:
        prefix = "<" if byte_order == "little" else ">"
        table = bytearray()
        for identifier, extent, parent in entries:
            table.append(len(identifier))
            table.append(0)
            table += struct.pack(prefix + "I", extent)
            table += struct.pack(prefix + "H", parent)
            table += identifier
            if len(identifier) % 2 == 1:
                table.append(0)
        return bytes(table)

    def write_directory(lba: int, records: tuple[bytes, ...]) -> None:
        data = bytearray(sector_size)
        offset = 0
        for record in records:
            data[offset : offset + len(record)] = record
            offset += len(record)
        if offset > sector_size:
            raise SystemExit("ISO directory does not fit in one sector")
        disk[lba * sector_size : (lba + 1) * sector_size] = data

    boot_file_record = directory_record(
        b"BOOT.IMG;1", data_lba, len(boot_image), False
    )
    efi_file_record = (
        directory_record(
            (efi_name.upper() + ";1").encode("ascii"), efi_data_lba,
            len(efi_image), False
        )
        if efi_image is not None
        else b""
    )

    root_record = directory_record(b"\x00", root_lba, sector_size, True)
    write_directory(
        root_lba,
        (
            root_record,
            directory_record(b"\x01", root_lba, sector_size, True),
            boot_file_record,
            directory_record(b"EFI", efi_lba, sector_size, True),
        ),
    )
    write_directory(
        efi_lba,
        (
            directory_record(b"\x00", efi_lba, sector_size, True),
            directory_record(b"\x01", root_lba, sector_size, True),
            directory_record(b"BOOT", boot_dir_lba, sector_size, True),
        ),
    )
    write_directory(
        boot_dir_lba,
        (
            directory_record(b"\x00", boot_dir_lba, sector_size, True),
            directory_record(b"\x01", efi_lba, sector_size, True),
            efi_file_record,
        )
        if efi_image is not None
        else (
            directory_record(b"\x00", boot_dir_lba, sector_size, True),
            directory_record(b"\x01", efi_lba, sector_size, True),
        ),
    )

    path_entries = [
        (b"\x00", root_lba, 1),
        (b"EFI", efi_lba, 1),
        (b"BOOT", boot_dir_lba, 2),
    ]
    little_paths = path_table("little", path_entries)
    big_paths = path_table("big", path_entries)
    disk[
        path_l_lba * sector_size : path_l_lba * sector_size + len(little_paths)
    ] = little_paths
    disk[
        path_m_lba * sector_size : path_m_lba * sector_size + len(big_paths)
    ] = big_paths

    pvd = bytearray(sector_size)
    pvd[0] = 1
    pvd[1:6] = b"CD001"
    pvd[6] = 1
    pvd[8:40] = b"CUKERNEL".ljust(32, b" ")
    pvd[40:72] = volume_id.encode("ascii").ljust(32, b" ")[:32]
    pvd[80:88] = both_u32(total_sectors)
    pvd[120:124] = both_u16(1)
    pvd[124:128] = both_u16(1)
    pvd[128:132] = both_u16(sector_size)
    pvd[132:140] = both_u32(len(little_paths))
    pvd[140:144] = struct.pack("<I", path_l_lba)
    pvd[148:152] = struct.pack(">I", path_m_lba)
    pvd[156 : 156 + len(root_record)] = root_record
    pvd[190:318] = b" " * 128
    pvd[318:446] = b" " * 128
    pvd[446:574] = b" " * 128
    pvd[574:702] = b"CUKERNEL".ljust(128, b" ")
    for date_offset in (813, 830, 847, 864):
        pvd[date_offset : date_offset + 17] = pvd_date
    pvd[881] = 1
    disk[pvd_lba * sector_size : (pvd_lba + 1) * sector_size] = pvd

    boot_record = bytearray(sector_size)
    boot_record[0] = 0
    boot_record[1:6] = b"CD001"
    boot_record[6] = 1
    boot_record[7:39] = b"EL TORITO SPECIFICATION".ljust(32, b"\x00")
    boot_record[39:71] = boot_label.encode("ascii").ljust(32, b"\x00")[:32]
    boot_record[71:75] = struct.pack("<I", catalog_lba)
    disk[
        boot_record_lba * sector_size : (boot_record_lba + 1) * sector_size
    ] = boot_record

    terminator = bytearray(sector_size)
    terminator[0] = 0xFF
    terminator[1:6] = b"CD001"
    terminator[6] = 1
    disk[
        terminator_lba * sector_size : (terminator_lba + 1) * sector_size
    ] = terminator

    catalog = bytearray(sector_size)
    validation = bytearray(32)
    validation[0] = 0x01
    validation[1] = platform_id
    validation[4:28] = boot_label.encode("ascii").ljust(24, b"\x00")[:24]
    validation[30:32] = b"\x55\xAA"
    checksum = sum(struct.unpack("<16H", validation)) & 0xFFFF
    validation[28:30] = struct.pack("<H", (-checksum) & 0xFFFF)
    catalog[0:32] = validation

    boot_entry = bytearray(32)
    boot_entry[0] = 0x88
    boot_entry[1] = media_type
    boot_entry[2:4] = struct.pack("<H", 0)
    boot_entry[4] = 0
    boot_entry[5] = 0
    sector_count = (
        1
        if media_type in (0x01, 0x02, 0x03)
        else (len(boot_image) + 511) // 512
    )
    boot_entry[6:8] = struct.pack("<H", min(sector_count, 0xFFFF))
    boot_entry[8:12] = struct.pack("<I", data_lba)
    catalog[32:64] = boot_entry
    disk[catalog_lba * sector_size : (catalog_lba + 1) * sector_size] = catalog

    data_offset = data_lba * sector_size
    disk[data_offset : data_offset + len(boot_image)] = boot_image
    if efi_image is not None:
        efi_offset = efi_data_lba * sector_size
        disk[efi_offset : efi_offset + len(efi_image)] = efi_image
    path.write_bytes(disk)


def build_vmdk(raw: Path, output: Path) -> None:
    """Wrap a bootable FAT/ESP raw image in a VMware VMDK descriptor."""
    script = ROOT / "tools" / "images" / "make_vmdk.py"
    run([sys.executable, str(script), str(raw), "-o", str(output)])


def build_uefi(cxx: Path, nasm: Path, lld_link: Path) -> None:
    log("building UEFI loader")
    flat_kernel = BUILD / "CuKernel.bin"
    blob_asm = UEFI_BUILD / "kernel_blob.asm"
    blob_asm.write_text(
        "BITS 64\n"
        "section .rdata\n"
        "global cu_kernel_blob_start\n"
        "global cu_kernel_blob_end\n"
        "cu_kernel_blob_start:\n"
        f'incbin "{flat_kernel.resolve().as_posix()}"\n'
        "cu_kernel_blob_end:\n",
        encoding="ascii",
    )

    loader_obj = UEFI_BUILD / "loader.obj"
    entry_obj = UEFI_BUILD / "entry.obj"
    blob_obj = UEFI_BUILD / "kernel_blob.obj"

    log("assembling UEFI entry stub")
    run(
        [
            str(nasm),
            "-f",
            "win64",
            "-Ox",
            str(UEFI_BOOT / "entry.asm"),
            "-o",
            str(entry_obj),
        ]
    )
    log("assembling embedded kernel blob")
    run(
        [
            str(nasm),
            "-f",
            "win64",
            "-Ox",
            str(blob_asm),
            "-o",
            str(blob_obj),
        ]
    )
    log("C++ UEFI loader")
    run(
        [
            str(cxx),
            *UEFI_CPPFLAGS,
            "-c",
            str(UEFI_BOOT / "loader.cpp"),
            "-o",
            str(loader_obj),
        ]
    )
    log("linking UEFI application")
    run(
        [
            str(lld_link),
            "-subsystem:efi_application",
            "-entry:efi_main",
            "-nodefaultlib",
            "-machine:x64",
            "-base:0",
            "-out:" + str(UEFI_APP),
            str(loader_obj),
            str(entry_obj),
            str(blob_obj),
        ]
    )

    efi_bytes = UEFI_APP.read_bytes()
    build_uefi_fat_image(efi_bytes, ESP_IMAGE, partitioned=True)
    build_uefi_fat_image(efi_bytes, ESP_SUPER_IMAGE, partitioned=False)
    shutil.copyfile(ESP_IMAGE, ESP_COPY)
    build_vmdk(ESP_IMAGE, UEFI_BINARY / "CuKernel-esp.vmdk")
    build_iso9660(
        ISO_UEFI,
        ESP_SUPER_IMAGE.read_bytes(),
        0xEF,
        0x00,
        "CUKERNEL_UEFI",
        "CuKernel UEFI",
        efi_image=efi_bytes,
    )

    print()
    print(f"  UEFI app    : {UEFI_APP}")
    print(f"  UEFI ESP    : {ESP_COPY}")
    print(f"  UEFI ISO    : {ISO_UEFI}")
    print()


def build_aarch64_image(objcopy: Path) -> bytes:
    """Write the 64-byte arm64 Image header and the flat kernel payload.

    QEMU's bare-ELF loader jumps directly to the entry without a device tree.
    The Linux-style Image header makes QEMU treat the file as a kernel and
    pass the generated DTB in x0.
    """
    flat = BUILD / "CuKernel-aarch64.bin"
    log("flattening AArch64 loadable image")
    run([str(objcopy), "-O", "binary", str(AARCH64_ELF), str(flat)])
    payload = flat.read_bytes()
    if not payload:
        raise SystemExit("AArch64 kernel image is empty")

    image = bytearray(AARCH64_TEXT_OFFSET)
    image.extend(payload)
    header = bytearray(64)
    # code0: b <entry>, code1: reserved.
    struct.pack_into("<I", header, 0, 0x14020000)
    struct.pack_into("<I", header, 4, 0)
    struct.pack_into("<Q", header, 8, AARCH64_TEXT_OFFSET)
    struct.pack_into("<Q", header, 16, len(image))
    struct.pack_into("<Q", header, 24, 0x0A)
    header[56:60] = b"ARM\x64"
    image[0:64] = header
    AARCH64_IMAGE.write_bytes(image)
    return payload


def build(architecture: str = "amd64",
          modules_path: Path | None = None) -> None:
    global OBJ
    OBJ = BUILD / ("obj-" + architecture)
    tool_paths = tools()
    log(f"arch   : {architecture}")
    log(f"clang++: {tool_paths['cxx']}")
    log(f"nasm   : {tool_paths['nasm']}")
    log(f"ld.lld : {tool_paths['ld']}")
    log(f"lld-link: {tool_paths['lld_link']}")
    log(f"objcopy: {tool_paths['objcopy']}")

    prepare_directories(architecture)

    bundle_objects: list[Path] = []
    if modules_path is not None:
        build_module_bundle(modules_path, architecture)
        installer = MODULES_OUT / "modules" / "CuInstaller.cukm"
        if installer.is_file():
            target = DIST / "installer" / (
                "CuInstaller.cukm" if architecture == "amd64"
                else "CuInstaller-aarch64.cukm")
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(installer, target)
    else:
        MODULE_BUNDLE.write_bytes(b"")
    bundle_objects.append(assemble_bundle(tool_paths, architecture))

    cpp_objects = compile_kernel(tool_paths["cxx"], architecture)
    asm_objects = assemble_module(
        tool_paths["nasm"], tool_paths["cxx"], architecture
    )
    link_kernel(tool_paths["ld"],
                asm_objects + cpp_objects + bundle_objects,
                architecture)

    if architecture == "aarch64":
        payload = build_aarch64_image(tool_paths["objcopy"])
        print()
        print(f"  AArch64 ELF : {AARCH64_ELF}")
        print(f"  AArch64 img : {AARCH64_IMAGE}")
        print(f"  kernel      : {len(payload)} bytes at +0x{AARCH64_TEXT_OFFSET:x}")
        print(f"  map         : {AARCH64_MAP}")
        print()
        build_aarch64_uefi(tool_paths["cxx"], tool_paths["lld_link"], payload)
        return

    kernel = flatten_kernel(tool_paths["objcopy"])
    stage1, stage2 = assemble_boot(tool_paths["nasm"], kernel)
    write_disk_image(stage1, stage2, kernel)

    floppy_bytes = 1474560
    bios_boot = bytearray(IMAGE.read_bytes())
    if len(bios_boot) > floppy_bytes:
        raise SystemExit("BIOS image is larger than a 1.44 MiB floppy")
    bios_boot.extend(b"\x00" * (floppy_bytes - len(bios_boot)))
    log("writing BIOS El Torito ISO")
    build_iso9660(
        ISO_BIOS,
        bytes(bios_boot),
        0x00,
        0x02,
        "CUKERNEL_BIOS",
        "CuKernel BIOS",
    )
    print(f"  BIOS ISO    : {ISO_BIOS}")
    print()

    build_uefi(tool_paths["cxx"], tool_paths["nasm"], tool_paths["lld_link"])

    log("building CuDesktop package")
    run([sys.executable, str(ROOT / "tools" / "cudesktop" / "build.py")])


def build_aarch64_uefi(cxx: Path, lld_link: Path, payload: bytes) -> None:
    """Build BOOTAA64.EFI, its ESP, and an El Torito UEFI ISO."""
    log("building AArch64 UEFI loader")
    UEFI_AARCH64_BUILD.mkdir(parents=True, exist_ok=True)
    UEFI_BINARY.mkdir(parents=True, exist_ok=True)
    blob_bytes = UEFI_AARCH64_BUILD / "CuKernel-aarch64.bin"
    blob_bytes.write_bytes(payload)
    blob_asm = UEFI_AARCH64_BUILD / "kernel_blob.S"
    blob_asm.write_text(
        '    .section .rdata,"dr"\n'
        "    .global cu_kernel_blob_start\n"
        "    .global cu_kernel_blob_end\n"
        "cu_kernel_blob_start:\n"
        f'    .incbin "{blob_bytes.resolve().as_posix()}"\n'
        "cu_kernel_blob_end:\n",
        encoding="ascii",
    )
    loader_obj = UEFI_AARCH64_BUILD / "loader.obj"
    entry_obj = UEFI_AARCH64_BUILD / "entry.obj"
    blob_obj = UEFI_AARCH64_BUILD / "kernel_blob.obj"

    log("C++ AArch64 UEFI loader")
    run([
        str(cxx), *UEFI_AARCH64_CPPFLAGS, "-c",
        str(UEFI_BOOT / "aarch64_loader.cpp"), "-o", str(loader_obj),
    ])
    log("assembling AArch64 UEFI entry")
    run([
        str(cxx), "--target=aarch64-unknown-windows", "-c",
        str(UEFI_BOOT / "aarch64_entry.S"), "-o", str(entry_obj),
    ])
    log("assembling AArch64 kernel blob")
    run([
        str(cxx), "--target=aarch64-unknown-windows", "-c", str(blob_asm),
        "-o", str(blob_obj),
    ])
    log("linking AArch64 UEFI application")
    run([
        str(lld_link), "-subsystem:efi_application", "-entry:efi_main",
        "-nodefaultlib", "-machine:arm64", "-out:" + str(UEFI_AARCH64_APP),
        str(loader_obj), str(entry_obj), str(blob_obj),
    ])

    efi_bytes = UEFI_AARCH64_APP.read_bytes()
    build_uefi_fat_image(efi_bytes, AARCH64_ESP, partitioned=True,
                         efi_name="BOOTAA64.EFI")
    build_uefi_fat_image(efi_bytes, AARCH64_ESP_SUPER, partitioned=False,
                         efi_name="BOOTAA64.EFI")
    shutil.copyfile(AARCH64_ESP, UEFI_BINARY / "CuKernel-aarch64-esp.img")
    build_vmdk(AARCH64_ESP, UEFI_BINARY / "CuKernel-aarch64-esp.vmdk")
    build_iso9660(
        ISO_UEFI_AARCH64, AARCH64_ESP_SUPER.read_bytes(), 0xEF, 0x00,
        "CUKERNEL_AA64", "CuKernel AArch64 UEFI",
        efi_image=efi_bytes, efi_name="BOOTAA64.EFI")

    print()
    print(f"  AArch64 EFI : {UEFI_AARCH64_APP}")
    print(f"  AArch64 ESP : {AARCH64_ESP}")
    print(f"  AArch64 ISO : {ISO_UEFI_AARCH64}")
    print()


def qemu_command(
    qemu: Path,
    headless: bool,
    stop_on_reset: bool = False,
    debug_log: Path | None = None,
) -> list[str]:
    command = [
        str(qemu),
        "-machine",
        "pc",
        "-accel",
        "tcg,thread=single",
        "-m",
        "256M",
        "-drive",
        f"file={IMAGE},format=raw,if=ide",
        "-drive",
        f"file={DATA_IMAGE},format=raw,if=ide,index=1",
        "-usb",
        "-device",
        "usb-mouse,id=usbmouse",
        "-serial",
        "stdio",
        "-monitor",
        "none",
    ]
    if debug_log is not None:
        command.extend(["-debugcon", f"file:{debug_log}"])
    if headless:
        command.extend(["-display", "none"])
    if stop_on_reset:
        command.append("-no-reboot")
    return command


def run_qemu() -> int:
    qemu = find_qemu()
    if qemu is None:
        print("QEMU was not found. Expected it in tools/vendor/QEMU or on PATH.")
        return 1
    debug_log = BUILD / "debug-bios-run.log"
    print(f"[qemu] {qemu} (debug log: {debug_log})")
    return subprocess.call(
        qemu_command(qemu, headless=False, debug_log=debug_log)
    )


SMOKE_COMMANDS = (
    b"Help\n",
    b"Info\n",
    b"Modules\n",
    b"Drivers\n",
    b"Mem\n",
    b"Vm\n",
    b"Heap\n",
    b"Ticks\n",
    b"Format disk1\n",
    b'Mkdir "/disk1/Hello Directory"\n',
    b'MkFile "/disk1/Hello File.txt"\n',
    b"DiskTest\n",
    b"Write /disk1/note.txt hard disk writes work\n",
    b"Cat /disk1/note.txt\n",
    b"ListDirectories /disk1\n",
    b"ListFiles /disk1\n",
    b"FileSystemTree /disk1\n",
    b'RmFile "/disk1/Hello File.txt"\n',
    b"RmFile /disk1/note.txt\n",
    b'Rmdir "/disk1/Hello Directory"\n',
    b"ListDirectories /disk1\n",
    b"ListFiles /disk1\n",
    b"FileSystemTree /disk1\n",
    b"Write ... cache smoke\n",
    b"Cat ...\n",
    b"Append ... tail\n",
    b"Cat ...\n",
    b"ModTest\n",
)
RELOAD_COMMANDS = (
    b"Echo before reload\n",
    b"Mem\n",
)
PROMPT = b"CuShell ready"
IDLE = b"[idle]"

BIOS_REQUIREMENTS = [
    "CuKernel 2026Y12M",
    "Interrupts enabled",
    "Echo <text>",
    "higher half",
    "firmware map",
    "table frames :",
    "kernel virtual: 0xffffffff80100000 -> 0x100000",
    "[ok] modules: 21",
    "cu.log 1.1.0 slot=0",
    "cu.memory 1.1.0 slot=1",
    "cu.test 1.1.0 slot=18",
    "cu.hello 0.1.0 slot=19",
    "cu.driver 1.2.0 slot=20",
    "kernel heap:",
    "heap base   :",
    "formatted and mounted /disk1",
    "created directory /disk1/Hello Directory",
    "created file /disk1/Hello File.txt",
    "disk self-test: wrote 8229 bytes",
    "disk self-test: remount read-back verified",
    "disk self-test: truncate verified",
    "disk self-test: extend verified",
    "disk self-test: PASS",
    "module self-tests: 20 passed, 0 failed",
    "no CuDv driver packages found",
    "wrote 21 bytes to /disk1/note.txt",
    "hard disk writes work",
    "Hello Directory",
    "Hello File.txt",
    "note.txt",
    "removed file /disk1/Hello File.txt",
    "removed file /disk1/note.txt",
    "removed directory /disk1/Hello Directory",
    "wrote 11 bytes to ...",
    "cache smoketail",
    "(empty)",
    "ticks=",
]

AHCI_REQUIREMENTS = BIOS_REQUIREMENTS + [
    "sata1",
]

UEFI_REQUIREMENTS = [
    "CuKernel UEFI loader",
    "framebuffer:",
    "CuKernel 2026Y12M",
    "Interrupts enabled",
    "Echo <text>",
    "higher half",
    "firmware map",
    "[ok] modules: 21",
    "cu.log 1.1.0 slot=0",
    "cu.memory 1.1.0 slot=1",
    "cu.test 1.1.0 slot=18",
    "cu.hello 0.1.0 slot=19",
    "cu.driver 1.2.0 slot=20",
    "kernel heap:",
    "heap base   :",
    "formatted and mounted /disk1",
    "created directory /disk1/Hello Directory",
    "created file /disk1/Hello File.txt",
    "disk self-test: wrote 8229 bytes",
    "disk self-test: remount read-back verified",
    "disk self-test: truncate verified",
    "disk self-test: extend verified",
    "disk self-test: PASS",
    "module self-tests: 20 passed, 0 failed",
    "no CuDv driver packages found",
    "wrote 21 bytes to /disk1/note.txt",
    "hard disk writes work",
    "Hello Directory",
    "Hello File.txt",
    "note.txt",
    "removed file /disk1/Hello File.txt",
    "removed file /disk1/note.txt",
    "removed directory /disk1/Hello Directory",
    "wrote 11 bytes to ...",
    "cache smoketail",
    "(empty)",
    "ticks=",
]


def serial_smoke_test(
    command: list[str],
    label: str,
    prompt_timeout: float,
    requirements: list[str],
    debug_log: Path | None = None,
    commands: tuple[bytes, ...] = SMOKE_COMMANDS,
    reload: bool = False,
    reload_requirements: tuple[str, ...] = (),
) -> int:
    if debug_log is not None and debug_log.exists():
        debug_log.unlink()
    prepare_data_disk()
    print(f"[{label}] starting QEMU")
    process = subprocess.Popen(
        command,
        stdin=subprocess.PIPE,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
    )
    assert process.stdin is not None
    assert process.stdout is not None

    output = bytearray()
    output_lock = threading.Lock()

    def reader() -> None:
        while True:
            chunk = process.stdout.read(1)
            if not chunk:
                break
            with output_lock:
                output.extend(chunk)

    reader_thread = threading.Thread(target=reader, daemon=True)
    reader_thread.start()

    def wait_marker(marker: bytes, start: int, timeout: float) -> bool:
        deadline = time.time() + timeout
        while time.time() < deadline:
            with output_lock:
                if bytes(output[start:]).find(marker) >= 0:
                    return True
            if process.poll() is not None:
                with output_lock:
                    if bytes(output[start:]).find(marker) >= 0:
                        return True
                break
            time.sleep(0.01)
        return False

    failure = ""
    reload_offset = 0

    def send(data: bytes) -> None:
        # The TUI redraws the input row after every keystroke, and the polled
        # 115200-baud UART has a 16-byte FIFO. Pace bytes so the guest drains
        # the FIFO between redraws instead of dropping command characters.
        for byte in data:
            process.stdin.write(bytes([byte]))
            process.stdin.flush()
            time.sleep(0.04)

    try:
        if not wait_marker(PROMPT, 0, prompt_timeout):
            failure = "shell prompt was not reached"
        else:
            for command_bytes in commands:
                with output_lock:
                    start = len(output)
                # Wait is a synchronous meta command: it returns only after
                # every terminal queue has drained, which makes the smoke
                # sequence independent of the TUI redraw rate.
                send(command_bytes + b"Wait\n")
                if not wait_marker(IDLE, start, 60.0):
                    failure = (
                        "no idle after "
                        + command_bytes.decode("utf-8", errors="replace").strip()
                    )
                    break
            if not failure and reload:
                with output_lock:
                    reload_offset = len(output)
                send(b"ReloadKernel\n")
                if not wait_marker(b"CuKernel 0.3.0B", reload_offset, 30.0):
                    failure = "reload did not start the new kernel"
                elif not wait_marker(PROMPT, reload_offset, 30.0):
                    failure = "new kernel did not start the shell"
                else:
                    with output_lock:
                        start = len(output)
                    send(b"Mem\nWait\n")
                    if not wait_marker(IDLE, start, 30.0):
                        failure = "no idle after post-reload memory query"
    except (BrokenPipeError, OSError) as error:
        failure = f"QEMU closed its input: {error}"
    finally:
        process.terminate()
        try:
            process.wait(timeout=5)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait(timeout=5)
        reader_thread.join(timeout=2)
        with output_lock:
            text = output.decode("utf-8", errors="replace")
            reload_text = bytes(output[reload_offset:]).decode(
                "utf-8", errors="replace"
            )

    print(text)

    if debug_log is not None:
        print(f"[{label}] debug log: {debug_log}")

    if failure:
        print(f"[{label}] FAIL; {failure}")
        if debug_log is not None and debug_log.exists():
            print(f"[{label}] port 0xE9 log:")
            print(debug_log.read_text(encoding="utf-8", errors="replace"))
        return 1

    missing = [item for item in requirements if item not in text]
    if missing:
        print(f"[{label}] FAIL; missing output:")
        for item in missing:
            print(f"  - {item}")
        if debug_log is not None and debug_log.exists():
            print(f"[{label}] port 0xE9 log:")
            print(debug_log.read_text(encoding="utf-8", errors="replace"))
        return 1

    reload_missing = [
        item for item in reload_requirements if item not in reload_text
    ]
    if reload_missing:
        print(f"[{label}] FAIL; missing post-reload output:")
        for item in reload_missing:
            print(f"  - {item}")
        return 1

    print(f"[{label}] PASS")
    return 0


def bios_iso_qemu_command(
    qemu: Path,
    headless: bool,
    stop_on_reset: bool = False,
    debug_log: Path | None = None,
) -> list[str]:
    command = [
        str(qemu),
        "-machine",
        "pc",
        "-accel",
        "tcg,thread=single",
        "-m",
        "256M",
        "-cdrom",
        str(ISO_BIOS),
        "-drive",
        f"file={DATA_IMAGE},format=raw,if=ide,index=1",
        "-boot",
        "order=d",
        "-net",
        "none",
        "-usb",
        "-device",
        "usb-mouse,id=usbmouse",
        "-serial",
        "stdio",
        "-monitor",
        "none",
    ]
    if debug_log is not None:
        command.extend(["-debugcon", f"file:{debug_log}"])
    if headless:
        command.extend(["-display", "none"])
    if stop_on_reset:
        command.append("-no-reboot")
    return command


def ahci_qemu_command(
    qemu: Path,
    headless: bool,
    stop_on_reset: bool = False,
    debug_log: Path | None = None,
) -> list[str]:
    command = [
        str(qemu),
        "-machine",
        "q35",
        "-accel",
        "tcg,thread=single",
        "-m",
        "512M",
        "-drive",
        f"file={IMAGE},format=raw,if=ide",
        "-drive",
        f"file={DATA_IMAGE},format=raw,if=ide,index=1",
        "-boot",
        "order=c",
        "-net",
        "none",
        "-serial",
        "stdio",
        "-monitor",
        "none",
    ]
    if debug_log is not None:
        command.extend(["-debugcon", f"file:{debug_log}"])
    if headless:
        command.extend(["-display", "none"])
    if stop_on_reset:
        command.append("-no-reboot")
    return command


def test_ahci() -> int:
    qemu = find_qemu()
    if qemu is None:
        print("QEMU was not found. Expected it in tools/vendor/QEMU or on PATH.")
        return 1
    print(f"[qemu] {qemu} (AHCI)")
    debug_log = BUILD / "debug-ahci.log"
    return serial_smoke_test(
        ahci_qemu_command(
            qemu, headless=True, stop_on_reset=True, debug_log=debug_log
        ),
        "ahci",
        20.0,
        AHCI_REQUIREMENTS,
        debug_log=debug_log,
    )


def test_qemu() -> int:
    qemu = find_qemu()
    if qemu is None:
        print("QEMU was not found. Expected it in tools/vendor/QEMU or on PATH.")
        return 1
    print(f"[qemu] {qemu}")
    debug_log = BUILD / "debug-bios-raw.log"
    return serial_smoke_test(
        qemu_command(
            qemu, headless=True, stop_on_reset=True, debug_log=debug_log
        ),
        "bios-raw",
        15.0,
        BIOS_REQUIREMENTS,
        debug_log=debug_log,
    )


def test_reload_qemu() -> int:
    qemu = find_qemu()
    if qemu is None:
        print("QEMU was not found. Expected it in tools/vendor/QEMU or on PATH.")
        return 1
    print(f"[qemu] {qemu} (hot reload)")
    debug_log = BUILD / "debug-reload.log"
    return serial_smoke_test(
        qemu_command(
            qemu, headless=True, stop_on_reset=True, debug_log=debug_log
        ),
        "bios-reload",
        15.0,
        ["CuShell ready", "firmware map", "kernel image:"],
        debug_log=debug_log,
        commands=RELOAD_COMMANDS,
        reload=True,
        # The reloaded kernel must publish the staged BootInfo copy, not the
        # firmware record, and reinitialize the memory map on its own.
        reload_requirements=(
            "reload: refreshing kernel data",
            "firmware map",
            "entries at 0x10000",
            "usable",
        ),
    )


def test_reload_aarch64() -> int:
    qemu = find_qemu_aarch64()
    if qemu is None:
        print(
            "qemu-system-aarch64 was not found. Install QEMU or set "
            "QEMU_AARCH64."
        )
        return 1
    print(f"[qemu] {qemu} (AArch64 hot reload)")
    return serial_smoke_test(
        aarch64_qemu_command(qemu, headless=True, stop_on_reset=True),
        "aarch64-reload",
        20.0,
        ["CuShell ready", "firmware map", "kernel image:"],
        commands=RELOAD_COMMANDS,
        reload=True,
        # The new kernel reparses the device tree and rebuilds BootInfo.
        reload_requirements=(
            "reload: refreshing kernel data",
            "firmware map",
            "usable",
        ),
    )


def test_bios_iso() -> int:
    qemu = find_qemu()
    if qemu is None:
        print("QEMU was not found. Expected it in tools/vendor/QEMU or on PATH.")
        return 1
    print(f"[qemu] {qemu} (BIOS ISO)")
    debug_log = BUILD / "debug-bios-iso.log"
    return serial_smoke_test(
        bios_iso_qemu_command(
            qemu, headless=True, stop_on_reset=True, debug_log=debug_log
        ),
        "bios-iso",
        15.0,
        BIOS_REQUIREMENTS,
        debug_log=debug_log,
    )


def find_uefi_firmware() -> tuple[Path, Path] | None:
    code_override = os.environ.get("OVMF_CODE")
    vars_override = os.environ.get("OVMF_VARS")
    code = (
        Path(code_override)
        if code_override
        else ROOT / "tools" / "vendor" / "QEMU" / "share" / "edk2-x86_64-code.fd"
    )
    variables = (
        Path(vars_override)
        if vars_override
        else ROOT / "tools" / "vendor" / "QEMU" / "share" / "edk2-i386-vars.fd"
    )
    if code.exists() and variables.exists():
        return code, variables
    return None


def uefi_qemu_command(
    qemu: Path,
    code: Path,
    variables: Path,
    headless: bool,
    stop_on_reset: bool = False,
    use_iso: bool = False,
    debug_log: Path | None = None,
) -> list[str]:
    command = [
        str(qemu),
        "-machine",
        "pc",
        "-accel",
        "tcg,thread=single",
        "-m",
        "256M",
        "-drive",
        f"if=pflash,format=raw,readonly=on,file={code}",
        "-drive",
        f"if=pflash,format=raw,file={variables}",
    ]
    if use_iso:
        command.extend(
            [
                "-cdrom",
                str(ISO_UEFI),
                "-drive",
                f"file={DATA_IMAGE},format=raw,if=ide,index=1",
                "-boot",
                "order=d",
            ]
        )
    else:
        command.extend(
            [
                "-drive",
                f"file={ESP_IMAGE},format=raw,if=ide",
                "-drive",
                f"file={DATA_IMAGE},format=raw,if=ide,index=1",
                "-boot",
                "order=c",
            ]
        )
    command.extend(
        ["-net", "none", "-serial", "stdio", "-monitor", "none"]
    )
    if debug_log is not None:
        command.extend(["-debugcon", f"file:{debug_log}"])
    if headless:
        command.extend(["-display", "none"])
    if stop_on_reset:
        command.append("-no-reboot")
    return command


def run_uefi_qemu() -> int:
    qemu = find_qemu()
    firmware = find_uefi_firmware()
    if qemu is None or firmware is None:
        print(
            "QEMU or EDK2 firmware was not found. Expected "
            "tools/vendor/QEMU/qemu-system-x86_64.exe and "
            "tools/vendor/QEMU/share/edk2-x86_64-code.fd."
        )
        return 1
    code, vars_template = firmware
    vars_copy = UEFI_BUILD / "vars.fd"
    vars_copy.parent.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(vars_template, vars_copy)
    debug_log = BUILD / "debug-uefi-run.log"
    print(f"[qemu] {qemu} (UEFI, debug log: {debug_log})")
    return subprocess.call(
        uefi_qemu_command(
            qemu, code, vars_copy, headless=False, debug_log=debug_log
        )
    )


def uefi_smoke_test(use_iso: bool) -> int:
    qemu = find_qemu()
    firmware = find_uefi_firmware()
    if qemu is None or firmware is None:
        print(
            "QEMU or EDK2 firmware was not found. Expected "
            "tools/vendor/QEMU/qemu-system-x86_64.exe and "
            "tools/vendor/QEMU/share/edk2-x86_64-code.fd."
        )
        return 1

    code, vars_template = firmware
    vars_copy = UEFI_BUILD / "vars.fd"
    vars_copy.parent.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(vars_template, vars_copy)
    label = "uefi-iso" if use_iso else "uefi-esp"
    debug_log = BUILD / f"debug-{label}.log"
    print(f"[qemu] {qemu} ({label})")
    return serial_smoke_test(
        uefi_qemu_command(
            qemu,
            code,
            vars_copy,
            headless=True,
            stop_on_reset=True,
            use_iso=use_iso,
            debug_log=debug_log,
        ),
        label,
        25.0,
        UEFI_REQUIREMENTS,
        debug_log=debug_log,
    )


def test_uefi_qemu() -> int:
    return uefi_smoke_test(use_iso=False)


def test_uefi_iso() -> int:
    return uefi_smoke_test(use_iso=True)


AARCH64_REQUIREMENTS = [
    "CuKernel 2026Y12M",
    "64-bit AArch64 kernel",
    "exception vectors",
    "Interrupts enabled",
    "Echo <text>",
    "firmware map",
    "table frames :",
    "kernel heap:",
    "heap base   :",
    "virtio-mmio",
    "formatted and mounted /disk1",
    "created directory /disk1/Hello Directory",
    "created file /disk1/Hello File.txt",
    "disk self-test: wrote 8229 bytes",
    "disk self-test: remount read-back verified",
    "disk self-test: truncate verified",
    "disk self-test: extend verified",
    "disk self-test: PASS",
    "module self-tests: 20 passed, 0 failed",
    "no CuDv driver packages found",
    "wrote 21 bytes to /disk1/note.txt",
    "hard disk writes work",
    "Hello Directory",
    "Hello File.txt",
    "note.txt",
    "removed file /disk1/Hello File.txt",
    "removed file /disk1/note.txt",
    "removed directory /disk1/Hello Directory",
    "wrote 11 bytes to ...",
    "cache smoketail",
    "(empty)",
    "ticks=",
]


def aarch64_qemu_command(
    qemu: Path,
    headless: bool = True,
    stop_on_reset: bool = False,
) -> list[str]:
    command = [
        str(qemu),
        "-machine",
        "virt,gic-version=2",
        "-cpu",
        "cortex-a57",
        "-accel",
        "tcg,thread=single",
        "-m",
        "256M",
        "-kernel",
        str(AARCH64_IMAGE),
        "-drive",
        f"if=none,id=data0,file={DATA_IMAGE},format=raw",
        "-device",
        "virtio-blk-device,drive=data0",
        "-net",
        "none",
        "-serial",
        "stdio",
        "-monitor",
        "none",
    ]
    if headless:
        command.extend(["-display", "none"])
    if stop_on_reset:
        command.append("-no-reboot")
    return command


def run_aarch64_qemu() -> int:
    qemu = find_qemu_aarch64()
    if qemu is None:
        print(
            "qemu-system-aarch64 was not found. Install QEMU or set "
            "QEMU_AARCH64."
        )
        return 1
    print(f"[qemu] {qemu} (AArch64 virt)")
    return subprocess.call(aarch64_qemu_command(qemu, headless=True))


def test_aarch64() -> int:
    qemu = find_qemu_aarch64()
    if qemu is None:
        print(
            "qemu-system-aarch64 was not found. Install QEMU or set "
            "QEMU_AARCH64."
        )
        return 1
    print(f"[qemu] {qemu} (AArch64 virt)")
    return serial_smoke_test(
        aarch64_qemu_command(qemu, headless=True, stop_on_reset=True),
        "aarch64",
        20.0,
        AARCH64_REQUIREMENTS,
    )


def find_aarch64_uefi_firmware() -> Path | None:
    override = os.environ.get("AAVMF_CODE")
    if override:
        path = Path(override)
        return path if path.is_file() else None
    for candidate in (
        ROOT / "tools" / "vendor" / "QEMU" / "qemu-aarch64" / "share" /
        "edk2-aarch64-code.fd",
        ROOT / "tools" / "vendor" / "QEMU" / "share" /
        "edk2-aarch64-code.fd",
    ):
        if candidate.is_file():
            return candidate
    return None


def aarch64_uefi_qemu_command(qemu: Path, firmware: Path,
                              headless: bool = True,
                              stop_on_reset: bool = False) -> list[str]:
    command = [
        str(qemu),
        "-machine", "virt,gic-version=2",
        "-cpu", "cortex-a57",
        "-accel", "tcg,thread=single",
        "-m", "256M",
        "-drive", f"if=pflash,format=raw,readonly=on,file={firmware}",
        "-drive", f"if=none,id=esp,file={AARCH64_ESP},format=raw",
        "-device", "virtio-blk-device,drive=esp",
        "-drive", f"if=none,id=data0,file={DATA_IMAGE},format=raw",
        "-device", "virtio-blk-device,drive=data0",
        "-device", "ramfb",
        "-net", "none",
        "-serial", "stdio",
        "-monitor", "none",
    ]
    if headless:
        command.extend(["-display", "none"])
    if stop_on_reset:
        command.append("-no-reboot")
    return command


def test_uefi_aarch64() -> int:
    qemu = find_qemu_aarch64()
    firmware = find_aarch64_uefi_firmware()
    if qemu is None or firmware is None:
        print(
            "QEMU AArch64 or edk2-aarch64-code.fd was not found. "
            "Set QEMU_AARCH64 and AAVMF_CODE."
        )
        return 1
    print(f"[qemu] {qemu} (AArch64 UEFI)")
    requirements = AARCH64_REQUIREMENTS + [
        "CuKernel AArch64 UEFI loader",
        "framebuffer:",
        "entering kernel at",
    ]
    return serial_smoke_test(
        aarch64_uefi_qemu_command(qemu, firmware, headless=True,
                                  stop_on_reset=True),
        "aarch64-uefi",
        30.0,
        requirements,
    )


def clean() -> None:
    if BUILD.exists():
        shutil.rmtree(BUILD)
    for path in (
        IMAGE,
        ELF,
        MAP,
        UEFI_APP,
        ESP_COPY,
        ISO_BIOS,
        ISO_UEFI,
        AARCH64_ELF,
        AARCH64_MAP,
        AARCH64_IMAGE,
        UEFI_AARCH64_APP,
        UEFI_BINARY / "CuKernel-aarch64-esp.img",
        UEFI_BINARY / "CuKernel-esp.vmdk",
        UEFI_BINARY / "CuKernel-esp-flat.vmdk",
        UEFI_BINARY / "CuKernel-aarch64-esp.vmdk",
        UEFI_BINARY / "CuKernel-aarch64-esp-flat.vmdk",
        ISO_UEFI_AARCH64,
        AARCH64_ESP,
        AARCH64_ESP_SUPER,
        DIST / "desktop" / "cudesktop.cukm",
        DIST / "installer" / "CuInstaller.cukm",
        DIST / "installer" / "CuInstaller-aarch64.cukm",
    ):
        if path.exists():
            path.unlink()
    if AARCH64_BINARY.exists() and not any(AARCH64_BINARY.iterdir()):
        AARCH64_BINARY.rmdir()
    print("[clean] removed build products")


def main() -> int:
    parser = argparse.ArgumentParser(description="Build and run CuKernel")
    parser.add_argument(
        "--arch",
        choices=("amd64", "aarch64"),
        default="amd64",
        help="target architecture (default: amd64)",
    )
    parser.add_argument("--run", action="store_true", help="build then run QEMU")
    parser.add_argument(
        "--test",
        action="store_true",
        help="build then run the BIOS smoke tests (raw image, ISO, AHCI)",
    )
    parser.add_argument(
        "--uefi", action="store_true", help="build then run QEMU with UEFI firmware"
    )
    parser.add_argument(
        "--test-ahci",
        action="store_true",
        help="build then run the AHCI storage smoke test",
    )
    parser.add_argument(
        "--test-uefi",
        action="store_true",
        help="build then run the UEFI smoke tests (ESP image and ISO)",
    )
    parser.add_argument(
        "--test-uefi-aarch64",
        action="store_true",
        help="build then run the AArch64 UEFI smoke test",
    )
    parser.add_argument(
        "--test-reload",
        action="store_true",
        help="build then run the kernel hot-reload test",
    )
    parser.add_argument(
        "--modules",
        type=Path,
        default=None,
        help="CuKernel-Standard-Modules repository (default: sibling repo)",
    )
    parser.add_argument(
        "--no-modules", action="store_true",
        help="build the kernel without the embedded standard-module bundle",
    )
    parser.add_argument("--clean", action="store_true", help="remove build products")
    parser.add_argument(
        "--build-only", action="store_true", help="only build (the default)"
    )
    arguments = parser.parse_args()

    if arguments.clean:
        clean()
        return 0

    modules_path = arguments.modules
    if arguments.no_modules:
        modules_path = None
    elif modules_path is None:
        candidate = ROOT.parent / "CuKernel-Standard-Modules"
        if candidate.exists():
            modules_path = candidate
    build(arguments.arch, modules_path)

    if arguments.arch == "aarch64":
        if arguments.test_ahci or arguments.test_uefi or arguments.uefi:
            print("--test-ahci, --test-uefi, and --uefi are AMD64 targets")
            return 1
        status = 0
        if arguments.test:
            status = test_aarch64()
        if status == 0 and arguments.test_uefi_aarch64:
            status = test_uefi_aarch64()
        if status == 0 and arguments.test_reload:
            status = test_reload_aarch64()
        if (arguments.test or arguments.test_uefi_aarch64 or
                arguments.test_reload):
            return status
        if arguments.run:
            return run_aarch64_qemu()
        return 0

    tests = []
    if arguments.test:
        tests.extend([test_qemu, test_bios_iso, test_ahci])
    if arguments.test_ahci:
        tests.append(test_ahci)
    if arguments.test_uefi:
        tests.extend([test_uefi_qemu, test_uefi_iso])
    if arguments.test_reload:
        tests.append(test_reload_qemu)
    if tests:
        for test in tests:
            status = test()
            if status != 0:
                return status
        return 0

    if arguments.run:
        return run_qemu()
    if arguments.uefi:
        return run_uefi_qemu()
    return 0


if __name__ == "__main__":
    sys.exit(main())
