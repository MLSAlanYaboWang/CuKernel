#!/usr/bin/env python3
"""Build ``cudesktop.cukm`` — the CuDesktop command and its CuIc resources.

The desktop compositor lives in the kernel GUI.  This package is the command
that launches it and carries the icon resources the compositor reads from
``resource/*.cuic``.  Both architecture payloads are tiny launchers so the
CuCm is valid on AMD64 and AArch64; ``CuShell`` recognizes the command name
and enters the kernel desktop instead of executing the stub.

Icons are generated deterministically without any host image library:
``resource/<name>.cuic`` holds the mandatory 32/64/128 PNG members plus the
raw ``CUIR`` members the kernel draws directly.
"""

from __future__ import annotations

import argparse
import math
import os
import struct
import subprocess
import sys
import tempfile
import zlib
from pathlib import Path

TOOL_DIR = Path(__file__).resolve().parent
REPO = TOOL_DIR.parent.parent
sys.path.insert(0, str(REPO / "tools"))

from cuco.cuic import build_cuic, pack_rgba  # noqa: E402
from cuco.cucm import build_cucm  # noqa: E402

SIZES = (32, 64, 128)
NAMES = ("system", "files", "network", "controls")
COLORS = {
    "system": (0, 152, 206),
    "files": (46, 168, 112),
    "network": (126, 108, 206),
    "controls": (212, 122, 46),
}
LAUNCHER = """\
#if defined(__x86_64__)
static void exit_now(void)
{
    asm volatile("xor %%eax, %%eax\\n\\t"
                 "xor %%edi, %%edi\\n\\t"
                 "int $0x80\\n\\t"
                 "1: pause\\n\\t"
                 "jmp 1b"
                 :
                 :
                 : "memory");
}
#elif defined(__aarch64__)
static void exit_now(void)
{
    register long x8 asm("x8") = 0;
    register long x0 asm("x0") = 0;
    asm volatile("svc #0" : : "r"(x8), "r"(x0) : "memory");
    for (;;) {
        asm volatile("wfi");
    }
}
#else
static void exit_now(void) {}
#endif

extern "C" void _start(void)
{
    exit_now();
    for (;;) {
    }
}
"""


def _png(width: int, height: int, pixels: bytes) -> bytes:
    def chunk(kind: bytes, payload: bytes) -> bytes:
        return (struct.pack(">I", len(payload)) + kind + payload +
                struct.pack(">I", zlib.crc32(kind + payload) & 0xFFFFFFFF))

    raw = bytearray()
    stride = width * 4
    for row in range(height):
        raw.append(0)
        raw.extend(pixels[row * stride:(row + 1) * stride])
    header = struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0)
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header) +
            chunk(b"IDAT", zlib.compress(bytes(raw), 9)) +
            chunk(b"IEND", b""))


def _blend(pixels: bytearray, index: int, color, alpha: float) -> None:
    for channel in range(3):
        pixels[index + channel] = int(
            pixels[index + channel] * (1 - alpha) + color[channel] * alpha)
    pixels[index + 3] = max(pixels[index + 3], int(255 * alpha))


def _fill_rect(pixels: bytearray, size: int, x0: float, y0: float, x1: float,
               y1: float, color, alpha: float = 1.0) -> None:
    for y in range(max(0, int(y0)), min(size, int(math.ceil(y1)))):
        for x in range(max(0, int(x0)), min(size, int(math.ceil(x1)))):
            _blend(pixels, (y * size + x) * 4, color, alpha)


def _fill_circle(pixels: bytearray, size: int, cx: float, cy: float,
                 radius: float, color, alpha: float = 1.0) -> None:
    for y in range(max(0, int(cy - radius)), min(size, int(cy + radius) + 1)):
        for x in range(max(0, int(cx - radius)),
                       min(size, int(cx + radius) + 1)):
            if (x - cx) ** 2 + (y - cy) ** 2 <= radius * radius:
                _blend(pixels, (y * size + x) * 4, color, alpha)


def draw_icon(name: str, size: int) -> bytes:
    color = COLORS[name]
    pixels = bytearray(size * size * 4)
    # Rounded tile background with a vertical gradient.
    radius = size * 0.18
    inset = size * 0.06
    for y in range(size):
        shade = 0.78 + 0.22 * (1 - y / max(1, size - 1))
        tint = tuple(int(channel * shade) for channel in color)
        for x in range(size):
            dx = 0.0
            dy = 0.0
            if x < inset + radius:
                dx = inset + radius - x
            elif x > size - inset - radius:
                dx = x - (size - inset - radius)
            if y < inset + radius:
                dy = inset + radius - y
            elif y > size - inset - radius:
                dy = y - (size - inset - radius)
            if dx * dx + dy * dy <= radius * radius:
                index = (y * size + x) * 4
                pixels[index:index + 4] = bytes(
                    (tint[0], tint[1], tint[2], 255))
    white = (245, 248, 252)
    if name == "system":
        _fill_rect(pixels, size, size * 0.18, size * 0.24, size * 0.82,
                   size * 0.66, white)
        _fill_rect(pixels, size, size * 0.14, size * 0.68, size * 0.86,
                   size * 0.76, white)
        _fill_rect(pixels, size, size * 0.46, size * 0.66, size * 0.54,
                   size * 0.80, white)
        _fill_rect(pixels, size, size * 0.30, size * 0.70, size * 0.70,
                   size * 0.74, (40, 60, 80))
    elif name == "files":
        _fill_rect(pixels, size, size * 0.16, size * 0.30, size * 0.44,
                   size * 0.42, white)
        _fill_rect(pixels, size, size * 0.16, size * 0.40, size * 0.84,
                   size * 0.76, white)
        _fill_rect(pixels, size, size * 0.22, size * 0.48, size * 0.78,
                   size * 0.54, (46, 168, 112))
    elif name == "network":
        _fill_circle(pixels, size, size / 2, size / 2, size * 0.30, white)
        _fill_circle(pixels, size, size / 2, size / 2, size * 0.24,
                     COLORS[name])
        _fill_rect(pixels, size, size * 0.20, size * 0.48, size * 0.80,
                   size * 0.52, white)
        _fill_rect(pixels, size, size * 0.46, size * 0.20, size * 0.54,
                   size * 0.80, white)
    else:
        for index in range(3):
            y = size * (0.30 + index * 0.20)
            _fill_rect(pixels, size, size * 0.20, y - size * 0.035,
                       size * 0.80, y + size * 0.035, white)
            knob_x = size * (0.38 if index != 1 else 0.66)
            _fill_circle(pixels, size, knob_x, y, size * 0.07,
                         COLORS[name])
            _fill_circle(pixels, size, knob_x, y, size * 0.045, white)
    return _png(size, size, bytes(pixels))


def _find(env: str, name: str, candidates: list[Path]) -> Path:
    value = os.environ.get(env)
    if value:
        return Path(value)
    for candidate in candidates:
        if candidate.exists():
            return candidate
    found = None
    for directory in os.environ.get("PATH", "").split(os.pathsep):
        path = Path(directory) / name
        if path.exists():
            found = path
            break
    if found is None:
        raise SystemExit(f"required tool not found: {name}")
    return found


def _run(command: list[str]) -> None:
    print("  " + " ".join(command))
    subprocess.run(command, check=True)


def build_payloads(work: Path) -> tuple[bytes, bytes]:
    clang = _find("CXX", "clang++.exe",
                  [Path("F:/LLVM/bin/clang++.exe"),
                   REPO / "tools/vendor/LLVM/bin/clang++.exe"])
    ld = _find("LD", "ld.lld.exe", [Path("F:/LLVM/bin/ld.lld.exe")])
    source = work / "launcher.cpp"
    source.write_text(LAUNCHER, encoding="utf-8")

    x86_obj = work / "launcher-x86.o"
    _run([str(clang), "--target=x86_64-unknown-none-elf", "-std=c++20",
          "-ffreestanding", "-fno-exceptions", "-fno-rtti", "-fno-pic",
          "-fno-pie", "-fno-stack-protector", "-fno-builtin",
          "-mcmodel=large", "-mgeneral-regs-only", "-mno-mmx", "-mno-sse",
          "-mno-sse2", "-mno-avx", "-mno-avx2", "-mno-80387", "-O2", "-c",
          str(source), "-o", str(x86_obj)])
    x86 = work / "cudesktop-x86.cuex"
    _run([sys.executable, str(REPO / "tools/linker/culinker.py"),
          str(x86_obj), "-o", str(x86), "--entry", "_start",
          "--image-base", "0x10000000000", "--arch", "x86_64", "--quiet"])

    arm_obj = work / "launcher-arm.o"
    _run([str(clang), "--target=aarch64-unknown-none-elf", "-std=c++20",
          "-ffreestanding", "-fno-exceptions", "-fno-rtti", "-fno-pic",
          "-fno-pie", "-fno-stack-protector", "-fno-builtin",
          "-mgeneral-regs-only", "-mno-outline-atomics", "-O2", "-c",
          str(source), "-o", str(arm_obj)])
    arm_elf = work / "launcher-arm.elf"
    _run([str(ld), "-m", "aarch64elf", "--image-base=0x10000000000",
          "-Ttext=0x10000001000", "--entry=_start", "-o", str(arm_elf),
          str(arm_obj)])
    arm = work / "cudesktop-arm.cuex"
    _run([sys.executable,
          str(REPO / "tools/binarycast/binarycast.py"),
          str(arm_elf), "-o", str(arm), "--kind", "cuex", "--arch",
          "aarch64", "--sys", "cu", "--image-base", "0x10000000000",
          "--quiet"])
    return x86.read_bytes(), arm.read_bytes()


def build_desktop(output: Path) -> Path:
    work = Path(tempfile.mkdtemp(prefix="cudesktop-"))
    resources: dict[str, bytes] = {}
    for name in NAMES:
        pngs = {size: draw_icon(name, size) for size in SIZES}
        rgba = {size: pack_rgba(size, _raw_rgba(name, size))
                for size in SIZES}
        resources[f"resource/{name}.cuic"] = build_cuic(pngs, rgba)
    x86, arm = build_payloads(work)
    blob = build_cucm(
        "cudesktop",
        "CooperOS desktop launcher and CuIc icon resources",
        {"x86_64": x86, "aarch64": arm},
        meta={"kind": "desktop", "icons": str(len(NAMES))},
        resources=resources,
    )
    output.parent.mkdir(parents=True, exist_ok=True)
    output.write_bytes(blob)
    print(f"[desktop] wrote {output} ({len(blob)} bytes, {len(NAMES)} icons)")
    return output


def _raw_rgba(name: str, size: int) -> bytes:
    # draw_icon renders PNG; render the pixel buffer directly instead.
    color = COLORS[name]
    pixels = bytearray(size * size * 4)
    radius = size * 0.18
    inset = size * 0.06
    for y in range(size):
        shade = 0.78 + 0.22 * (1 - y / max(1, size - 1))
        tint = tuple(int(channel * shade) for channel in color)
        for x in range(size):
            dx = 0.0
            dy = 0.0
            if x < inset + radius:
                dx = inset + radius - x
            elif x > size - inset - radius:
                dx = x - (size - inset - radius)
            if y < inset + radius:
                dy = inset + radius - y
            elif y > size - inset - radius:
                dy = y - (size - inset - radius)
            if dx * dx + dy * dy <= radius * radius:
                index = (y * size + x) * 4
                pixels[index:index + 4] = bytes(
                    (tint[0], tint[1], tint[2], 255))
    white = (245, 248, 252)
    if name == "system":
        _fill_rect(pixels, size, size * 0.18, size * 0.24, size * 0.82,
                   size * 0.66, white)
        _fill_rect(pixels, size, size * 0.14, size * 0.68, size * 0.86,
                   size * 0.76, white)
        _fill_rect(pixels, size, size * 0.46, size * 0.66, size * 0.54,
                   size * 0.80, white)
        _fill_rect(pixels, size, size * 0.30, size * 0.70, size * 0.70,
                   size * 0.74, (40, 60, 80))
    elif name == "files":
        _fill_rect(pixels, size, size * 0.16, size * 0.30, size * 0.44,
                   size * 0.42, white)
        _fill_rect(pixels, size, size * 0.16, size * 0.40, size * 0.84,
                   size * 0.76, white)
        _fill_rect(pixels, size, size * 0.22, size * 0.48, size * 0.78,
                   size * 0.54, (46, 168, 112))
    elif name == "network":
        _fill_circle(pixels, size, size / 2, size / 2, size * 0.30, white)
        _fill_circle(pixels, size, size / 2, size / 2, size * 0.24,
                     COLORS[name])
        _fill_rect(pixels, size, size * 0.20, size * 0.48, size * 0.80,
                   size * 0.52, white)
        _fill_rect(pixels, size, size * 0.46, size * 0.20, size * 0.54,
                   size * 0.80, white)
    else:
        for index in range(3):
            y = size * (0.30 + index * 0.20)
            _fill_rect(pixels, size, size * 0.20, y - size * 0.035,
                       size * 0.80, y + size * 0.035, white)
            knob_x = size * (0.38 if index != 1 else 0.66)
            _fill_circle(pixels, size, knob_x, y, size * 0.07,
                         COLORS[name])
            _fill_circle(pixels, size, knob_x, y, size * 0.045, white)
    return bytes(pixels)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Build cudesktop.cukm")
    parser.add_argument(
        "-o", "--output", type=Path,
        default=REPO / "dist" / "desktop" / "cudesktop.cukm")
    args = parser.parse_args(argv)
    build_desktop(args.output)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
