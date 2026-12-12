"""On-disk constants, structures, and primitive helpers for MXA v1.0."""

from __future__ import annotations

import hashlib
import lzma
import os
import struct
import zlib
from dataclasses import dataclass
from datetime import datetime, timezone

from .errors import MxaFormatError, MxaIntegrityError, MxaUnsupportedError

# ---------------------------------------------------------------------------
# Fixed sizes and magic values
# ---------------------------------------------------------------------------

MAGIC = b"MXA\0\0\0\0\0"
MAGIC_END = b"MXAEND\0\0"
VERSION = 1

FIXED_HEADER_SIZE = 40
FOOTER_SIZE = 64
BLOCK_HEADER_SIZE = 8

#: magic(8) version(u16) feature_flags(u16) header_offset(u32)
#: header_length(u64) first_block_offset(u64) index_offset_fast(u64)
FIXED_HEADER_STRUCT = struct.Struct("<8sHHIQQQ")

#: length(u32) algo_id(u8) block_flags(u8) reserved(u16)
BLOCK_HEADER_STRUCT = struct.Struct("<IBBH")

#: index_offset(u64) index_length(u64) manifest_sha256(32s)
#: signature_offset(u64) magic(8s)
FOOTER_STRUCT = struct.Struct("<QQ32sQ8s")

assert FIXED_HEADER_STRUCT.size == FIXED_HEADER_SIZE
assert BLOCK_HEADER_STRUCT.size == BLOCK_HEADER_SIZE
assert FOOTER_STRUCT.size == FOOTER_SIZE

# ---------------------------------------------------------------------------
# Feature flags (fixed header) and block flags
# ---------------------------------------------------------------------------

FLAG_ENCRYPTED = 1 << 0
FLAG_SIGNED = 1 << 1
FLAG_MULTIVOLUME = 1 << 2
FLAG_CANONICAL_CBOR = 1 << 3
KNOWN_FEATURE_FLAGS = 0xF

FEATURE_FLAG_NAMES = {
    FLAG_ENCRYPTED: "ENCRYPTED",
    FLAG_SIGNED: "SIGNED",
    FLAG_MULTIVOLUME: "MULTIVOLUME",
    FLAG_CANONICAL_CBOR: "CANONICAL_CBOR",
}

BLOCK_FLAG_MMAP_OK = 1 << 0
BLOCK_FLAG_ENCRYPTED = 1 << 1
KNOWN_BLOCK_FLAGS = 0x3

#: MMAP_OK blocks must start at this alignment.
MMAP_ALIGNMENT = 4096

#: Default start-of-data alignment used by the writer.  Not required by the
#: spec for blocks that are not MMAP_OK, but it makes the first block
#: mmap-friendly and matches the worked example in the specification.
DATA_ALIGNMENT = 4096

# ---------------------------------------------------------------------------
# Hash / compression algorithms
# ---------------------------------------------------------------------------

HASH_ALGO_SHA256 = "sha256"
HASH_LENGTHS = {HASH_ALGO_SHA256: 32}

ALGO_RAW = 0
ALGO_ZSTD = 1
ALGO_DEFLATE = 2
ALGO_LZMA = 3

ALGO_NAMES = {
    ALGO_RAW: "raw",
    ALGO_ZSTD: "zstd",
    ALGO_DEFLATE: "deflate",
    ALGO_LZMA: "lzma",
}

#: Names accepted for Header.comp_algo and on the command line.  "none" and
#: "store" are user-facing aliases for the spec's "Raw" algorithm.
COMPRESSION_IDS = {
    "raw": ALGO_RAW,
    "none": ALGO_RAW,
    "store": ALGO_RAW,
    "zstd": ALGO_ZSTD,
    "deflate": ALGO_DEFLATE,
    "zlib": ALGO_DEFLATE,
    "lzma": ALGO_LZMA,
    "xz": ALGO_LZMA,
}

DEFAULT_LEVELS = {ALGO_ZSTD: 3, ALGO_DEFLATE: 6, ALGO_LZMA: 6}

# zstd is available in the Python 3.14 standard library.  Fall back to the
# optional ``zstandard`` package so the reference implementation still works
# on older interpreters.
try:  # pragma: no cover - exercised implicitly on 3.14
    from compression import zstd as _zstd_stdlib

    _ZSTD = _zstd_stdlib
    _ZSTD_IS_STDLIB = True
except ImportError:  # pragma: no cover - depends on interpreter version
    _ZSTD = None
    _ZSTD_IS_STDLIB = False
    try:
        import zstandard as _zstandard  # type: ignore[import-not-found]

        _ZSTD = _zstandard
    except ImportError:
        _ZSTD = None


def zstd_available() -> bool:
    return _ZSTD is not None


# ---------------------------------------------------------------------------
# Dataclasses mirroring on-disk structures
# ---------------------------------------------------------------------------


@dataclass(frozen=True)
class FixedHeader:
    magic: bytes
    version: int
    feature_flags: int
    header_offset: int
    header_length: int
    first_block_offset: int
    index_offset_fast: int


@dataclass(frozen=True)
class Footer:
    index_offset: int
    index_length: int
    manifest_sha256: bytes
    signature_offset: int
    magic: bytes


@dataclass(frozen=True)
class BlockEntry:
    id: int
    offset: int
    clen: int
    ulen: int
    hash: str


@dataclass(frozen=True)
class Member:
    path: str
    size: int
    hash: str
    blocks: tuple[int, ...]
    mime: str | None = None
    mtime: str | None = None
    mode: int | None = None


# ---------------------------------------------------------------------------
# Small helpers
# ---------------------------------------------------------------------------


def is_uint(value: object) -> bool:
    """True for non-negative ints, excluding bool (a subclass of int)."""
    return isinstance(value, int) and not isinstance(value, bool) and value >= 0


def align_up(value: int, alignment: int) -> int:
    if alignment <= 1:
        return value
    return (value + alignment - 1) // alignment * alignment


def now_iso() -> str:
    """Current UTC time as ISO 8601 with a trailing ``Z``, second precision."""
    return (
        datetime.now(timezone.utc)
        .replace(microsecond=0)
        .isoformat()
        .replace("+00:00", "Z")
    )


def iso_from_timestamp(timestamp: float) -> str:
    return (
        datetime.fromtimestamp(timestamp, timezone.utc)
        .replace(microsecond=0)
        .isoformat()
        .replace("+00:00", "Z")
    )


def read_exact(fileobj, count: int) -> bytes:
    data = fileobj.read(count)
    if len(data) != count:
        raise MxaFormatError(
            f"unexpected end of file: wanted {count} byte(s), got {len(data)}"
        )
    return data


def compression_id(name: str) -> int:
    try:
        return COMPRESSION_IDS[name.lower()]
    except (AttributeError, KeyError):
        supported = ", ".join(sorted(COMPRESSION_IDS))
        raise MxaUnsupportedError(
            f"unknown compression algorithm {name!r} (choose from {supported})"
        ) from None


def compression_name(algo_id: int) -> str:
    try:
        return ALGO_NAMES[algo_id]
    except KeyError:
        raise MxaUnsupportedError(f"unknown algo_id {algo_id}") from None


def digest_hex(data: bytes, hash_algo: str = HASH_ALGO_SHA256) -> str:
    if hash_algo != HASH_ALGO_SHA256:
        raise MxaUnsupportedError(f"unsupported hash algorithm {hash_algo!r}")
    return hashlib.sha256(data).hexdigest()


def validate_hash_hex(value: object, hash_algo: str) -> str:
    """Validate and normalise a hex hash string from metadata/index."""
    expected = HASH_LENGTHS.get(hash_algo)
    if expected is None:
        raise MxaUnsupportedError(f"unsupported hash algorithm {hash_algo!r}")
    if not isinstance(value, str):
        raise MxaFormatError("hash must be a text string")
    if len(value) != expected * 2:
        raise MxaFormatError(
            f"{hash_algo} hash must be {expected * 2} hex characters, "
            f"got {len(value)}"
        )
    if any(character not in "0123456789abcdefABCDEF" for character in value):
        raise MxaFormatError("hash contains non-hexadecimal characters")
    return value.lower()


# ---------------------------------------------------------------------------
# Member paths
# ---------------------------------------------------------------------------

MAX_PATH_BYTES = 4096


def validate_member_path(path: object) -> bytes:
    """Validate a member path per MXA section 6.4 and return its UTF-8 bytes.

    NUL is rejected as an extraction-safety measure (it cannot be represented
    in a C path and is never useful).  Backslashes are *not* rejected: the
    specification defines ``/`` as the separator and treats other characters
    literally; extraction performs a containment check so that platform
    separator interpretation cannot escape the destination directory.
    """
    if not isinstance(path, str):
        raise MxaFormatError("member path must be a text string")
    if "\x00" in path:
        raise MxaFormatError("member path must not contain NUL")
    try:
        raw = path.encode("utf-8")
    except UnicodeEncodeError as exc:
        raise MxaFormatError(f"member path is not valid UTF-8: {exc}") from None
    if not raw:
        raise MxaFormatError("member path must not be empty")
    if len(raw) > MAX_PATH_BYTES:
        raise MxaFormatError(
            f"member path is {len(raw)} bytes; maximum is {MAX_PATH_BYTES}"
        )
    if path.startswith("/"):
        raise MxaFormatError(f"member path {path!r} must be relative")
    for segment in path.split("/"):
        if segment == "":
            raise MxaFormatError(f"member path {path!r} contains an empty segment")
        if segment in (".", ".."):
            raise MxaFormatError(
                f"member path {path!r} contains a {segment!r} segment"
            )
    return raw


#: Windows device names that cannot be used as ordinary path components.
_WINDOWS_RESERVED_NAMES = {
    "CON", "PRN", "AUX", "NUL",
    *(f"COM{i}" for i in range(1, 10)),
    *(f"LPT{i}" for i in range(1, 10)),
}


def _check_host_path_segments(member_path: str) -> None:
    """Reject member paths that a host OS would reinterpret or mangle.

    MXA paths are platform-neutral; extraction must not silently turn one
    member path into a different on-disk path.  On Windows that means
    refusing drive-relative segments (``C:``), device names (``CON``), and
    names with trailing dots or spaces, which Win32 trims.
    """
    if os.name != "nt":
        return
    for segment in member_path.split("/"):
        stem = segment.split(".", 1)[0].upper()
        if (
            ":" in segment
            or stem in _WINDOWS_RESERVED_NAMES
            or segment.endswith(" ")
            or segment.endswith(".")
        ):
            raise MxaFormatError(
                f"member path {member_path!r} cannot be extracted safely on this host"
            )


def safe_member_destination(root: str, member_path: str) -> str:
    """Map *member_path* below *root*, refusing anything that escapes it.

    The path is already expected to be valid per :func:`validate_member_path`.
    This second check defends against host-specific path interpretation
    (Windows drive letters, backslashes, UNC paths, reserved device names).
    """
    _check_host_path_segments(member_path)
    root_abs = os.path.abspath(root)
    # Join segment by segment so a segment that is itself an absolute path or
    # drive specification is still checked for containment below.
    destination = os.path.join(root_abs, *member_path.split("/"))
    destination_abs = os.path.abspath(destination)
    try:
        common = os.path.commonpath([root_abs, destination_abs])
    except ValueError as exc:  # different drives on Windows
        raise MxaFormatError(
            f"member path {member_path!r} escapes the extraction directory"
        ) from exc
    if os.path.normcase(common) != os.path.normcase(root_abs):
        raise MxaFormatError(
            f"member path {member_path!r} escapes the extraction directory"
        )
    if os.path.normcase(destination_abs) == os.path.normcase(root_abs):
        raise MxaFormatError(f"member path {member_path!r} resolves to the root")
    return destination_abs


# ---------------------------------------------------------------------------
# Compression
# ---------------------------------------------------------------------------


def compress_payload(
    algo_id: int, data: bytes, level: int | None = None
) -> bytes:
    """Compress *data* with *algo_id*.  ``ALGO_RAW`` returns it unchanged."""
    if algo_id == ALGO_RAW:
        return data

    if algo_id == ALGO_ZSTD:
        if _ZSTD is None:
            raise MxaUnsupportedError(
                "zstd support requires Python 3.14+ or the 'zstandard' package"
            )
        level = DEFAULT_LEVELS[ALGO_ZSTD] if level is None else level
        try:
            if _ZSTD_IS_STDLIB:
                return _ZSTD.compress(data, level)
            return _ZSTD.ZstdCompressor(level=level).compress(data)
        except Exception as exc:  # pragma: no cover - library errors
            raise MxaIntegrityError(f"zstd compression failed: {exc}") from exc

    if algo_id == ALGO_DEFLATE:
        level = DEFAULT_LEVELS[ALGO_DEFLATE] if level is None else level
        return zlib.compress(data, level)

    if algo_id == ALGO_LZMA:
        level = DEFAULT_LEVELS[ALGO_LZMA] if level is None else level
        return lzma.compress(data, format=lzma.FORMAT_XZ, preset=level)

    raise MxaUnsupportedError(f"compression algo_id {algo_id} is not supported")


def decompress_payload(algo_id: int, blob: bytes, ulen: int) -> bytes:
    """Decompress *blob*, enforcing the declared uncompressed size *ulen*."""
    if algo_id == ALGO_RAW:
        if len(blob) != ulen:
            raise MxaIntegrityError(
                f"raw block holds {len(blob)} bytes but declares ulen={ulen}"
            )
        return bytes(blob)

    if algo_id == ALGO_ZSTD:
        if _ZSTD is None:
            raise MxaUnsupportedError(
                "zstd support requires Python 3.14+ or the 'zstandard' package"
            )
        if _ZSTD_IS_STDLIB and hasattr(_ZSTD, "get_frame_info"):
            try:
                declared = _ZSTD.get_frame_info(blob).decompressed_size
            except Exception as exc:
                raise MxaIntegrityError(f"invalid zstd frame: {exc}") from exc
            if declared and declared != ulen:
                raise MxaIntegrityError(
                    f"zstd frame declares {declared} bytes, index says {ulen}"
                )
        try:
            if _ZSTD_IS_STDLIB:
                out = _ZSTD.decompress(blob)
            else:
                out = _ZSTD.ZstdDecompressor().decompress(
                    blob, max_output_size=ulen
                )
        except Exception as exc:
            raise MxaIntegrityError(f"zstd decompression failed: {exc}") from exc
        if len(out) != ulen:
            raise MxaIntegrityError(
                f"zstd block decompressed to {len(out)} bytes, expected {ulen}"
            )
        return out

    if algo_id == ALGO_DEFLATE:
        decompressor = zlib.decompressobj()
        try:
            out = decompressor.decompress(blob, ulen + 1)
        except zlib.error as exc:
            raise MxaIntegrityError(f"deflate decompression failed: {exc}") from exc
        if decompressor.unconsumed_tail or len(out) > ulen:
            raise MxaIntegrityError("deflate block expands beyond its declared size")
        if decompressor.unused_data:
            raise MxaIntegrityError("trailing bytes after deflate stream")
        if not decompressor.eof:
            raise MxaIntegrityError("truncated deflate stream")
        if len(out) != ulen:
            raise MxaIntegrityError(
                f"deflate block decompressed to {len(out)} bytes, expected {ulen}"
            )
        return out

    if algo_id == ALGO_LZMA:
        decompressor = lzma.LZMADecompressor()
        try:
            out = decompressor.decompress(blob, max_length=ulen + 1)
        except lzma.LZMAError as exc:
            raise MxaIntegrityError(f"lzma decompression failed: {exc}") from exc
        if len(out) > ulen:
            raise MxaIntegrityError("lzma block expands beyond its declared size")
        if not decompressor.eof:
            raise MxaIntegrityError("truncated lzma stream")
        if decompressor.unused_data:
            raise MxaIntegrityError("trailing bytes after lzma stream")
        if len(out) != ulen:
            raise MxaIntegrityError(
                f"lzma block decompressed to {len(out)} bytes, expected {ulen}"
            )
        return out

    raise MxaUnsupportedError(f"compression algo_id {algo_id} is not supported")


# ---------------------------------------------------------------------------
# Manifest hash (MXA section 9.1)
# ---------------------------------------------------------------------------


def footer_prefix(
    index_offset: int, index_length: int, signature_offset: int
) -> bytes:
    """Footer bytes 0x00..0x38 with manifest_sha256 replaced by zeros."""
    return struct.pack("<QQ32sQ", index_offset, index_length, b"\0" * 32,
                       signature_offset)


def manifest_sha256(
    parts,
    *,
    index_offset: int,
    index_length: int,
    signature_offset: int,
) -> bytes:
    """Compute the self-excluding trailer hash over *parts*.

    *parts* must be, in order: fixed header, header CBOR, metadata CBOR,
    the block region (padding included), and index CBOR.  The zeroed footer
    prefix and the footer magic are appended here.
    """
    digest = hashlib.sha256()
    for part in parts:
        digest.update(part)
    digest.update(footer_prefix(index_offset, index_length, signature_offset))
    digest.update(MAGIC_END)
    return digest.digest()
