"""MXA v1.0 archive writer.

The writer buffers the whole archive in memory.  That keeps canonical CBOR,
offset backfilling, and the self-referential manifest hash straightforward and
makes byte-identical output easy to reason about.  Streaming writes would be a
worthwhile future optimisation for very large archives.
"""

from __future__ import annotations

import os
import stat as stat_module
import tempfile
from dataclasses import dataclass, field
from typing import Any, Iterable, Mapping

from . import cbor
from . import format as fmt
from .errors import MxaError, MxaFormatError

__all__ = [
    "SourceMember",
    "DEFAULT_BLOCK_SIZE",
    "build_archive",
    "create_archive",
    "create_from_directory",
]

#: Default uncompressed target size for a block (64 KiB).
DEFAULT_BLOCK_SIZE = 64 * 1024

#: Default producer identifier written to Header.tool.
TOOL_ID = "mxa-py/1.0"

#: Payload convention from the probe section of the specification.
PROBE_MAGIC_MEMBER = "root/magic"

_MAX_U32 = 0xFFFFFFFF


@dataclass
class SourceMember:
    """A member to store: path, bytes, and optional metadata fields."""

    path: str
    data: bytes
    mime: str | None = None
    mtime: str | None = None
    mode: int | None = None


@dataclass
class _BlockPlan:
    payload: bytes
    algo: int
    flags: int
    ulen: int
    hash: str
    offset: int = field(default=0, compare=False)

    def as_index_entry(self, block_id: int) -> dict[str, Any]:
        return {
            "id": block_id,
            "offset": self.offset,
            "clen": fmt.BLOCK_HEADER_SIZE + len(self.payload),
            "ulen": self.ulen,
            "hash": self.hash,
        }


# ---------------------------------------------------------------------------
# Input normalisation and block planning
# ---------------------------------------------------------------------------


def _as_bytes(value: object, path: object) -> bytes:
    if isinstance(value, bytes):
        return value
    if isinstance(value, (bytearray, memoryview)):
        return bytes(value)
    raise TypeError(
        f"data for member {path!r} must be bytes-like, "
        f"not {type(value).__name__}"
    )


def _normalise_members(
    members: Mapping[str, bytes] | Iterable[SourceMember | tuple[str, bytes]],
) -> list[SourceMember]:
    if isinstance(members, Mapping):
        raw_members = list(members.items())
    else:
        raw_members = list(members)

    result: list[SourceMember] = []
    for entry in raw_members:
        if isinstance(entry, SourceMember):
            member = SourceMember(
                entry.path,
                _as_bytes(entry.data, entry.path),
                entry.mime,
                entry.mtime,
                entry.mode,
            )
        elif isinstance(entry, tuple) and len(entry) == 2:
            member = SourceMember(entry[0], _as_bytes(entry[1], entry[0]))
        else:
            raise TypeError(
                "members must be a mapping or an iterable of "
                "SourceMember/(path, data) pairs"
            )
        fmt.validate_member_path(member.path)
        if member.mime is not None and not isinstance(member.mime, str):
            raise MxaFormatError(f"mime for {member.path!r} must be a string")
        if member.mtime is not None and not isinstance(member.mtime, str):
            raise MxaFormatError(f"mtime for {member.path!r} must be a string")
        if member.mode is not None and not fmt.is_uint(member.mode):
            raise MxaFormatError(f"mode for {member.path!r} must be an unsigned int")
        result.append(member)

    # Section 6.3: byte-wise ascending order of UTF-8 path bytes.
    result.sort(key=lambda m: m.path.encode("utf-8"))
    for previous, current in zip(result, result[1:]):
        if previous.path.encode("utf-8") == current.path.encode("utf-8"):
            raise MxaFormatError(f"duplicate member path {current.path!r}")
    return result


def _plan_blocks(
    members: list[SourceMember],
    *,
    compression: int,
    level: int | None,
    block_size: int,
) -> tuple[list[dict[str, Any]], list[_BlockPlan]]:
    metadata_members: list[dict[str, Any]] = []
    blocks: list[_BlockPlan] = []

    for member in members:
        data = member.data
        block_ids: list[int] = []

        if member.path == PROBE_MAGIC_MEMBER and data:
            # Keep the probe magic in one uncompressed, page-aligned block so
            # a prober can read it with a seek and no decompression (section
            # 10 step 4b).  This deliberately overrides the compression
            # setting for this one member.
            if len(data) > _MAX_U32:
                raise MxaFormatError(
                    f"{PROBE_MAGIC_MEMBER} is larger than one block can hold"
                )
            block = _BlockPlan(
                payload=data,
                algo=fmt.ALGO_RAW,
                flags=fmt.BLOCK_FLAG_MMAP_OK,
                ulen=len(data),
                hash=fmt.digest_hex(data),
            )
            block_ids.append(len(blocks))
            blocks.append(block)
        else:
            for start in range(0, len(data), block_size):
                chunk = data[start : start + block_size]
                algo = compression
                payload = chunk
                if algo != fmt.ALGO_RAW:
                    candidate = fmt.compress_payload(algo, chunk, level)
                    if len(candidate) < len(chunk):
                        payload = candidate
                    else:
                        algo = fmt.ALGO_RAW
                if len(payload) > _MAX_U32:
                    raise MxaFormatError("compressed block exceeds u32 length limit")
                block_ids.append(len(blocks))
                blocks.append(
                    _BlockPlan(
                        payload=payload,
                        algo=algo,
                        flags=0,
                        ulen=len(chunk),
                        hash=fmt.digest_hex(chunk),
                    )
                )

        entry: dict[str, Any] = {
            "path": member.path,
            "size": len(data),
            "hash": fmt.digest_hex(data),
            "blocks": block_ids,
        }
        if member.mime is not None:
            entry["mime"] = member.mime
        if member.mtime is not None:
            entry["mtime"] = member.mtime
        if member.mode is not None:
            entry["mode"] = member.mode
        metadata_members.append(entry)

    return metadata_members, blocks


# ---------------------------------------------------------------------------
# Container assembly
# ---------------------------------------------------------------------------


def _place_blocks(blocks: list[_BlockPlan], data_offset: int) -> int:
    cursor = data_offset
    for block in blocks:
        alignment = (
            fmt.MMAP_ALIGNMENT
            if block.flags & fmt.BLOCK_FLAG_MMAP_OK
            else 1
        )
        cursor = fmt.align_up(cursor, alignment)
        block.offset = cursor
        cursor += fmt.BLOCK_HEADER_SIZE + len(block.payload)
    return cursor


def _assemble(
    *,
    members: list[dict[str, Any]],
    blocks: list[_BlockPlan],
    hash_algo: str = fmt.HASH_ALGO_SHA256,
    comp_algo: str = "zstd",
    enc_algo: str | None = None,
    created: str | None = None,
    tool: str = TOOL_ID,
    canonical: bool = True,
    feature_flags: int = 0,
    custom: Any = None,
) -> bytes:
    """Lay out and serialise a container.

    ``members`` are metadata member maps (already in the desired order) and
    ``blocks`` are already-compressed block plans.  This low-level helper is
    shared by the public builder and by tests that construct deliberately
    non-conforming containers.
    """
    if created is None:
        created = fmt.now_iso()
    if not isinstance(created, str) or not isinstance(tool, str):
        raise MxaFormatError("created and tool must be text strings")

    metadata_obj: dict[str, Any] = {"files": members}
    if custom is not None:
        metadata_obj["custom"] = custom
    metadata_bytes = cbor.dumps(metadata_obj, canonical=canonical)

    flags = feature_flags
    if canonical:
        flags |= fmt.FLAG_CANONICAL_CBOR

    metadata_offset = 0
    data_offset = 0
    index_offset = 0
    index_bytes = b""
    header_bytes = b""
    header_length_guess = 0

    # Header length depends on offsets encoded inside the header, and those
    # offsets depend on the header length.  Iterate to a fixed point.
    for _ in range(128):
        metadata_offset = fmt.FIXED_HEADER_SIZE + header_length_guess
        data_offset = fmt.align_up(
            metadata_offset + len(metadata_bytes), fmt.DATA_ALIGNMENT
        )
        index_offset = _place_blocks(blocks, data_offset)

        index_obj = {
            "hash_algo": hash_algo,
            "blocks": [
                block.as_index_entry(block_id)
                for block_id, block in enumerate(blocks)
            ],
        }
        index_bytes = cbor.dumps(index_obj, canonical=canonical)

        header_obj = {
            "hash_algo": hash_algo,
            "comp_algo": comp_algo,
            "enc_algo": enc_algo,
            "meta_offset": metadata_offset,
            "meta_length": len(metadata_bytes),
            "data_offset": data_offset,
            "index_offset": index_offset,
            "index_length": len(index_bytes),
            "created": created,
            "tool": tool,
        }
        header_bytes = cbor.dumps(header_obj, canonical=canonical)

        if len(header_bytes) == header_length_guess:
            break
        header_length_guess = len(header_bytes)
    else:  # pragma: no cover - should be unreachable for sane inputs
        raise MxaError("header layout did not converge")

    fixed_header = fmt.FIXED_HEADER_STRUCT.pack(
        fmt.MAGIC,
        fmt.VERSION,
        flags,
        fmt.FIXED_HEADER_SIZE,
        len(header_bytes),
        data_offset,
        index_offset,
    )

    output = bytearray()
    output += fixed_header
    output += header_bytes
    if len(output) != metadata_offset:  # pragma: no cover - invariant
        raise AssertionError("header length and metadata offset disagree")
    output += metadata_bytes
    if len(output) > data_offset:  # pragma: no cover - invariant
        raise AssertionError("metadata overruns data offset")
    output += b"\0" * (data_offset - len(output))

    for block in blocks:
        if len(output) > block.offset:  # pragma: no cover - invariant
            raise AssertionError("block offsets are not monotonic")
        output += b"\0" * (block.offset - len(output))
        output += fmt.BLOCK_HEADER_STRUCT.pack(
            len(block.payload), block.algo, block.flags, 0
        )
        output += block.payload
    if len(output) != index_offset:  # pragma: no cover - invariant
        raise AssertionError("block region does not end at index offset")
    output += index_bytes

    block_region = bytes(output[data_offset:index_offset])
    digest = fmt.manifest_sha256(
        [fixed_header, header_bytes, metadata_bytes, block_region, index_bytes],
        index_offset=index_offset,
        index_length=len(index_bytes),
        signature_offset=0,
    )
    output += fmt.FOOTER_STRUCT.pack(
        index_offset, len(index_bytes), digest, 0, fmt.MAGIC_END
    )
    return bytes(output)


# ---------------------------------------------------------------------------
# Public API
# ---------------------------------------------------------------------------


def build_archive(
    members: Mapping[str, bytes] | Iterable[SourceMember | tuple[str, bytes]],
    *,
    compression: str = "zstd",
    level: int | None = None,
    block_size: int = DEFAULT_BLOCK_SIZE,
    created: str | None = None,
    tool: str = TOOL_ID,
    canonical: bool = True,
    custom: Any = None,
) -> bytes:
    """Build an MXA container in memory and return its bytes."""
    if not isinstance(block_size, int) or block_size <= 0 or block_size > _MAX_U32:
        raise MxaFormatError(
            f"block_size must be in 1..{_MAX_U32}, got {block_size!r}"
        )
    compression_id = fmt.compression_id(compression)
    if compression_id == fmt.ALGO_ZSTD and not fmt.zstd_available():
        raise MxaError(
            "zstd compression requested but unavailable; use compression='none' "
            "or install the 'zstandard' package"
        )

    normalised = _normalise_members(members)
    metadata_members, blocks = _plan_blocks(
        normalised,
        compression=compression_id,
        level=level,
        block_size=block_size,
    )
    return _assemble(
        members=metadata_members,
        blocks=blocks,
        comp_algo=fmt.compression_name(compression_id),
        created=created,
        tool=tool,
        canonical=canonical,
        custom=custom,
    )


def _atomic_write(path: str, data: bytes) -> None:
    directory = os.path.dirname(os.path.abspath(path)) or "."
    descriptor, temporary = tempfile.mkstemp(
        prefix=".mxa-", suffix=".tmp", dir=directory
    )
    try:
        with os.fdopen(descriptor, "wb") as stream:
            stream.write(data)
            stream.flush()
            os.fsync(stream.fileno())
        os.replace(temporary, path)
    except BaseException:
        try:
            os.unlink(temporary)
        except OSError:
            pass
        raise


def create_archive(
    output: str | os.PathLike[str],
    members: Mapping[str, bytes] | Iterable[SourceMember | tuple[str, bytes]],
    **kwargs: Any,
) -> None:
    """Build an archive and write it atomically to *output*."""
    data = build_archive(members, **kwargs)
    _atomic_write(os.fspath(output), data)


def create_from_directory(
    output: str | os.PathLike[str],
    source: str | os.PathLike[str],
    *,
    prefix: str = "",
    compression: str = "zstd",
    level: int | None = None,
    block_size: int = DEFAULT_BLOCK_SIZE,
    created: str | None = None,
    tool: str = TOOL_ID,
    canonical: bool = True,
    custom: Any = None,
    mtime: str = "none",
    mode: str = "none",
    follow_symlinks: bool = False,
) -> None:
    """Pack every regular file under *source* into an MXA archive.

    ``mtime``/``mode`` may be ``"none"`` (omit, the reproducible default) or
    ``"source"`` (copy from the filesystem).  Symlinks are skipped unless
    *follow_symlinks* is true.
    """
    if mtime not in ("none", "source"):
        raise MxaFormatError("mtime must be 'none' or 'source'")
    if mode not in ("none", "source"):
        raise MxaFormatError("mode must be 'none' or 'source'")
    if not os.path.isdir(source):
        raise MxaFormatError(f"source directory does not exist: {source}")

    prefix = prefix.rstrip("/")
    if prefix:
        fmt.validate_member_path(prefix)

    collected: list[SourceMember] = []
    for directory, dirnames, filenames in os.walk(
        source, followlinks=follow_symlinks
    ):
        dirnames.sort()
        filenames.sort()
        for filename in filenames:
            full_path = os.path.join(directory, filename)
            if os.path.islink(full_path) and not follow_symlinks:
                continue
            if not os.path.isfile(full_path):
                continue
            relative = os.path.relpath(full_path, source).replace(os.sep, "/")
            member_path = f"{prefix}/{relative}" if prefix else relative
            with open(full_path, "rb") as stream:
                data = stream.read()
            file_stat = os.stat(full_path)
            collected.append(
                SourceMember(
                    path=member_path,
                    data=data,
                    mtime=(
                        fmt.iso_from_timestamp(file_stat.st_mtime)
                        if mtime == "source"
                        else None
                    ),
                    mode=(
                        stat_module.S_IMODE(file_stat.st_mode)
                        if mode == "source"
                        else None
                    ),
                )
            )

    create_archive(
        output,
        collected,
        compression=compression,
        level=level,
        block_size=block_size,
        created=created,
        tool=tool,
        canonical=canonical,
        custom=custom,
    )
