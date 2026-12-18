"""CuIc v1 — icon archive (``.cuic``).

Layout::

    32x32.png      required, exactly 32x32
    64x64.png      required, exactly 64x64
    128x128.png    required, exactly 128x128
    meta           optional key=value text

The reader validates the PNG signature, every chunk CRC, and the IHDR
dimensions before accepting an icon.  PNG must be 8-bit RGB or RGBA and
non-interlaced or Adam7, as required by ``docs/formats/CUIC.md``.
"""

from __future__ import annotations

import struct
import zlib
from typing import Any

from .errors import CucoError, CuicError
from .mxautil import build_mxa, open_mxa, validate_text

__all__ = [
    "PNG_SIGNATURE",
    "RGBA_MAGIC",
    "ICON_SIZES",
    "build_cuic",
    "parse_cuic",
    "parse_cuic_rgba",
    "validate_png",
    "validate_rgba",
]

PNG_SIGNATURE = b"\x89PNG\r\n\x1a\n"
RGBA_MAGIC = 0x52495543  # 'CUIR'
RGBA_HEADER_SIZE = 16
ICON_SIZES = (32, 64, 128)
_ICON_MEMBERS = {size: f"{size}x{size}.png" for size in ICON_SIZES}
_RGBA_MEMBERS = {size: f"{size}x{size}.rgba" for size in ICON_SIZES}
_MEMBER_SIZES = {member: size for size, member in _ICON_MEMBERS.items()}
_MEMBER_SIZES.update({member: size for size, member in _RGBA_MEMBERS.items()})

#: Upper bound on a single PNG chunk payload, to reject absurd length fields.
_MAX_CHUNK_LENGTH = 64 * 1024 * 1024


def validate_png(blob: bytes, expected_size: int, label: str = "PNG") -> bytes:
    """Validate a PNG and return it unchanged.

    Checks the signature, chunk structure, every CRC, IHDR dimensions,
    colour type, bit depth, and interlace method.  Raises :class:`CuicError`
    with a precise message on the first violation.
    """
    if not isinstance(blob, (bytes, bytearray, memoryview)):
        raise CuicError(f"{label} must be bytes, got {type(blob).__name__}")
    data = bytes(blob)
    if len(data) < len(PNG_SIGNATURE) + 25:
        raise CuicError(f"{label} is too short to be a PNG")
    if data[:8] != PNG_SIGNATURE:
        raise CuicError(f"{label} does not start with the PNG signature")

    position = 8
    first_chunk = True
    saw_idat = False
    saw_iend = False
    width = height = bit_depth = color_type = interlace = None

    while position < len(data):
        if len(data) - position < 8:
            raise CuicError(f"{label} ends inside a PNG chunk header")
        length = struct.unpack_from(">I", data, position)[0]
        chunk_type = data[position + 4 : position + 8]
        if length > _MAX_CHUNK_LENGTH:
            raise CuicError(f"{label} has an oversized PNG chunk ({length} bytes)")
        chunk_start = position + 8
        chunk_end = chunk_start + length
        crc_end = chunk_end + 4
        if crc_end > len(data):
            raise CuicError(f"{label} has a truncated PNG chunk")
        if not all(65 <= byte <= 90 or 97 <= byte <= 122 for byte in chunk_type):
            raise CuicError(f"{label} has an invalid PNG chunk type {chunk_type!r}")
        payload = data[chunk_start:chunk_end]
        stored_crc = struct.unpack_from(">I", data, chunk_end)[0]
        actual_crc = zlib.crc32(chunk_type + payload) & 0xFFFFFFFF
        if stored_crc != actual_crc:
            raise CuicError(
                f"{label} chunk {chunk_type.decode('ascii')} has a bad CRC "
                f"(stored {stored_crc:08x}, computed {actual_crc:08x})"
            )

        if first_chunk:
            if chunk_type != b"IHDR":
                raise CuicError(f"{label} first PNG chunk is not IHDR")
            if length != 13:
                raise CuicError(f"{label} IHDR must be 13 bytes, got {length}")
            (
                width,
                height,
                bit_depth,
                color_type,
                compression,
                filter_method,
                interlace,
            ) = struct.unpack(">IIBBBBB", payload)
            first_chunk = False
        elif chunk_type == b"IHDR":
            raise CuicError(f"{label} contains a duplicate IHDR chunk")

        if chunk_type == b"IDAT":
            saw_idat = True
        if chunk_type == b"IEND":
            if length != 0:
                raise CuicError(f"{label} IEND chunk must be empty")
            saw_iend = True
            position = crc_end
            break
        position = crc_end

    if first_chunk:
        raise CuicError(f"{label} has no IHDR chunk")
    if not saw_idat:
        raise CuicError(f"{label} has no IDAT chunk")
    if not saw_iend:
        raise CuicError(f"{label} has no IEND chunk")
    if position != len(data):
        raise CuicError(f"{label} has trailing bytes after IEND")
    assert width is not None and height is not None
    if (width, height) != (expected_size, expected_size):
        raise CuicError(
            f"{label} is {width}x{height}; exactly "
            f"{expected_size}x{expected_size} is required"
        )
    if bit_depth != 8:
        raise CuicError(f"{label} bit depth is {bit_depth}; only 8 is supported")
    if color_type not in (2, 6):
        raise CuicError(
            f"{label} colour type is {color_type}; only RGB (2) or RGBA (6) is supported"
        )
    ihdr = data[16:29]
    compression_method = ihdr[10]
    filter_method = ihdr[11]
    if compression_method != 0:
        raise CuicError(f"{label} uses unsupported PNG compression method {compression_method}")
    if filter_method != 0:
        raise CuicError(f"{label} uses unsupported PNG filter method {filter_method}")
    if interlace not in (0, 1):
        raise CuicError(f"{label} uses unsupported PNG interlace method {interlace}")
    return data


def pack_rgba(size: int, pixels: bytes) -> bytes:
    """Return a ``CUIR`` raw-RGBA member for a square icon."""
    if len(pixels) != size * size * 4:
        raise CuicError(
            f"raw RGBA icon is {len(pixels)} bytes, expected {size * size * 4}")
    return struct.pack("<IHHII", RGBA_MAGIC, 1, RGBA_HEADER_SIZE, size, size) + \
        pixels


def validate_rgba(blob: bytes, expected_size: int,
                  label: str = "RGBA") -> bytes:
    """Validate a kernel-facing ``CUIR`` raw-RGBA icon member."""
    if not isinstance(blob, (bytes, bytearray, memoryview)):
        raise CuicError(f"{label} must be bytes")
    data = bytes(blob)
    if len(data) < RGBA_HEADER_SIZE:
        raise CuicError(f"{label} is truncated")
    magic, version, header_size, width, height = struct.unpack_from(
        "<IHHII", data, 0)
    if magic != RGBA_MAGIC:
        raise CuicError(f"{label} has a bad CUIR magic")
    if version != 1 or header_size != RGBA_HEADER_SIZE:
        raise CuicError(f"{label} has an unsupported CUIR header")
    if (width, height) != (expected_size, expected_size):
        raise CuicError(
            f"{label} is {width}x{height}; expected "
            f"{expected_size}x{expected_size}")
    if len(data) != RGBA_HEADER_SIZE + width * height * 4:
        raise CuicError(f"{label} pixel data has the wrong length")
    return data


def _normalise_sizes(pngs: Any) -> dict[int, bytes]:
    if not isinstance(pngs, dict):
        raise CucoError(f"pngs must be a dict of size -> PNG bytes, got {type(pngs).__name__}")
    normalised: dict[int, bytes] = {}
    for key, value in pngs.items():
        if isinstance(key, bool) or not isinstance(key, (int, str)):
            raise CucoError(f"CuIc size key {key!r} must be an int or digit string")
        try:
            size = int(key)
        except (TypeError, ValueError) as exc:
            raise CucoError(f"CuIc size key {key!r} is not an integer") from exc
        if size not in ICON_SIZES:
            raise CucoError(
                f"CuIc size {size} is not supported; expected one of "
                f"{', '.join(map(str, ICON_SIZES))}"
            )
        if size in normalised:
            raise CucoError(f"CuIc size {size} was supplied more than once")
        if not isinstance(value, (bytes, bytearray, memoryview)):
            raise CucoError(f"CuIc {size}x{size} icon must be bytes")
        normalised[size] = validate_png(bytes(value), size, f"icon {size}x{size}")
    missing = [size for size in ICON_SIZES if size not in normalised]
    if missing:
        raise CucoError(
            "CuIc v1 requires all three icons; missing "
            + ", ".join(f"{size}x{size}" for size in missing)
        )
    return normalised


def build_cuic(pngs: dict[int, bytes],
               rgba: dict[int, bytes] | None = None) -> bytes:
    """Build a CuIc from ``{32: png, 64: png, 128: png}``.

    ``rgba`` optionally supplies raw ``CUIR`` pixel members (``{32: bytes}``)
    that a kernel without a PNG decoder can draw directly.  The PNG members
    remain mandatory for interchange.
    """
    icons = _normalise_sizes(pngs)
    members = {_ICON_MEMBERS[size]: icons[size] for size in ICON_SIZES}
    for raw_size, payload in (rgba or {}).items():
        size = int(raw_size)
        if size not in ICON_SIZES:
            raise CuicError(f"CuIc raw RGBA size {size} is not supported")
        members[_RGBA_MEMBERS[size]] = validate_rgba(
            payload, size, f"raw icon {size}x{size}")
    return build_mxa(members)


def parse_cuic(blob_or_path: Any) -> dict[int, bytes]:
    """Parse and validate a CuIc container, returning ``{size: PNG bytes}``.

    Optional ``NNxNN.rgba`` members are validated too; use
    :func:`parse_cuic_rgba` to read them.
    """
    try:
        with open_mxa(blob_or_path) as reader:
            reader.verify()
            paths = [member.path for member in reader.members]
            allowed = set(_MEMBER_SIZES) | {"meta"}
            unknown = sorted(set(paths) - allowed)
            if unknown:
                raise CuicError(f"unexpected CuIc member(s): {', '.join(unknown)}")
            icons: dict[int, bytes] = {}
            for size in ICON_SIZES:
                member = _ICON_MEMBERS[size]
                if member not in paths:
                    raise CuicError(f"CuIc is missing required member {member!r}")
                payload = reader.read_member(member)
                icons[size] = validate_png(payload, size, f"CuIc member {member}")
                raw_member = _RGBA_MEMBERS[size]
                if raw_member in paths:
                    validate_rgba(reader.read_member(raw_member), size,
                                  f"CuIc member {raw_member}")
            if "meta" in paths:
                text = reader.read_member("meta").decode("utf-8", "strict")
                validate_text(text, "CuIc meta", allow_empty=True)
            return icons
    except UnicodeDecodeError as exc:
        raise CuicError(f"CuIc member meta is not valid UTF-8: {exc}") from exc
    except CucoError:
        raise
    except Exception as exc:  # MXA errors surfaced by the reader
        raise CuicError(f"invalid CuIc container: {exc}") from exc


def parse_cuic_rgba(blob_or_path: Any) -> dict[int, bytes]:
    """Return the optional raw ``CUIR`` members of a CuIc container."""
    result: dict[int, bytes] = {}
    try:
        with open_mxa(blob_or_path) as reader:
            reader.verify()
            paths = {member.path for member in reader.members}
            for size in ICON_SIZES:
                member = _RGBA_MEMBERS[size]
                if member in paths:
                    result[size] = validate_rgba(
                        reader.read_member(member), size,
                        f"CuIc member {member}")
            return result
    except CucoError:
        raise
    except Exception as exc:
        raise CuicError(f"invalid CuIc container: {exc}") from exc
