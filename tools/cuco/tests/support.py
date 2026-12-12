"""Shared fixtures for the cuco unit tests (stdlib only)."""

from __future__ import annotations

import hashlib
import pathlib
import struct
import sys
import zlib

_PACKAGE_DIR = pathlib.Path(__file__).resolve().parents[2]
if str(_PACKAGE_DIR) not in sys.path:
    sys.path.insert(0, str(_PACKAGE_DIR))

import cuco  # noqa: E402
from cuco.mxautil import build_mxa  # noqa: E402

CUEX_MAGIC = b"CUEX\x00\x00\x00\x00"
PNG_SIGNATURE = b"\x89PNG\r\n\x1a\n"


def make_cuex(entry_point: int = 0x1000) -> bytes:
    """A minimal raw CuEx: a coherent 256-byte CuHeader with an entry point."""
    blob = bytearray(0x100)
    blob[0:8] = CUEX_MAGIC
    struct.pack_into("<HHHH", blob, 8, 1, 0, 1, 0x100)  # format, minor, kind, size
    struct.pack_into("<I", blob, 0x10, 0x1)  # EXECUTABLE
    struct.pack_into("<Q", blob, 0x50, entry_point)
    return bytes(blob)


def make_cu_magic(arch_code: int = 1) -> bytes:
    """A minimal 64-byte CuMagic for an MXA-wrapped CuEx."""
    blob = bytearray(64)
    struct.pack_into(
        "<8sHHHHIIIIQIHHI",
        blob,
        0,
        CUEX_MAGIC,
        1,     # version
        64,    # header size
        1,     # kind = CuEx
        2,     # PIE
        1,     # ABI
        0,     # manifest size
        0,     # string size
        0,     # entry segment
        0x100, # entry offset
        0,     # kernel ABI
        arch_code,
        1,     # sys = cu
        0,     # reserved
    )
    return bytes(blob)


def make_wrapped_cuex(arch_code: int = 1) -> bytes:
    return build_mxa({"root/magic": make_cu_magic(arch_code)})


def make_poex() -> bytes:
    """A minimal PoEx with one CuEx member as its entry."""
    member = make_cuex()
    header_size = 128
    count = 1
    member_offset = 256  # 128-byte header + 128-byte table, already 16-aligned
    total_size = member_offset + len(member)
    header = bytearray(header_size)
    struct.pack_into(
        "<4sHHHHIIQQ92s",
        header,
        0,
        b"PoEx",
        1,
        1,
        header_size,
        count,
        0,
        0,
        total_size,
        128,
        b"\x00" * 92,
    )
    record = bytearray(128)
    struct.pack_into(
        "<48sHHIQQQ32s16s",
        record,
        0,
        b"entry",
        1,  # CuEx member
        1,
        0,
        member_offset,
        len(member),
        0,
        hashlib.sha256(member).digest(),
        b"\x00" * 16,
    )
    return bytes(header) + bytes(record) + member


def make_cucm(name: str = "cmd", description: str = "test command") -> bytes:
    return cuco.build_cucm(
        name,
        description,
        {"x86_64": make_cuex(), "aarch64": make_cuex()},
    )


def _png_chunk(chunk_type: bytes, payload: bytes) -> bytes:
    return (
        struct.pack(">I", len(payload))
        + chunk_type
        + payload
        + struct.pack(">I", zlib.crc32(chunk_type + payload) & 0xFFFFFFFF)
    )


def make_png(size: int = 32, width: int | None = None, height: int | None = None,
             color_type: int = 6) -> bytes:
    """Create a valid 8-bit PNG of the requested dimensions."""
    width = size if width is None else width
    height = size if height is None else height
    channels = 4 if color_type == 6 else 3
    raw = bytearray()
    for _ in range(height):
        raw.append(0)  # filter type 0
        raw.extend(b"\x10\x20\x30" if channels == 3 else b"\x10\x20\x30\xff")
        raw.extend(b"\x00" * (channels * (width - 1)))
    ihdr = struct.pack(">IIBBBBB", width, height, 8, color_type, 0, 0, 0)
    return (
        PNG_SIGNATURE
        + _png_chunk(b"IHDR", ihdr)
        + _png_chunk(b"IDAT", zlib.compress(bytes(raw)))
        + _png_chunk(b"IEND", b"")
    )


def make_icons() -> dict[int, bytes]:
    return {size: make_png(size) for size in (32, 64, 128)}


def make_cupk(
    belonging: str = "app",
    version: str = "1.0.0",
    rely="",
    prog: dict[str, bytes] | None = None,
    auto: dict[str, bytes] | None = None,
    icon: dict[int, bytes] | None = None,
    arch: str = "all",
    description: str = "",
) -> bytes:
    if prog is None:
        prog = {f"{belonging}.cucm": make_cucm(belonging)}
    return cuco.build_cupk(
        belonging,
        arch,
        version,
        rely,
        prog,
        auto,
        icon,
        description,
    )
