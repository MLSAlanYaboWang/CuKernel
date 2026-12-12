#!/usr/bin/env python3
"""CuFS v1 reference host formatter, reader, writer and checker.

The on-disk format is specified in ``docs/formats/CUFS.md``.  This module is
dependency-free (Python standard library only) and is deliberately strict
about anything that could lead to unbounded reads or writes.
"""

from __future__ import annotations

import argparse
import hashlib
import os
import struct
import sys
import time
from typing import Optional

MAGIC = b"CuFS\x00\x00\x00\x00"
VERSION = 1
BLOCK_SIZE = 4096
INODE_SIZE = 128
INODES_PER_BLOCK = BLOCK_SIZE // INODE_SIZE
ROOT_INODE = 1
DIRECT_BLOCKS = 10
# The specification fixes the limit at 1024 indirect blocks (4 MiB + 40 KiB
# total).  A 4096-byte indirect block can only hold 1024 block numbers if each
# entry is 32 bits, so indirect entries use little-endian uint32.  This caps
# addressable volumes at 2^32 blocks (16 TiB with 4 KiB blocks).
INDIRECT_BLOCKS = 1024
INDIRECT_ENTRY_FORMAT = "<%dI" % INDIRECT_BLOCKS
MAX_FILE_SIZE = (DIRECT_BLOCKS + INDIRECT_BLOCKS) * BLOCK_SIZE
MAX_ADDRESSABLE_BLOCK = 0xFFFFFFFF

TYPE_FILE = 1
TYPE_DIR = 2
TYPE_SYMLINK = 3

_FLAG_CLEAN = 0x0001

_SUPERBLOCK_FORMAT = "<8sHHIQQQQQQQQQQ32s32s"
_INODE_FORMAT = "<HHIIIQ10QQIIII"


class CuFSError(Exception):
    """Raised for CuFS format, lookup and consistency errors."""


# ---------------------------------------------------------------------------
# Small helpers
# ---------------------------------------------------------------------------


def _align8(n: int) -> int:
    return (n + 7) & ~7


def _ceil_div(a: int, b: int) -> int:
    return (a + b - 1) // b


def _now32() -> int:
    return int(time.time()) & 0xFFFFFFFF


def _validate_label(label: str) -> bytes:
    if not isinstance(label, str):
        raise CuFSError("volume label must be a string")
    try:
        raw = label.encode("utf-8")
    except UnicodeEncodeError as exc:
        raise CuFSError("volume label is not valid UTF-8") from exc
    if len(raw) > 32:
        raise CuFSError("volume label is longer than 32 UTF-8 bytes")
    if b"\x00" in raw:
        raise CuFSError("volume label may not contain NUL")
    return raw


def _encode_name(name: str) -> bytes:
    """Validate a single CuFS name and return its UTF-8 bytes."""
    if not isinstance(name, str):
        raise CuFSError("name must be a string")
    try:
        raw = name.encode("utf-8")
    except UnicodeEncodeError as exc:
        raise CuFSError("name is not valid UTF-8") from exc
    if not 1 <= len(raw) <= 255:
        raise CuFSError("name must contain 1..255 UTF-8 bytes")
    if name in (".", ".."):
        raise CuFSError("'.' and '..' are reserved directory names")
    if "/" in name:
        raise CuFSError("name may not contain '/'")
    if "\\" in name:
        raise CuFSError("name may not contain '\\'")
    if "\x00" in name:
        raise CuFSError("name may not contain NUL")
    return raw


def _path_components(path: str) -> list[str]:
    """Split an absolute CuFS path into validated components.

    CuFS's API is absolute-only.  Empty components (including a trailing
    slash), ``.`` and ``..`` are rejected.  The root path is ``/``.
    """
    if not isinstance(path, str):
        raise CuFSError("path must be a string")
    if path == "/":
        return []
    if not path.startswith("/"):
        raise CuFSError("path must be absolute")
    parts = path.split("/")[1:]
    if not parts:
        return []
    for part in parts:
        if part == "":
            raise CuFSError("path contains an empty component")
        if part in (".", ".."):
            raise CuFSError("'.' and '..' are not valid path components")
        _encode_name(part)
    return parts


def _path_key(parts: list[str]) -> tuple[bytes, ...]:
    return tuple(p.encode("utf-8") for p in parts)


def _decode_directory(data: bytes) -> list[dict]:
    """Decode a directory byte stream into entry dictionaries."""
    entries: list[dict] = []
    pos = 0
    total = len(data)
    while pos < total:
        if total - pos < 12:
            raise CuFSError("truncated directory record")
        name_len = data[pos]
        if name_len == 0:
            # A zero name length terminates the directory.  Everything after
            # it must be zero padding.
            if any(data[pos:]):
                raise CuFSError("non-zero bytes after the directory terminator")
            break
        rec_len = _align8(12 + name_len)
        if rec_len < 12 or pos + rec_len > total:
            raise CuFSError("directory record extends past directory size")
        entry_type = data[pos + 1]
        inode_no = struct.unpack_from("<Q", data, pos + 4)[0]
        raw_name = data[pos + 12 : pos + 12 + name_len]
        try:
            name = raw_name.decode("utf-8")
        except UnicodeDecodeError as exc:
            raise CuFSError("directory name is not valid UTF-8") from exc
        try:
            check = name.encode("utf-8")
        except UnicodeEncodeError as exc:  # pragma: no cover - defensive
            raise CuFSError("directory name cannot be encoded") from exc
        if check != raw_name:
            raise CuFSError("directory name is not canonical UTF-8")
        if name in (".", ".."):
            pass
        else:
            _encode_name(name)
        if entry_type not in (TYPE_FILE, TYPE_DIR, TYPE_SYMLINK):
            raise CuFSError("directory entry has invalid type %d" % entry_type)
        entries.append(
            {
                "name": name,
                "name_bytes": raw_name,
                "type": entry_type,
                "inode": inode_no,
            }
        )
        pos += rec_len
    return entries


def _encode_directory(entries: list[dict]) -> bytes:
    out = bytearray()
    for entry in entries:
        raw_name = entry.get("name_bytes")
        if raw_name is None:
            raw_name = entry["name"].encode("utf-8")
        if not 1 <= len(raw_name) <= 255:
            raise CuFSError("directory name must contain 1..255 UTF-8 bytes")
        rec_len = _align8(12 + len(raw_name))
        rec = bytearray(rec_len)
        rec[0] = len(raw_name)
        rec[1] = entry["type"]
        struct.pack_into("<Q", rec, 4, entry["inode"])
        rec[12 : 12 + len(raw_name)] = raw_name
        out += rec
    return bytes(out)


def _pack_superblock(sb: dict) -> bytes:
    label = sb.get("label_bytes")
    if label is None:
        label = _validate_label(sb.get("label", "CooperOS"))
    raw = bytearray(BLOCK_SIZE)
    struct.pack_into(
        _SUPERBLOCK_FORMAT,
        raw,
        0,
        MAGIC,
        VERSION,
        sb["flags"],
        sb["block_size"],
        sb["total_blocks"],
        sb["free_blocks"],
        sb["root_inode"],
        sb["inode_table_start"],
        sb["inode_count"],
        sb["data_start"],
        sb["bitmap_start"],
        sb["bitmap_blocks"],
        sb["mkfs_time"],
        sb["last_mount_time"],
        label,
        b"\x00" * 32,
    )
    raw[128:160] = hashlib.sha256(bytes(raw[:128])).digest()
    return bytes(raw)


def _unpack_superblock(raw: bytes) -> dict:
    if len(raw) < 160:
        raise CuFSError("superblock is truncated")
    (
        magic,
        version,
        flags,
        block_size,
        total_blocks,
        free_blocks,
        root_inode,
        inode_table_start,
        inode_count,
        data_start,
        bitmap_start,
        bitmap_blocks,
        mkfs_time,
        last_mount_time,
        label,
        _digest,
    ) = struct.unpack_from(_SUPERBLOCK_FORMAT, raw, 0)
    if magic != MAGIC:
        raise CuFSError("bad CuFS magic")
    if version != VERSION:
        raise CuFSError("unsupported CuFS version %d" % version)
    if block_size != BLOCK_SIZE:
        raise CuFSError("unsupported CuFS block size %d" % block_size)
    digest = hashlib.sha256(raw[:128]).digest()
    if raw[128:160] != digest:
        raise CuFSError("superblock checksum mismatch")
    label_bytes = label.split(b"\x00", 1)[0]
    try:
        label_text = label_bytes.decode("utf-8")
    except UnicodeDecodeError:
        label_text = label_bytes.decode("utf-8", "replace")
    return {
        "magic": magic,
        "version": version,
        "flags": flags,
        "block_size": block_size,
        "total_blocks": total_blocks,
        "free_blocks": free_blocks,
        "root_inode": root_inode,
        "inode_table_start": inode_table_start,
        "inode_count": inode_count,
        "data_start": data_start,
        "bitmap_start": bitmap_start,
        "bitmap_blocks": bitmap_blocks,
        "mkfs_time": mkfs_time,
        "last_mount_time": last_mount_time,
        "label": label_text,
        "label_bytes": label_bytes,
    }


def _layout(total_blocks: int, block_size: int = BLOCK_SIZE) -> dict:
    """Choose the deterministic v1 metadata layout for a volume."""
    bitmap_blocks = _ceil_div(total_blocks, block_size * 8)
    bitmap_start = 1
    inode_table_start = bitmap_start + bitmap_blocks
    # One inode per 64 KiB of volume, with a 256-inode floor.  The table is
    # rounded to whole inode blocks so every inode record is naturally
    # block-addressable.
    inode_count = max(256, total_blocks // 16)
    inode_count = _ceil_div(inode_count, INODES_PER_BLOCK) * INODES_PER_BLOCK
    inode_table_blocks = _ceil_div(inode_count * INODE_SIZE, block_size)
    data_start = inode_table_start + inode_table_blocks
    return {
        "bitmap_start": bitmap_start,
        "bitmap_blocks": bitmap_blocks,
        "inode_table_start": inode_table_start,
        "inode_count": inode_count,
        "inode_table_blocks": inode_table_blocks,
        "data_start": data_start,
    }


def _encode_inode(inode: dict) -> bytes:
    direct = list(inode.get("blocks", []))
    if len(direct) > DIRECT_BLOCKS:
        raise CuFSError("inode has too many direct blocks")
    direct.extend([0] * (DIRECT_BLOCKS - len(direct)))
    raw = bytearray(INODE_SIZE)
    struct.pack_into(
        _INODE_FORMAT,
        raw,
        0,
        inode["mode"] & 0xFFFF,
        inode.get("links", 0) & 0xFFFF,
        inode.get("uid", 0) & 0xFFFFFFFF,
        inode.get("gid", 0) & 0xFFFFFFFF,
        inode.get("flags", 0) & 0xFFFFFFFF,
        inode.get("size", 0) & 0xFFFFFFFFFFFFFFFF,
        *direct,
        inode.get("indirect", 0) & 0xFFFFFFFFFFFFFFFF,
        inode.get("ctime", 0) & 0xFFFFFFFF,
        inode.get("mtime", 0) & 0xFFFFFFFF,
        inode.get("atime", 0) & 0xFFFFFFFF,
        0,
    )
    checksum = sum(raw[:124]) & 0xFFFFFFFF
    struct.pack_into("<I", raw, 124, checksum)
    return bytes(raw)


def _decode_inode(raw: bytes, inode_no: int) -> dict:
    if len(raw) != INODE_SIZE:
        raise CuFSError("short inode record")
    values = struct.unpack_from(_INODE_FORMAT, raw, 0)
    mode, links, uid, gid, flags, size = values[:6]
    direct = list(values[6:16])
    indirect = values[16]
    ctime, mtime, atime, checksum = values[17:21]
    return {
        "inode": inode_no,
        "mode": mode,
        "links": links,
        "uid": uid,
        "gid": gid,
        "flags": flags,
        "size": size,
        "blocks": direct,
        "indirect": indirect,
        "ctime": ctime,
        "mtime": mtime,
        "atime": atime,
        "checksum": checksum,
        "raw": raw,
    }


def _inode_type(inode: dict) -> int:
    return int(inode["mode"]) & 0x0F


def _inode_permissions(inode: dict) -> int:
    return (int(inode["mode"]) >> 4) & 0xFFF


def _make_mode(file_type: int, permissions: int) -> int:
    if not isinstance(permissions, int) or not 0 <= permissions <= 0o7777:
        raise CuFSError("permissions must be an integer in 0..0o7777")
    if file_type not in (TYPE_FILE, TYPE_DIR, TYPE_SYMLINK):
        raise CuFSError("invalid inode type")
    return (file_type & 0x0F) | ((permissions & 0xFFF) << 4)


# ---------------------------------------------------------------------------
# Formatter
# ---------------------------------------------------------------------------


def format_image(
    path: str,
    size_bytes: int,
    label: str = "CooperOS",
    block_size: int = BLOCK_SIZE,
) -> None:
    """Create a new CuFS v1 image at ``path`` with ``size_bytes`` bytes."""
    if block_size != BLOCK_SIZE:
        raise CuFSError("CuFS v1 requires a 4096-byte block size")
    if not isinstance(size_bytes, int) or size_bytes <= 0:
        raise CuFSError("image size must be a positive integer")
    if size_bytes % block_size:
        raise CuFSError("image size must be a multiple of 4096 bytes")
    label_bytes = _validate_label(label)
    total_blocks = size_bytes // block_size
    layout = _layout(total_blocks, block_size)
    if layout["data_start"] >= total_blocks:
        raise CuFSError("image is too small for CuFS metadata")

    bitmap_bits = layout["bitmap_blocks"] * block_size * 8
    if bitmap_bits < total_blocks:
        raise CuFSError("bitmap does not cover the volume")

    # Build the bitmap: one means free.  Blocks outside the volume are marked
    # allocated (zero) so they can never be handed out.
    bitmap = bytearray(b"\xff") * (layout["bitmap_blocks"] * block_size)
    for block in range(total_blocks, bitmap_bits):
        bitmap[block >> 3] &= ~(1 << (block & 7)) & 0xFF
    metadata_blocks = set(range(0, layout["data_start"]))
    root_block = layout["data_start"]
    for block in metadata_blocks:
        bitmap[block >> 3] &= ~(1 << (block & 7)) & 0xFF
    bitmap[root_block >> 3] &= ~(1 << (root_block & 7)) & 0xFF

    free_blocks = total_blocks - layout["data_start"] - 1
    now = _now32()

    root_entries = [
        {"name": ".", "name_bytes": b".", "type": TYPE_DIR, "inode": ROOT_INODE},
        {"name": "..", "name_bytes": b"..", "type": TYPE_DIR, "inode": ROOT_INODE},
    ]
    root_data = _encode_directory(root_entries)
    root_inode = {
        "mode": _make_mode(TYPE_DIR, 0o755),
        "links": 2,
        "uid": 0,
        "gid": 0,
        "flags": 0,
        "size": len(root_data),
        "blocks": [root_block],
        "indirect": 0,
        "ctime": now,
        "mtime": now,
        "atime": now,
    }
    root_inode_raw = _encode_inode(root_inode)

    sb = {
        "flags": _FLAG_CLEAN,
        "block_size": block_size,
        "total_blocks": total_blocks,
        "free_blocks": free_blocks,
        "root_inode": ROOT_INODE,
        "inode_table_start": layout["inode_table_start"],
        "inode_count": layout["inode_count"],
        "data_start": layout["data_start"],
        "bitmap_start": layout["bitmap_start"],
        "bitmap_blocks": layout["bitmap_blocks"],
        "mkfs_time": now,
        "last_mount_time": 0,
        "label": label,
        "label_bytes": label_bytes,
    }
    superblock = _pack_superblock(sb)

    try:
        with open(path, "w+b") as handle:
            handle.truncate(size_bytes)
            handle.seek(layout["bitmap_start"] * block_size)
            handle.write(bitmap)
            inode_offset = layout["inode_table_start"] * block_size
            handle.seek(inode_offset)
            handle.write(root_inode_raw)
            handle.seek(root_block * block_size)
            handle.write(root_data + b"\x00" * (block_size - len(root_data)))
            handle.seek(0)
            handle.write(superblock)
            handle.flush()
            os.fsync(handle.fileno())
    except OSError as exc:
        raise CuFSError("cannot create image: %s" % exc) from exc


# ---------------------------------------------------------------------------
# Filesystem object
# ---------------------------------------------------------------------------


class CuFS:
    """A mounted CuFS v1 image."""

    def __init__(self) -> None:
        self._file = None
        self._path: Optional[str] = None
        self._writable = False
        self._sb: Optional[dict] = None
        self._bitmap: Optional[bytearray] = None
        self._inode_hint = ROOT_INODE

    # -- lifecycle ---------------------------------------------------------

    def mount(self, path: str, writable: bool = False) -> "CuFS":
        if self._file is not None:
            raise CuFSError("filesystem is already mounted")
        mode = "r+b" if writable else "rb"
        try:
            handle = open(path, mode)
        except OSError as exc:
            raise CuFSError("cannot open image: %s" % exc) from exc
        try:
            raw_sb = handle.read(BLOCK_SIZE)
            if len(raw_sb) != BLOCK_SIZE:
                raise CuFSError("image is smaller than one CuFS block")
            sb = _unpack_superblock(raw_sb)
            self._validate_mounted_layout(handle, sb)
            handle.seek(sb["bitmap_start"] * sb["block_size"])
            bitmap = bytearray(handle.read(sb["bitmap_blocks"] * sb["block_size"]))
            if len(bitmap) != sb["bitmap_blocks"] * sb["block_size"]:
                raise CuFSError("bitmap is truncated")
            self._file = handle
            self._path = path
            self._writable = bool(writable)
            self._sb = sb
            self._bitmap = bitmap
            self._inode_hint = ROOT_INODE
            root = self._read_inode(ROOT_INODE)
            if _inode_type(root) != TYPE_DIR:
                raise CuFSError("root inode is not a directory")
            if writable:
                sb["flags"] &= ~_FLAG_CLEAN
                sb["last_mount_time"] = _now32()
                self._write_superblock()
                self._sync()
            return self
        except Exception:
            try:
                handle.close()
            except OSError:
                pass
            self._file = None
            self._sb = None
            self._bitmap = None
            raise

    def _validate_mounted_layout(self, handle, sb: dict) -> None:
        total = sb["total_blocks"]
        if total <= 0:
            raise CuFSError("superblock has no blocks")
        if sb["root_inode"] != ROOT_INODE:
            raise CuFSError("superblock root inode is not 1")
        expected_bitmap_blocks = _ceil_div(total, sb["block_size"] * 8)
        if sb["bitmap_start"] != 1:
            raise CuFSError("bitmap_start is not 1")
        if sb["bitmap_blocks"] != expected_bitmap_blocks:
            raise CuFSError("bitmap_blocks does not cover the volume")
        if sb["inode_table_start"] != sb["bitmap_start"] + sb["bitmap_blocks"]:
            raise CuFSError("inode table does not follow the bitmap")
        if sb["inode_count"] < 1:
            raise CuFSError("superblock has no inodes")
        table_blocks = _ceil_div(sb["inode_count"] * INODE_SIZE, sb["block_size"])
        if sb["data_start"] != sb["inode_table_start"] + table_blocks:
            raise CuFSError("data_start does not follow the inode table")
        if sb["data_start"] > total:
            raise CuFSError("metadata extends past the end of the volume")
        try:
            actual_size = os.fstat(handle.fileno()).st_size
        except OSError as exc:
            raise CuFSError("cannot determine image size: %s" % exc) from exc
        if actual_size < total * sb["block_size"]:
            raise CuFSError("image file is shorter than total_blocks")

    def close(self) -> None:
        handle = self._file
        if handle is None:
            return
        try:
            if self._writable and self._sb is not None:
                self._sb["flags"] |= _FLAG_CLEAN
                self._write_superblock()
                self._sync()
        finally:
            handle.close()
            self._file = None
            self._path = None
            self._sb = None
            self._bitmap = None
            self._writable = False

    def __enter__(self) -> "CuFS":
        return self

    def __exit__(self, exc_type, exc, tb) -> None:
        self.close()

    def _require_mounted(self) -> None:
        if self._file is None or self._sb is None or self._bitmap is None:
            raise CuFSError("filesystem is not mounted")

    def _require_writable(self) -> None:
        self._require_mounted()
        if not self._writable:
            raise CuFSError("filesystem is mounted read-only")

    # -- raw I/O -----------------------------------------------------------

    @property
    def total_blocks(self) -> int:
        self._require_mounted()
        return int(self._sb["total_blocks"])

    @property
    def free_blocks(self) -> int:
        self._require_mounted()
        return int(self._sb["free_blocks"])

    @property
    def block_size(self) -> int:
        self._require_mounted()
        return int(self._sb["block_size"])

    def _sync(self) -> None:
        if self._file is None or not self._writable:
            return
        try:
            self._file.flush()
            os.fsync(self._file.fileno())
        except OSError as exc:
            raise CuFSError("image write failed: %s" % exc) from exc

    def _read_block(self, block: int) -> bytes:
        self._require_mounted()
        if not isinstance(block, int) or block < 0 or block >= self.total_blocks:
            raise CuFSError("block number out of range: %r" % (block,))
        offset = block * self.block_size
        self._file.seek(offset)
        data = self._file.read(self.block_size)
        if len(data) != self.block_size:
            raise CuFSError("short read from block %d" % block)
        return data

    def _write_block(self, block: int, data: bytes) -> None:
        self._require_writable()
        if not isinstance(block, int) or block < 0 or block >= self.total_blocks:
            raise CuFSError("block number out of range: %r" % (block,))
        if len(data) != self.block_size:
            raise CuFSError("block write must be exactly one block")
        offset = block * self.block_size
        self._file.seek(offset)
        self._file.write(data)

    def _validate_data_block(self, block: int, what: str = "data block") -> None:
        if not isinstance(block, int):
            raise CuFSError("%s is not an integer" % what)
        if block < self._sb["data_start"] or block >= self.total_blocks:
            raise CuFSError("%s number out of range: %d" % (what, block))

    # -- superblock / bitmap ----------------------------------------------

    def _write_superblock(self) -> None:
        self._require_writable()
        raw = _pack_superblock(self._sb)
        self._file.seek(0)
        self._file.write(raw)

    def _write_bitmap(self) -> None:
        self._require_writable()
        self._file.seek(self._sb["bitmap_start"] * self.block_size)
        self._file.write(self._bitmap)

    def _bitmap_is_free(self, block: int) -> bool:
        return bool(self._bitmap[block >> 3] & (1 << (block & 7)))

    def _bitmap_set_free(self, block: int, free: bool) -> None:
        mask = 1 << (block & 7)
        if free:
            self._bitmap[block >> 3] |= mask
        else:
            self._bitmap[block >> 3] &= ~mask & 0xFF

    def _allocate_blocks(self, count: int) -> list[int]:
        """Allocate blocks, preferring one contiguous run.

        The bitmap and superblock free count are updated before the caller
        can reference the blocks in an inode.  Every allocated block is
        zeroed here, as required by the specification.
        """
        self._require_writable()
        if not isinstance(count, int) or count < 0:
            raise CuFSError("invalid allocation count")
        if count == 0:
            return []
        if count > self._sb["free_blocks"]:
            raise CuFSError(
                "no space left: need %d blocks, %d free"
                % (count, self._sb["free_blocks"])
            )
        total = self.total_blocks
        start = self._sb["data_start"]
        chosen: Optional[list[int]] = None

        run = 0
        run_start = 0
        for block in range(start, total):
            if self._bitmap_is_free(block):
                if run == 0:
                    run_start = block
                run += 1
                if run == count:
                    chosen = list(range(run_start, run_start + count))
                    break
            else:
                run = 0

        if chosen is None:
            chosen = []
            for block in range(start, total):
                if self._bitmap_is_free(block):
                    chosen.append(block)
                    if len(chosen) == count:
                        break
        if chosen is None or len(chosen) != count:
            raise CuFSError("no space left")

        for block in chosen:
            self._bitmap_set_free(block, False)
        self._sb["free_blocks"] -= count
        self._write_bitmap()
        self._write_superblock()
        self._sync()

        zero = b"\x00" * self.block_size
        for block in chosen:
            self._write_block(block, zero)
        self._sync()
        return chosen

    def _release_blocks(self, blocks: list[int]) -> None:
        self._require_writable()
        seen = set()
        freed = 0
        for block in blocks:
            if block == 0 or block in seen:
                continue
            seen.add(block)
            self._validate_data_block(block)
            if self._bitmap_is_free(block):
                continue
            self._bitmap_set_free(block, True)
            freed += 1
        if not freed:
            return
        self._sb["free_blocks"] += freed
        if self._sb["free_blocks"] > self.total_blocks:
            raise CuFSError("free block count overflow")
        self._write_bitmap()
        self._write_superblock()
        self._sync()

    # -- inode access ------------------------------------------------------

    def _inode_offset(self, inode_no: int) -> int:
        if not isinstance(inode_no, int) or inode_no < 1:
            raise CuFSError("inode number out of range")
        if inode_no > self._sb["inode_count"]:
            raise CuFSError("inode number out of range")
        return (
            self._sb["inode_table_start"] * self.block_size
            + (inode_no - 1) * INODE_SIZE
        )

    def _read_inode_raw(self, inode_no: int) -> bytes:
        self._require_mounted()
        offset = self._inode_offset(inode_no)
        self._file.seek(offset)
        raw = self._file.read(INODE_SIZE)
        if len(raw) != INODE_SIZE:
            raise CuFSError("short read from inode %d" % inode_no)
        return raw

    def _read_inode(self, inode_no: int, verify_checksum: bool = True) -> dict:
        raw = self._read_inode_raw(inode_no)
        inode = _decode_inode(raw, inode_no)
        if raw == b"\x00" * INODE_SIZE:
            return inode
        if verify_checksum:
            checksum = sum(raw[:124]) & 0xFFFFFFFF
            if checksum != inode["checksum"]:
                raise CuFSError("inode %d checksum mismatch" % inode_no)
        return inode

    def _write_inode(self, inode_no: int, inode: dict) -> None:
        self._require_writable()
        offset = self._inode_offset(inode_no)
        raw = _encode_inode(inode)
        self._file.seek(offset)
        self._file.write(raw)

    def _allocate_inode(self) -> int:
        self._require_writable()
        count = self._sb["inode_count"]
        start = max(ROOT_INODE + 1, self._inode_hint)
        candidates = list(range(start, count + 1)) + list(
            range(ROOT_INODE + 1, start)
        )
        for inode_no in candidates:
            raw = self._read_inode_raw(inode_no)
            if raw == b"\x00" * INODE_SIZE:
                self._inode_hint = inode_no + 1
                return inode_no
        raise CuFSError("no free inodes")

    def _drop_inode(self, inode_no: int, inode: dict) -> None:
        self._require_writable()
        if inode_no == ROOT_INODE:
            raise CuFSError("cannot remove the root inode")
        blocks = self._inode_chain_blocks(inode)
        self._write_inode(
            inode_no,
            {
                "mode": 0,
                "links": 0,
                "uid": 0,
                "gid": 0,
                "flags": 0,
                "size": 0,
                "blocks": [0] * DIRECT_BLOCKS,
                "indirect": 0,
                "ctime": 0,
                "mtime": 0,
                "atime": 0,
            },
        )
        self._sync()
        self._release_blocks(blocks)

    # -- block chains ------------------------------------------------------

    def _read_indirect_table(self, block: int) -> list[int]:
        self._validate_data_block(block, "indirect block")
        raw = self._read_block(block)
        return list(struct.unpack(INDIRECT_ENTRY_FORMAT, raw))

    @staticmethod
    def _pack_indirect_table(table: list[int]) -> bytes:
        for block in table:
            if block < 0 or block > MAX_ADDRESSABLE_BLOCK:
                raise CuFSError(
                    "block %d cannot be stored in a v1 indirect block" % block
                )
        return struct.pack(INDIRECT_ENTRY_FORMAT, *table)

    def _inode_data_blocks(self, inode: dict) -> list[int]:
        """Return the data blocks actually covered by ``inode['size']``."""
        size = int(inode["size"])
        if size < 0 or size > MAX_FILE_SIZE:
            raise CuFSError("inode size exceeds the CuFS file limit")
        needed = _ceil_div(size, self.block_size)
        if needed > DIRECT_BLOCKS + INDIRECT_BLOCKS:
            raise CuFSError("inode has too many blocks")
        direct = inode["blocks"]
        result: list[int] = []
        for i in range(min(needed, DIRECT_BLOCKS)):
            block = direct[i]
            if block == 0:
                raise CuFSError("inode is missing a direct block")
            self._validate_data_block(block)
            result.append(block)
        if needed > DIRECT_BLOCKS:
            indirect = inode["indirect"]
            if indirect == 0:
                raise CuFSError("inode is missing its indirect block")
            table = self._read_indirect_table(indirect)
            for i in range(needed - DIRECT_BLOCKS):
                block = table[i]
                if block == 0:
                    raise CuFSError("indirect block entry is zero")
                self._validate_data_block(block)
                result.append(block)
        return result

    def _inode_chain_blocks(self, inode: dict) -> list[int]:
        """All blocks owned by an inode, including unused/stale pointers."""
        blocks: list[int] = []
        seen = set()
        for block in inode.get("blocks", []):
            if block:
                self._validate_data_block(block)
                if block not in seen:
                    seen.add(block)
                    blocks.append(block)
        indirect = int(inode.get("indirect", 0))
        if indirect:
            self._validate_data_block(indirect, "indirect block")
            if indirect not in seen:
                seen.add(indirect)
                blocks.append(indirect)
            table = self._read_indirect_table(indirect)
            for block in table:
                if block:
                    self._validate_data_block(block)
                    if block not in seen:
                        seen.add(block)
                        blocks.append(block)
        return blocks

    def _read_inode_data(self, inode: dict) -> bytes:
        size = int(inode["size"])
        if size < 0 or size > MAX_FILE_SIZE:
            raise CuFSError("inode size exceeds the CuFS file limit")
        blocks = self._inode_data_blocks(inode)
        chunks = [self._read_block(block) for block in blocks]
        data = b"".join(chunks)
        if len(data) < size:
            raise CuFSError("inode data is shorter than its size")
        return data[:size]

    def _commit_inode_data(
        self,
        inode_no: int,
        inode: dict,
        data: bytes,
        inplace_ok: bool = False,
    ) -> None:
        """Write file/directory data and update the inode.

        Normally this is copy-on-write: allocate (bitmap first), write data,
        commit the inode, then free the old chain.  ``inplace_ok`` permits
        reusing an existing chain when the new data needs no more blocks;
        that keeps directory deletion working on a completely full volume.
        """
        self._require_writable()
        if len(data) > MAX_FILE_SIZE:
            raise CuFSError("data exceeds the CuFS file size limit")
        old_size = int(inode.get("size", 0))
        if old_size < 0 or old_size > MAX_FILE_SIZE:
            raise CuFSError("inode size exceeds the CuFS file limit")
        old_data_blocks = (
            self._inode_data_blocks(inode) if old_size else []
        )
        old_chain = self._inode_chain_blocks(inode) if old_size else []
        new_needed = _ceil_div(len(data), self.block_size)
        if new_needed > DIRECT_BLOCKS + INDIRECT_BLOCKS:
            raise CuFSError("data exceeds the CuFS indirect block limit")

        if inplace_ok and new_needed <= len(old_data_blocks):
            reused = old_data_blocks[:new_needed]
            for index, block in enumerate(reused):
                chunk = data[index * self.block_size : (index + 1) * self.block_size]
                if len(chunk) < self.block_size:
                    chunk = chunk + b"\x00" * (self.block_size - len(chunk))
                self._write_block(block, chunk)
            old_indirect = int(inode.get("indirect", 0))
            if new_needed > DIRECT_BLOCKS:
                indirect = old_indirect
                if indirect == 0:
                    raise CuFSError("cannot shrink in place: missing indirect block")
                table = [0] * INDIRECT_BLOCKS
                for i, block in enumerate(reused[DIRECT_BLOCKS:]):
                    table[i] = block
                self._write_block(indirect, self._pack_indirect_table(table))
                new_indirect = indirect
            else:
                new_indirect = 0
            inode["blocks"] = reused[:DIRECT_BLOCKS] + [0] * max(
                0, DIRECT_BLOCKS - len(reused[:DIRECT_BLOCKS])
            )
            inode["indirect"] = new_indirect
            inode["size"] = len(data)
            inode["mtime"] = _now32()
            inode["ctime"] = inode["mtime"]
            self._write_inode(inode_no, inode)
            self._sync()
            extra = old_data_blocks[new_needed:]
            if old_indirect and new_indirect != old_indirect:
                extra = extra + [old_indirect]
            if extra:
                self._release_blocks(extra)
            return

        alloc: list[int] = []
        committed = False
        try:
            alloc_count = new_needed + (1 if new_needed > DIRECT_BLOCKS else 0)
            alloc = self._allocate_blocks(alloc_count)
            if new_needed > DIRECT_BLOCKS:
                data_blocks = alloc[:new_needed]
                indirect_block = alloc[new_needed]
            else:
                data_blocks = alloc
                indirect_block = 0
            for index, block in enumerate(data_blocks):
                chunk = data[index * self.block_size : (index + 1) * self.block_size]
                if len(chunk) < self.block_size:
                    chunk = chunk + b"\x00" * (self.block_size - len(chunk))
                self._write_block(block, chunk)
            if indirect_block:
                table = [0] * INDIRECT_BLOCKS
                for i, block in enumerate(data_blocks[DIRECT_BLOCKS:]):
                    table[i] = block
                self._write_block(
                    indirect_block,
                    self._pack_indirect_table(table),
                )
            inode["blocks"] = data_blocks[:DIRECT_BLOCKS] + [0] * max(
                0, DIRECT_BLOCKS - len(data_blocks[:DIRECT_BLOCKS])
            )
            inode["indirect"] = indirect_block
            inode["size"] = len(data)
            inode["mtime"] = _now32()
            inode["ctime"] = inode["mtime"]
            self._write_inode(inode_no, inode)
            committed = True
            self._sync()
        except Exception:
            if alloc and not committed:
                try:
                    self._release_blocks(alloc)
                except Exception:
                    pass
            raise
        if old_chain:
            self._release_blocks(old_chain)

    # -- directories -------------------------------------------------------

    def _directory_entries(self, inode: dict) -> list[dict]:
        if _inode_type(inode) != TYPE_DIR:
            raise CuFSError("not a directory")
        return _decode_directory(self._read_inode_data(inode))

    def _write_directory_entries(
        self, inode_no: int, inode: dict, entries: list[dict]
    ) -> None:
        data = _encode_directory(entries)
        self._commit_inode_data(inode_no, inode, data, inplace_ok=True)

    @staticmethod
    def _find_entry(entries: list[dict], name: str) -> Optional[dict]:
        raw = name.encode("utf-8")
        for entry in entries:
            if entry["name_bytes"] == raw:
                return entry
        return None

    def _lookup_components(self, parts: list[str]) -> tuple[int, dict]:
        inode_no = ROOT_INODE
        inode = self._read_inode(inode_no)
        for part in parts:
            if _inode_type(inode) != TYPE_DIR:
                raise CuFSError("path component is not a directory")
            entries = self._directory_entries(inode)
            entry = self._find_entry(entries, part)
            if entry is None:
                raise CuFSError("no such file or directory: %s" % part)
            inode_no = int(entry["inode"])
            inode = self._read_inode(inode_no)
            if _inode_type(inode) != int(entry["type"]):
                raise CuFSError("directory entry type does not match inode")
        return inode_no, inode

    def _lookup(self, path: str) -> tuple[int, dict]:
        return self._lookup_components(_path_components(path))

    def _lookup_parent(self, path: str) -> tuple[int, dict, str]:
        parts = _path_components(path)
        if not parts:
            raise CuFSError("operation is not valid on the root directory")
        parent_ino, parent_inode = self._lookup_components(parts[:-1])
        if _inode_type(parent_inode) != TYPE_DIR:
            raise CuFSError("parent is not a directory")
        return parent_ino, parent_inode, parts[-1]

    # -- public path API ---------------------------------------------------

    def stat(self, path: str) -> dict:
        """Return metadata for ``path`` (``btime`` is the inode ctime)."""
        inode_no, inode = self._lookup(path)
        return {
            "mode": int(inode["mode"]),
            "size": int(inode["size"]),
            "links": int(inode["links"]),
            "uid": int(inode["uid"]),
            "gid": int(inode["gid"]),
            "btime": int(inode["ctime"]),
            "mtime": int(inode["mtime"]),
            "inode": inode_no,
        }

    def listdir(self, path: str) -> list[dict]:
        """List directory entries, excluding the reserved ``.`` and ``..``."""
        inode_no, inode = self._lookup(path)
        if _inode_type(inode) != TYPE_DIR:
            raise CuFSError("not a directory")
        entries = self._directory_entries(inode)
        result = []
        for entry in entries:
            if entry["name"] in (".", ".."):
                continue
            result.append(
                {
                    "name": entry["name"],
                    "inode": int(entry["inode"]),
                    "type": int(entry["type"]),
                }
            )
        return result

    def read_file(self, path: str) -> bytes:
        inode_no, inode = self._lookup(path)
        if _inode_type(inode) != TYPE_FILE:
            raise CuFSError("not a regular file")
        return self._read_inode_data(inode)

    def write_file(self, path: str, data: bytes, mode: int = 0o644) -> None:
        """Create or replace a regular file."""
        self._require_writable()
        if not isinstance(data, (bytes, bytearray, memoryview)):
            raise CuFSError("file data must be bytes")
        data = bytes(data)
        if len(data) > MAX_FILE_SIZE:
            raise CuFSError("file exceeds the CuFS file size limit")
        file_mode = _make_mode(TYPE_FILE, mode)
        parent_ino, parent_inode, name = self._lookup_parent(path)
        entries = self._directory_entries(parent_inode)
        existing = self._find_entry(entries, name)
        if existing is not None:
            inode_no = int(existing["inode"])
            inode = self._read_inode(inode_no)
            if _inode_type(inode) != TYPE_FILE:
                raise CuFSError("path exists and is not a regular file")
            inode["mode"] = file_mode
            self._commit_inode_data(inode_no, inode, data, inplace_ok=False)
            return

        inode_no = self._allocate_inode()
        now = _now32()
        inode = {
            "mode": file_mode,
            "links": 1,
            "uid": 0,
            "gid": 0,
            "flags": 0,
            "size": 0,
            "blocks": [0] * DIRECT_BLOCKS,
            "indirect": 0,
            "ctime": now,
            "mtime": now,
            "atime": now,
        }
        try:
            self._commit_inode_data(inode_no, inode, data, inplace_ok=False)
            self._add_entry(
                parent_ino, parent_inode, name, TYPE_FILE, inode_no, adjust_links=0
            )
        except Exception:
            try:
                if inode.get("size", 0) or inode.get("blocks"):
                    self._drop_inode(inode_no, inode)
            except Exception:
                pass
            raise

    def mkdir(self, path: str, mode: int = 0o755) -> None:
        self._require_writable()
        dir_mode = _make_mode(TYPE_DIR, mode)
        parent_ino, parent_inode, name = self._lookup_parent(path)
        entries = self._directory_entries(parent_inode)
        if self._find_entry(entries, name) is not None:
            raise CuFSError("path already exists")
        inode_no = self._allocate_inode()
        now = _now32()
        inode = {
            "mode": dir_mode,
            "links": 2,
            "uid": 0,
            "gid": 0,
            "flags": 0,
            "size": 0,
            "blocks": [0] * DIRECT_BLOCKS,
            "indirect": 0,
            "ctime": now,
            "mtime": now,
            "atime": now,
        }
        dir_entries = [
            {"name": ".", "name_bytes": b".", "type": TYPE_DIR, "inode": inode_no},
            {
                "name": "..",
                "name_bytes": b"..",
                "type": TYPE_DIR,
                "inode": parent_ino,
            },
        ]
        try:
            self._commit_inode_data(
                inode_no, inode, _encode_directory(dir_entries), inplace_ok=False
            )
            self._add_entry(
                parent_ino, parent_inode, name, TYPE_DIR, inode_no, adjust_links=1
            )
        except Exception:
            try:
                if inode.get("size", 0) or inode.get("blocks"):
                    self._drop_inode(inode_no, inode)
            except Exception:
                pass
            raise

    def _add_entry(
        self,
        parent_ino: int,
        parent_inode: dict,
        name: str,
        entry_type: int,
        target_ino: int,
        adjust_links: int,
    ) -> None:
        entries = self._directory_entries(parent_inode)
        if self._find_entry(entries, name) is not None:
            raise CuFSError("path already exists")
        raw = _encode_name(name)
        entries.append(
            {
                "name": name,
                "name_bytes": raw,
                "type": entry_type,
                "inode": target_ino,
            }
        )
        if adjust_links:
            parent_inode["links"] = int(parent_inode["links"]) + adjust_links
        self._write_directory_entries(parent_ino, parent_inode, entries)

    def _remove_entry(
        self,
        parent_ino: int,
        parent_inode: dict,
        name: str,
        adjust_links: int,
    ) -> dict:
        entries = self._directory_entries(parent_inode)
        target = self._find_entry(entries, name)
        if target is None:
            raise CuFSError("no such directory entry")
        entries = [entry for entry in entries if entry is not target]
        if adjust_links:
            new_links = int(parent_inode["links"]) + adjust_links
            if new_links < 0:
                raise CuFSError("link count underflow")
            parent_inode["links"] = new_links
        self._write_directory_entries(parent_ino, parent_inode, entries)
        return target

    def remove(self, path: str) -> None:
        """Remove a file or an empty directory."""
        self._require_writable()
        parts = _path_components(path)
        if not parts:
            raise CuFSError("cannot remove the root directory")
        parent_ino, parent_inode, name = self._lookup_parent(path)
        entries = self._directory_entries(parent_inode)
        entry = self._find_entry(entries, name)
        if entry is None:
            raise CuFSError("no such file or directory")
        target_ino = int(entry["inode"])
        target = self._read_inode(target_ino)
        target_type = _inode_type(target)
        if target_type == TYPE_DIR:
            children = [
                child
                for child in self._directory_entries(target)
                if child["name"] not in (".", "..")
            ]
            if children:
                raise CuFSError("directory is not empty")
        self._remove_entry(
            parent_ino,
            parent_inode,
            name,
            adjust_links=-1 if target_type == TYPE_DIR else 0,
        )
        self._drop_inode(target_ino, target)

    def _is_dir_within(self, start_ino: int, ancestor_ino: int) -> bool:
        current = start_ino
        visited = set()
        while True:
            if current == ancestor_ino:
                return True
            if current in visited:
                raise CuFSError("directory parent chain contains a cycle")
            visited.add(current)
            inode = self._read_inode(current)
            if _inode_type(inode) != TYPE_DIR:
                raise CuFSError("directory parent is not a directory")
            entries = self._directory_entries(inode)
            dotdot = self._find_entry(entries, "..")
            if dotdot is None:
                raise CuFSError("directory is missing '..'")
            current = int(dotdot["inode"])
            if current == ROOT_INODE:
                return current == ancestor_ino

    def _set_dotdot(self, inode_no: int, inode: dict, parent_ino: int) -> None:
        entries = self._directory_entries(inode)
        dotdot = self._find_entry(entries, "..")
        if dotdot is None:
            raise CuFSError("directory is missing '..'")
        dotdot["inode"] = parent_ino
        self._write_directory_entries(inode_no, inode, entries)

    def rename(self, old: str, new: str) -> None:
        """Rename ``old`` to ``new``; files and empty dirs may be replaced."""
        self._require_writable()
        old_parts = _path_components(old)
        new_parts = _path_components(new)
        if not old_parts or not new_parts:
            raise CuFSError("cannot rename the root directory")
        if _path_key(old_parts) == _path_key(new_parts):
            return

        old_parent_ino, old_parent_inode = self._lookup_components(old_parts[:-1])
        old_entries = self._directory_entries(old_parent_inode)
        old_entry = self._find_entry(old_entries, old_parts[-1])
        if old_entry is None:
            raise CuFSError("no such file or directory")
        old_ino = int(old_entry["inode"])
        old_inode = self._read_inode(old_ino)
        old_type = _inode_type(old_inode)

        new_parent_ino, new_parent_inode = self._lookup_components(new_parts[:-1])
        if _inode_type(new_parent_inode) != TYPE_DIR:
            raise CuFSError("destination parent is not a directory")
        if old_type == TYPE_DIR and self._is_dir_within(new_parent_ino, old_ino):
            raise CuFSError("cannot move a directory into itself")

        dest_entries = self._directory_entries(new_parent_inode)
        dest_entry = self._find_entry(dest_entries, new_parts[-1])
        if dest_entry is not None:
            dest_ino = int(dest_entry["inode"])
            if dest_ino == old_ino:
                return
            dest_inode = self._read_inode(dest_ino)
            dest_type = _inode_type(dest_inode)
            if old_type != dest_type:
                raise CuFSError("cannot replace a different inode type")
            if dest_type == TYPE_DIR:
                dest_children = [
                    child
                    for child in self._directory_entries(dest_inode)
                    if child["name"] not in (".", "..")
                ]
                if dest_children:
                    raise CuFSError("destination directory is not empty")
            # Unlink the destination first so the final name never has two
            # owners.  A crash here leaks the source but cannot corrupt it.
            self._remove_entry(
                new_parent_ino,
                new_parent_inode,
                new_parts[-1],
                adjust_links=-1 if dest_type == TYPE_DIR else 0,
            )
            self._drop_inode(dest_ino, dest_inode)

        # The destination unlink may have rewritten a parent directory.
        # Re-read everything used below.
        old_parent_ino, old_parent_inode = self._lookup_components(old_parts[:-1])
        old_entries = self._directory_entries(old_parent_inode)
        old_entry = self._find_entry(old_entries, old_parts[-1])
        if old_entry is None:
            raise CuFSError("source entry disappeared during rename")
        old_ino = int(old_entry["inode"])
        old_inode = self._read_inode(old_ino)
        old_type = _inode_type(old_inode)
        new_parent_ino, new_parent_inode = self._lookup_components(new_parts[:-1])

        if old_parent_ino == new_parent_ino:
            entries = self._directory_entries(old_parent_inode)
            entry = self._find_entry(entries, old_parts[-1])
            if entry is None:
                raise CuFSError("no such file or directory")
            entry["name"] = new_parts[-1]
            entry["name_bytes"] = new_parts[-1].encode("utf-8")
            self._write_directory_entries(old_parent_ino, old_parent_inode, entries)
            return

        self._add_entry(
            new_parent_ino,
            new_parent_inode,
            new_parts[-1],
            old_type,
            old_ino,
            adjust_links=1 if old_type == TYPE_DIR else 0,
        )
        if old_type == TYPE_DIR:
            self._set_dotdot(old_ino, old_inode, new_parent_ino)
        self._remove_entry(
            old_parent_ino,
            old_parent_inode,
            old_parts[-1],
            adjust_links=-1 if old_type == TYPE_DIR else 0,
        )

    def truncate(self, path: str, size: int) -> None:
        self._require_writable()
        if not isinstance(size, int) or size < 0:
            raise CuFSError("truncate size must be a non-negative integer")
        if size > MAX_FILE_SIZE:
            raise CuFSError("size exceeds the CuFS file size limit")
        inode_no, inode = self._lookup(path)
        if _inode_type(inode) != TYPE_FILE:
            raise CuFSError("not a regular file")
        data = self._read_inode_data(inode)
        if size <= len(data):
            data = data[:size]
        else:
            data = data + b"\x00" * (size - len(data))
        self._commit_inode_data(inode_no, inode, data, inplace_ok=False)

    def tree(self, path: str = "/") -> str:
        """Return a deterministic indented listing rooted at ``path``."""
        inode_no, inode = self._lookup(path)
        display = path.rstrip("/") or "/"
        lines = [display]
        if _inode_type(inode) != TYPE_DIR:
            return display + "\n"
        visited = {inode_no}

        def walk(current_ino: int, current_inode: dict, depth: int) -> None:
            entries = self._directory_entries(current_inode)
            for entry in entries:
                if entry["name"] in (".", ".."):
                    continue
                child_ino = int(entry["inode"])
                child = self._read_inode(child_ino)
                is_dir = _inode_type(child) == TYPE_DIR
                suffix = "/" if is_dir else ""
                lines.append("  " * depth + entry["name"] + suffix)
                if is_dir:
                    if child_ino in visited:
                        raise CuFSError("directory tree contains a cycle")
                    visited.add(child_ino)
                    walk(child_ino, child, depth + 1)

        walk(inode_no, inode, 1)
        return "\n".join(lines) + "\n"

    # -- checker -----------------------------------------------------------

    def fsck(self) -> list[str]:
        """Check bitmap/inode/directory consistency and return problems."""
        self._require_mounted()
        problems: list[str] = []

        def add(message: str) -> None:
            problems.append(message)

        sb = self._sb
        bs = sb["block_size"]
        total = int(sb["total_blocks"])
        root_ino = int(sb["root_inode"])
        data_start = int(sb["data_start"])
        inode_count = int(sb["inode_count"])
        bitmap_start = int(sb["bitmap_start"])
        bitmap_blocks = int(sb["bitmap_blocks"])
        inode_table_start = int(sb["inode_table_start"])

        if sb["magic"] != MAGIC:
            add("superblock magic is wrong")
        if sb["version"] != VERSION:
            add("superblock version is not 1")
        if sb["block_size"] != BLOCK_SIZE:
            add("superblock block size is not 4096")
        try:
            raw_sb = self._read_block(0)
            if raw_sb[128:160] != hashlib.sha256(raw_sb[:128]).digest():
                add("superblock checksum mismatch")
        except CuFSError as exc:
            add(str(exc))

        if bitmap_start != 1:
            add("bitmap_start is not 1")
        expected_bitmap_blocks = _ceil_div(total, bs * 8)
        if bitmap_blocks != expected_bitmap_blocks:
            add("bitmap_blocks is inconsistent with total_blocks")
        if inode_table_start != bitmap_start + bitmap_blocks:
            add("inode_table_start does not follow the bitmap")
        expected_data_start = inode_table_start + _ceil_div(
            inode_count * INODE_SIZE, bs
        )
        if data_start != expected_data_start:
            add("data_start does not follow the inode table")
        if data_start > total:
            add("metadata extends past the end of the volume")
        if total <= 0:
            add("superblock has no blocks")
        if inode_count < 1:
            add("superblock has no inodes")

        bitmap_bits = len(self._bitmap) * 8
        if bitmap_bits < total:
            add("bitmap is shorter than total_blocks")
        free_count = 0
        if bitmap_bits >= total:
            for block in range(total):
                if self._bitmap_is_free(block):
                    free_count += 1
            for block in range(total, bitmap_bits):
                if self._bitmap_is_free(block):
                    add("bitmap marks block %d beyond total_blocks as free" % block)
                    break
        if free_count != int(sb["free_blocks"]):
            add(
                "free_blocks is %d but the bitmap contains %d free blocks"
                % (int(sb["free_blocks"]), free_count)
            )

        # Every block reference collected here maps to one or more owners.
        used: dict[int, list[str]] = {}
        metadata: list[int] = []
        metadata.extend(range(0, min(bitmap_start, total)))
        metadata.extend(
            range(bitmap_start, min(bitmap_start + bitmap_blocks, total))
        )
        metadata.extend(
            range(inode_table_start, min(inode_table_start + _ceil_div(
                inode_count * INODE_SIZE, bs
            ), total))
        )
        for block in metadata:
            used.setdefault(block, []).append("metadata")
        for block in set(metadata):
            if block < total and self._bitmap_is_free(block):
                add("metadata block %d is marked free" % block)
        if 0 < total and self._bitmap_is_free(0):
            add("superblock block 0 is marked free")

        def reference(block: int, owner: str) -> bool:
            if not isinstance(block, int) or block <= 0 or block >= total:
                add("%s references out-of-range block %r" % (owner, block))
                return False
            if block < data_start:
                add("%s references metadata block %d" % (owner, block))
            used.setdefault(block, []).append(owner)
            return True

        allocated_inodes: set[int] = set()
        inodes: dict[int, dict] = {}
        expected_links: dict[int, int] = {}
        refs: dict[int, int] = {}
        directories: dict[int, list[dict]] = {}
        adjacency: dict[int, list[tuple[str, int, int]]] = {}
        dotdots: dict[int, int] = {}

        # First collect every allocated inode header.  Directory entries are
        # validated in a second pass, when all target types are known.
        for ino in range(1, inode_count + 1):
            try:
                raw = self._read_inode_raw(ino)
            except CuFSError:
                continue
            if raw == b"\x00" * INODE_SIZE:
                continue
            allocated_inodes.add(ino)
            inodes[ino] = _decode_inode(raw, ino)

        for ino in range(1, inode_count + 1):
            try:
                raw = self._read_inode_raw(ino)
            except CuFSError as exc:
                add(str(exc))
                continue
            if raw == b"\x00" * INODE_SIZE:
                continue
            allocated_inodes.add(ino)
            checksum = sum(raw[:124]) & 0xFFFFFFFF
            try:
                inode = _decode_inode(raw, ino)
            except CuFSError as exc:
                add("inode %d: %s" % (ino, exc))
                continue
            if checksum != inode["checksum"]:
                add("inode %d has a bad checksum" % ino)
            inodes[ino] = inode
            inode_type = _inode_type(inode)
            if inode_type not in (TYPE_FILE, TYPE_DIR, TYPE_SYMLINK):
                add("inode %d has invalid type %d" % (ino, inode_type))
                continue
            if int(inode["links"]) == 0:
                add("inode %d is allocated but has zero links" % ino)
            size = int(inode["size"])
            if size < 0 or size > MAX_FILE_SIZE:
                add("inode %d has an invalid size %d" % (ino, size))
                size = min(max(size, 0), MAX_FILE_SIZE)
            needed = _ceil_div(size, bs)

            direct = list(inode["blocks"])
            for index, block in enumerate(direct):
                if not block:
                    continue
                if reference(block, "inode %d direct[%d]" % (ino, index)):
                    if index >= needed:
                        add(
                            "inode %d direct[%d] is beyond its size"
                            % (ino, index)
                        )
            indirect = int(inode["indirect"])
            indirect_table: list[int] = []
            if indirect:
                if reference(indirect, "inode %d indirect block" % ino):
                    if needed <= DIRECT_BLOCKS:
                        add("inode %d has an unused indirect block" % ino)
                    try:
                        indirect_table = self._read_indirect_table(indirect)
                    except CuFSError as exc:
                        add("inode %d: %s" % (ino, exc))
            elif needed > DIRECT_BLOCKS:
                add("inode %d is missing its indirect block" % ino)

            data_blocks: list[int] = []
            for index in range(needed):
                if index < DIRECT_BLOCKS:
                    block = direct[index] if index < len(direct) else 0
                else:
                    table_index = index - DIRECT_BLOCKS
                    block = (
                        indirect_table[table_index]
                        if table_index < len(indirect_table)
                        else 0
                    )
                if not block:
                    add("inode %d is missing data block %d" % (ino, index))
                    data_blocks = []
                    break
                if block <= 0 or block >= total or block < data_start:
                    add("inode %d data block %d is invalid" % (ino, index))
                    data_blocks = []
                    break
                data_blocks.append(block)

            for index, block in enumerate(indirect_table):
                if block:
                    if reference(
                        block, "inode %d indirect[%d]" % (ino, index)
                    ):
                        if index >= max(0, needed - DIRECT_BLOCKS):
                            add(
                                "inode %d indirect[%d] is beyond its size"
                                % (ino, index)
                            )

            expected_links[ino] = 2 if inode_type == TYPE_DIR else 1

            if inode_type == TYPE_DIR:
                if size % 8:
                    add("directory inode %d size is not 8-byte aligned" % ino)
                if not data_blocks:
                    add("directory inode %d has no readable data" % ino)
                    continue
                try:
                    chunks = [self._read_block(block) for block in data_blocks]
                except CuFSError as exc:
                    add("directory inode %d: %s" % (ino, exc))
                    continue
                data = b"".join(chunks)[:size]
                try:
                    entries = _decode_directory(data)
                except CuFSError as exc:
                    add("directory inode %d: %s" % (ino, exc))
                    continue
                directories[ino] = entries
                seen_names = set()
                for entry in entries:
                    ename = entry["name"]
                    eraw = entry["name_bytes"]
                    if eraw in seen_names:
                        add("directory inode %d has duplicate name %r" % (ino, ename))
                    seen_names.add(eraw)
                    target = int(entry["inode"])
                    if target < 1 or target > inode_count:
                        add(
                            "directory inode %d entry %r has out-of-range inode %d"
                            % (ino, ename, target)
                        )
                        continue
                    target_inode = inodes.get(target)
                    if target_inode is None:
                        add(
                            "directory inode %d entry %r points to free inode %d"
                            % (ino, ename, target)
                        )
                        continue
                    target_type = _inode_type(target_inode)
                    if int(entry["type"]) != target_type:
                        add(
                            "directory inode %d entry %r type does not match inode %d"
                            % (ino, ename, target)
                        )
                    if ename not in (".", ".."):
                        refs[target] = refs.get(target, 0) + 1
                        adjacency.setdefault(ino, []).append(
                            (ename, target, int(entry["type"]))
                        )
                        if target_type == TYPE_DIR:
                            expected_links[ino] = expected_links.get(ino, 2) + 1
                    elif ename == "..":
                        dotdots[ino] = target

        # Reserved entries and directory link counts.
        for ino, entries in directories.items():
            dots = [entry for entry in entries if entry["name"] == "."]
            dotdots_entries = [entry for entry in entries if entry["name"] == ".."]
            if len(dots) != 1:
                add("directory inode %d does not have exactly one '.'" % ino)
            elif int(dots[0]["inode"]) != ino:
                add("directory inode %d '.' does not point to itself" % ino)
            if len(dotdots_entries) != 1:
                add("directory inode %d does not have exactly one '..'" % ino)
            elif ino == root_ino:
                if int(dotdots_entries[0]["inode"]) != root_ino:
                    add("root '..' does not point to the root")
            else:
                target = int(dotdots_entries[0]["inode"])
                if target not in inodes or _inode_type(inodes[target]) != TYPE_DIR:
                    add("directory inode %d '..' is not a directory" % ino)

        for ino in allocated_inodes:
            inode = inodes.get(ino)
            if inode is None:
                continue
            expected = expected_links.get(ino)
            if expected is not None and int(inode["links"]) != expected:
                add(
                    "inode %d has link count %d, expected %d"
                    % (ino, int(inode["links"]), expected)
                )

        if root_ino not in inodes or _inode_type(inodes[root_ino]) != TYPE_DIR:
            add("root inode is not an allocated directory")
        else:
            reachable: set[int] = set()
            parent: dict[int, int] = {root_ino: root_ino}
            stack = [root_ino]
            while stack:
                current = stack.pop()
                if current in reachable:
                    continue
                reachable.add(current)
                for ename, target, etype in adjacency.get(current, []):
                    target_inode = inodes.get(target)
                    if target_inode is None:
                        continue
                    target_type = _inode_type(target_inode)
                    if target_type == TYPE_DIR:
                        if target in parent and parent[target] != current:
                            add(
                                "directory inode %d has multiple parents (%d and %d)"
                                % (target, parent[target], current)
                            )
                        elif target not in parent:
                            parent[target] = current
                            stack.append(target)
                        elif target not in reachable:
                            stack.append(target)
                    else:
                        reachable.add(target)
            for ino in sorted(allocated_inodes - reachable):
                add("inode %d is allocated but not reachable from the root" % ino)
            for ino in reachable:
                inode = inodes.get(ino)
                if inode is None or _inode_type(inode) != TYPE_DIR:
                    continue
                expected_parent = root_ino if ino == root_ino else parent.get(ino)
                actual_parent = dotdots.get(ino)
                if expected_parent is not None and actual_parent != expected_parent:
                    add(
                        "directory inode %d '..' points to %r, expected %d"
                        % (ino, actual_parent, expected_parent)
                    )

        for ino in allocated_inodes:
            inode = inodes.get(ino)
            if inode is None:
                continue
            if _inode_type(inode) != TYPE_DIR and refs.get(ino, 0) > 1:
                add("inode %d has multiple directory entries" % ino)
            if _inode_type(inode) == TYPE_DIR and ino != root_ino:
                if refs.get(ino, 0) > 1:
                    add("directory inode %d has multiple directory entries" % ino)

        for block, owners in sorted(used.items()):
            if len(owners) > 1:
                add(
                    "block %d is referenced by %s"
                    % (block, ", ".join(owners))
                )

        if bitmap_bits >= total:
            for block in range(total):
                is_free = self._bitmap_is_free(block)
                is_used = block in used
                if is_used and is_free:
                    add("block %d is referenced but marked free" % block)
                elif not is_used and not is_free:
                    add("block %d is marked allocated but unreferenced" % block)

        return problems


# ---------------------------------------------------------------------------
# CLI
# ---------------------------------------------------------------------------


def _mount_for(path: str, writable: bool) -> CuFS:
    return CuFS().mount(path, writable=writable)


def _format_mode(mode: int) -> str:
    permissions = (mode >> 4) & 0xFFF
    return "%04o" % permissions


def _type_name(mode: int) -> str:
    return {TYPE_FILE: "file", TYPE_DIR: "dir", TYPE_SYMLINK: "symlink"}.get(
        mode & 0x0F, "unknown"
    )


def _cmd_format(args) -> int:
    size = args.size_mib * 1024 * 1024
    format_image(args.image, size, label=args.label)
    print(
        "formatted %s: %d MiB, label %r" % (args.image, args.size_mib, args.label)
    )
    return 0


def _cmd_stat(args) -> int:
    with _mount_for(args.image, False) as fs:
        info = fs.stat(args.path)
        print("inode: %d" % info["inode"])
        print("type: %s" % _type_name(info["mode"]))
        print("mode: %s" % _format_mode(info["mode"]))
        print("size: %d" % info["size"])
        print("links: %d" % info["links"])
        print("uid: %d" % info["uid"])
        print("gid: %d" % info["gid"])
        print("btime: %d" % info["btime"])
        print("mtime: %d" % info["mtime"])
    return 0


def _cmd_ls(args) -> int:
    with _mount_for(args.image, False) as fs:
        for entry in fs.listdir(args.path):
            kind = {TYPE_FILE: "-", TYPE_DIR: "d", TYPE_SYMLINK: "l"}.get(
                entry["type"], "?"
            )
            print("%s %10d %s" % (kind, entry["inode"], entry["name"]))
    return 0


def _cmd_mkdir(args) -> int:
    with _mount_for(args.image, True) as fs:
        fs.mkdir(args.path, mode=args.mode)
    return 0


def _cmd_put(args) -> int:
    try:
        with open(args.local, "rb") as handle:
            data = handle.read(MAX_FILE_SIZE + 1)
    except OSError as exc:
        raise CuFSError("cannot read local file: %s" % exc) from exc
    if len(data) > MAX_FILE_SIZE:
        raise CuFSError("local file exceeds the CuFS file size limit")
    with _mount_for(args.image, True) as fs:
        fs.write_file(args.remote, data, mode=args.mode)
    return 0


def _cmd_get(args) -> int:
    with _mount_for(args.image, False) as fs:
        data = fs.read_file(args.remote)
    try:
        with open(args.local, "wb") as handle:
            handle.write(data)
    except OSError as exc:
        raise CuFSError("cannot write local file: %s" % exc) from exc
    return 0


def _cmd_rm(args) -> int:
    with _mount_for(args.image, True) as fs:
        fs.remove(args.path)
    return 0


def _cmd_rename(args) -> int:
    with _mount_for(args.image, True) as fs:
        fs.rename(args.old, args.new)
    return 0


def _cmd_tree(args) -> int:
    with _mount_for(args.image, False) as fs:
        sys.stdout.write(fs.tree(args.path))
    return 0


def _cmd_fsck(args) -> int:
    with _mount_for(args.image, False) as fs:
        problems = fs.fsck()
    if not problems:
        print("clean")
        return 0
    for problem in problems:
        print(problem)
    print("%d problem(s)" % len(problems))
    return 1


def _cmd_info(args) -> int:
    with _mount_for(args.image, False) as fs:
        sb = fs._sb
        print("label: %s" % sb["label"])
        print("version: %d" % sb["version"])
        print("flags: 0x%04x" % sb["flags"])
        print("block_size: %d" % sb["block_size"])
        print("total_blocks: %d" % sb["total_blocks"])
        print("free_blocks: %d" % sb["free_blocks"])
        print("bitmap_start: %d" % sb["bitmap_start"])
        print("bitmap_blocks: %d" % sb["bitmap_blocks"])
        print("inode_table_start: %d" % sb["inode_table_start"])
        print("inode_count: %d" % sb["inode_count"])
        print("data_start: %d" % sb["data_start"])
        print("mkfs_time: %d" % sb["mkfs_time"])
        print("last_mount_time: %d" % sb["last_mount_time"])
    return 0


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        prog="cufs.py", description="CuFS v1 host formatter and image tool"
    )
    sub = parser.add_subparsers(dest="command", required=True)

    p = sub.add_parser("format", help="create a new CuFS image")
    p.add_argument("image")
    p.add_argument("--size-mib", type=int, required=True)
    p.add_argument("--label", default="CooperOS")
    p.set_defaults(func=_cmd_format)

    p = sub.add_parser("stat", help="show inode metadata")
    p.add_argument("image")
    p.add_argument("path")
    p.set_defaults(func=_cmd_stat)

    p = sub.add_parser("ls", help="list a directory")
    p.add_argument("image")
    p.add_argument("path", nargs="?", default="/")
    p.set_defaults(func=_cmd_ls)

    p = sub.add_parser("mkdir", help="create a directory")
    p.add_argument("image")
    p.add_argument("path")
    p.add_argument("--mode", type=lambda s: int(s, 8), default=0o755)
    p.set_defaults(func=_cmd_mkdir)

    p = sub.add_parser("put", help="copy a local file into the image")
    p.add_argument("image")
    p.add_argument("local")
    p.add_argument("remote")
    p.add_argument("--mode", type=lambda s: int(s, 8), default=0o644)
    p.set_defaults(func=_cmd_put)

    p = sub.add_parser("get", help="copy a file out of the image")
    p.add_argument("image")
    p.add_argument("remote")
    p.add_argument("local")
    p.set_defaults(func=_cmd_get)

    p = sub.add_parser("rm", help="remove a file or empty directory")
    p.add_argument("image")
    p.add_argument("path")
    p.set_defaults(func=_cmd_rm)

    p = sub.add_parser("rename", help="rename a file or directory")
    p.add_argument("image")
    p.add_argument("old")
    p.add_argument("new")
    p.set_defaults(func=_cmd_rename)

    p = sub.add_parser("tree", help="print a directory tree")
    p.add_argument("image")
    p.add_argument("path", nargs="?", default="/")
    p.set_defaults(func=_cmd_tree)

    p = sub.add_parser("fsck", help="check image consistency")
    p.add_argument("image")
    p.set_defaults(func=_cmd_fsck)

    p = sub.add_parser("info", help="print superblock information")
    p.add_argument("image")
    p.set_defaults(func=_cmd_info)

    return parser


def main(argv: Optional[list[str]] = None) -> int:
    parser = build_parser()
    args = parser.parse_args(argv)
    try:
        return int(args.func(args))
    except CuFSError as exc:
        print("cufs: %s" % exc, file=sys.stderr)
        return 2
    except OSError as exc:
        print("cufs: %s" % exc, file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
