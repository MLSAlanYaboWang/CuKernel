"""MXA v1.0 reader: probing, extraction, and full verification."""

from __future__ import annotations

import hashlib
import hmac
import mmap
import os
from typing import Any, Iterator

from . import cbor
from . import format as fmt
from .errors import (
    MxaFormatError,
    MxaIntegrityError,
    MxaUnsupportedError,
    MxaValidationError,
)

__all__ = ["MxaReader", "probe", "read_fixed_header"]

_READ_CHUNK = 1024 * 1024


def _parse_fixed_header(raw: bytes, file_size: int) -> fmt.FixedHeader:
    """Validate and parse the 40-byte fixed header (MXA sections 4.2-4.3)."""
    if file_size < fmt.FIXED_HEADER_SIZE + fmt.FOOTER_SIZE:
        raise MxaFormatError(
            f"file is too small for an MXA container ({file_size} bytes)"
        )
    if len(raw) != fmt.FIXED_HEADER_SIZE:
        raise MxaFormatError("fixed header is truncated")
    (
        magic,
        version,
        feature_flags,
        header_offset,
        header_length,
        first_block_offset,
        index_offset_fast,
    ) = fmt.FIXED_HEADER_STRUCT.unpack(raw)

    if magic != fmt.MAGIC:
        raise MxaFormatError(f"bad MXA magic {magic!r}")
    if version != fmt.VERSION:
        raise MxaUnsupportedError(
            f"unsupported MXA version {version} (this build reads v{fmt.VERSION})"
        )
    if feature_flags & ~fmt.KNOWN_FEATURE_FLAGS:
        raise MxaValidationError(
            f"reserved feature_flags bits are set (0x{feature_flags:04x})"
        )
    if header_offset != fmt.FIXED_HEADER_SIZE:
        raise MxaValidationError(
            f"header_offset must be {fmt.FIXED_HEADER_SIZE}, got {header_offset}"
        )
    if header_length == 0:
        raise MxaValidationError("header_length must not be zero")
    if header_offset + header_length > file_size:
        raise MxaValidationError("Header CBOR extends past end of file")

    return fmt.FixedHeader(
        magic=magic,
        version=version,
        feature_flags=feature_flags,
        header_offset=header_offset,
        header_length=header_length,
        first_block_offset=first_block_offset,
        index_offset_fast=index_offset_fast,
    )


def read_fixed_header(path: str | os.PathLike[str]) -> fmt.FixedHeader:
    """Read only the 40-byte fixed header (the section 4.2 probe fast path).

    Validates the fields that can be checked without the rest of the file and
    returns without reading Header CBOR, Metadata, Index, or Footer.
    """
    with open(os.fspath(path), "rb") as stream:
        file_size = os.fstat(stream.fileno()).st_size
        raw = stream.read(fmt.FIXED_HEADER_SIZE)
    return _parse_fixed_header(raw, file_size)


class MxaReader:
    """Read an MXA container.

    Opening reads and validates the 40-byte fixed header and the Header CBOR.
    Metadata, index, and footer are loaded lazily; in particular
    :meth:`probe` never reads the footer and never decompresses more than the
    single ``root/magic`` block, as required by MXA section 10.
    """

    def __init__(self, path: str | os.PathLike[str]) -> None:
        self.path = os.fspath(path)
        self._fp = open(self.path, "rb")
        self._mmaps: list[mmap.mmap] = []
        try:
            self.file_size = os.fstat(self._fp.fileno()).st_size
            self._load_fixed_header()
            self._header: dict[str, Any] | None = None
            self._header_bytes: bytes | None = None
            self._metadata: dict[str, Any] | None = None
            self._metadata_bytes: bytes | None = None
            self._members: tuple[fmt.Member, ...] | None = None
            self._index: dict[str, Any] | None = None
            self._index_bytes: bytes | None = None
            self._block_entries: tuple[fmt.BlockEntry, ...] | None = None
            self._by_path: dict[str, fmt.Member] | None = None
            self._footer: fmt.Footer | None = None
            self._load_header()
        except BaseException:
            self._fp.close()
            raise

    # -- lifecycle ---------------------------------------------------------

    def close(self) -> None:
        for mapping in self._mmaps:
            try:
                mapping.close()
            except BufferError:
                # A caller still holds a memoryview; the mmap stays alive
                # until that view is released.
                pass
        self._mmaps.clear()
        self._fp.close()

    def __enter__(self) -> "MxaReader":
        return self

    def __exit__(self, *exc_info: object) -> None:
        self.close()

    # -- low-level reads ---------------------------------------------------

    def _read_at(self, offset: int, length: int) -> bytes:
        if offset < 0 or length < 0 or offset + length > self.file_size:
            raise MxaFormatError(
                f"read of {length} byte(s) at offset {offset} is outside the file"
            )
        self._fp.seek(offset)
        return fmt.read_exact(self._fp, length)

    # -- fixed header ------------------------------------------------------

    def _load_fixed_header(self) -> None:
        raw = self._read_at(0, fmt.FIXED_HEADER_SIZE)
        self._fixed_bytes = raw
        self.fixed = _parse_fixed_header(raw, self.file_size)
        self.feature_flags = self.fixed.feature_flags

    # -- header CBOR -------------------------------------------------------

    def _load_header(self) -> None:
        raw = self._read_at(self.fixed.header_offset, self.fixed.header_length)
        try:
            header = cbor.loads(raw)
        except cbor.CBORError as exc:
            raise MxaFormatError(f"invalid Header CBOR: {exc}") from exc
        if not isinstance(header, dict):
            raise MxaFormatError("Header CBOR must be a map")

        def field(key: str, check, description: str):
            if key not in header:
                raise MxaFormatError(f"Header CBOR is missing required key {key!r}")
            value = header[key]
            if not check(value):
                raise MxaFormatError(
                    f"Header CBOR key {key!r} must be {description}"
                )
            return value

        hash_algo = field("hash_algo", lambda v: isinstance(v, str), "a text string")
        if hash_algo != fmt.HASH_ALGO_SHA256:
            raise MxaUnsupportedError(
                f"unsupported hash algorithm {hash_algo!r} (v1 readers support sha256)"
            )
        field("comp_algo", lambda v: isinstance(v, str), "a text string")
        field("enc_algo", lambda v: v is None or isinstance(v, str),
              "null or a text string")
        meta_offset = field("meta_offset", fmt.is_uint, "an unsigned integer")
        meta_length = field("meta_length", fmt.is_uint, "an unsigned integer")
        data_offset = field("data_offset", fmt.is_uint, "an unsigned integer")
        index_offset = field("index_offset", fmt.is_uint, "an unsigned integer")
        index_length = field("index_length", fmt.is_uint, "an unsigned integer")
        field("created", lambda v: isinstance(v, str), "a text string")
        field("tool", lambda v: isinstance(v, str), "a text string")

        if meta_offset < self.fixed.header_offset + self.fixed.header_length:
            raise MxaValidationError("Metadata overlaps the Fixed Header/Header CBOR")
        if meta_offset + meta_length > data_offset:
            raise MxaValidationError(
                "meta_offset + meta_length exceeds data_offset (section 13.7)"
            )
        if data_offset != self.fixed.first_block_offset:
            raise MxaValidationError(
                "Header.data_offset must equal Fixed Header.first_block_offset"
            )
        if index_offset != self.fixed.index_offset_fast:
            raise MxaValidationError(
                "Header.index_offset must equal Fixed Header.index_offset_fast"
            )
        if index_offset < data_offset:
            raise MxaValidationError("index_offset precedes data_offset")
        if index_offset + index_length > self.file_size - fmt.FOOTER_SIZE:
            raise MxaValidationError(
                "Index CBOR overlaps or extends past the Footer (section 13.4)"
            )
        if (
            self.feature_flags & fmt.FLAG_CANONICAL_CBOR
            and not cbor.is_canonical(raw)
        ):
            raise MxaValidationError(
                "CANONICAL_CBOR is set but Header CBOR is not canonical"
            )

        self._header = header
        self._header_bytes = raw

    @property
    def header(self) -> dict[str, Any]:
        assert self._header is not None
        return self._header

    @property
    def hash_algo(self) -> str:
        return self.header["hash_algo"]

    # -- footer ------------------------------------------------------------

    def _load_footer(self) -> None:
        raw = self._read_at(self.file_size - fmt.FOOTER_SIZE, fmt.FOOTER_SIZE)
        (
            index_offset,
            index_length,
            manifest_sha256,
            signature_offset,
            magic,
        ) = fmt.FOOTER_STRUCT.unpack(raw)
        if magic != fmt.MAGIC_END:
            raise MxaFormatError(
                f"bad Footer magic {magic!r}; container trailer is corrupt"
            )
        if (
            index_offset != self.header["index_offset"]
            or index_length != self.header["index_length"]
        ):
            raise MxaValidationError(
                "Footer index offset/length disagree with the Header (section 13.6)"
            )
        if signature_offset and signature_offset >= self.file_size:
            raise MxaFormatError("signature_offset points outside the file")
        self._footer = fmt.Footer(
            index_offset=index_offset,
            index_length=index_length,
            manifest_sha256=manifest_sha256,
            signature_offset=signature_offset,
            magic=magic,
        )

    @property
    def footer(self) -> fmt.Footer:
        if self._footer is None:
            self._load_footer()
        assert self._footer is not None
        return self._footer

    # -- metadata ----------------------------------------------------------

    def _load_metadata(self) -> None:
        assert self._header is not None
        raw = self._read_at(self.header["meta_offset"], self.header["meta_length"])
        try:
            metadata = cbor.loads(raw)
        except cbor.CBORError as exc:
            raise MxaFormatError(f"invalid Metadata CBOR: {exc}") from exc
        if not isinstance(metadata, dict):
            raise MxaFormatError("Metadata CBOR must be a map")
        if (
            self.feature_flags & fmt.FLAG_CANONICAL_CBOR
            and not cbor.is_canonical(raw)
        ):
            raise MxaValidationError(
                "CANONICAL_CBOR is set but Metadata CBOR is not canonical"
            )
        files = metadata.get("files")
        if not isinstance(files, list):
            raise MxaFormatError("Metadata must contain a 'files' array")

        members: list[fmt.Member] = []
        previous_path: bytes | None = None
        for position, item in enumerate(files):
            if not isinstance(item, dict):
                raise MxaFormatError(f"files[{position}] must be a map")
            for key in ("path", "size", "hash", "blocks"):
                if key not in item:
                    raise MxaFormatError(
                        f"files[{position}] is missing required key {key!r}"
                    )
            path = item["path"]
            path_bytes = fmt.validate_member_path(path)
            if previous_path is not None and path_bytes <= previous_path:
                raise MxaValidationError(
                    "Metadata files[] is not strictly sorted by path (section 13.8)"
                )
            previous_path = path_bytes

            size = item["size"]
            if not fmt.is_uint(size):
                raise MxaFormatError(f"files[{position}].size must be an unsigned integer")
            digest = fmt.validate_hash_hex(item["hash"], self.hash_algo)

            raw_blocks = item["blocks"]
            if not isinstance(raw_blocks, list) or not all(
                fmt.is_uint(block_id) for block_id in raw_blocks
            ):
                raise MxaFormatError(
                    f"files[{position}].blocks must be an array of unsigned integers"
                )

            mime = item.get("mime")
            if mime is not None and not isinstance(mime, str):
                raise MxaFormatError(f"files[{position}].mime must be a text string")
            mtime = item.get("mtime")
            if mtime is not None and not isinstance(mtime, str):
                raise MxaFormatError(f"files[{position}].mtime must be a text string")
            mode = item.get("mode")
            if mode is not None and not fmt.is_uint(mode):
                raise MxaFormatError(f"files[{position}].mode must be an unsigned integer")

            members.append(
                fmt.Member(
                    path=path,
                    size=size,
                    hash=digest,
                    blocks=tuple(raw_blocks),
                    mime=mime,
                    mtime=mtime,
                    mode=mode,
                )
            )

        self._metadata = metadata
        self._metadata_bytes = raw
        self._members = tuple(members)
        self._by_path = {member.path: member for member in members}
        self._validate_block_references()

    @property
    def metadata(self) -> dict[str, Any]:
        if self._metadata is None:
            self._load_metadata()
        assert self._metadata is not None
        return self._metadata

    @property
    def members(self) -> tuple[fmt.Member, ...]:
        if self._members is None:
            self._load_metadata()
        assert self._members is not None
        return self._members

    def find_member(self, path: str) -> fmt.Member | None:
        if self._members is None:
            self._load_metadata()
        assert self._by_path is not None
        return self._by_path.get(path)

    # -- index -------------------------------------------------------------

    def _load_index(self) -> None:
        assert self._header is not None
        raw = self._read_at(self.header["index_offset"], self.header["index_length"])
        try:
            index = cbor.loads(raw)
        except cbor.CBORError as exc:
            raise MxaFormatError(f"invalid Index CBOR: {exc}") from exc
        if not isinstance(index, dict):
            raise MxaFormatError("Index CBOR must be a map")
        if index.get("hash_algo") != self.hash_algo:
            raise MxaFormatError(
                "Index.hash_algo must match Header.hash_algo (section 8.1)"
            )
        if (
            self.feature_flags & fmt.FLAG_CANONICAL_CBOR
            and not cbor.is_canonical(raw)
        ):
            raise MxaValidationError(
                "CANONICAL_CBOR is set but Index CBOR is not canonical"
            )
        raw_blocks = index.get("blocks")
        if not isinstance(raw_blocks, list):
            raise MxaFormatError("Index must contain a 'blocks' array")

        data_offset = self.header["data_offset"]
        index_offset = self.header["index_offset"]
        entries: list[fmt.BlockEntry] = []
        for position, item in enumerate(raw_blocks):
            if not isinstance(item, dict):
                raise MxaFormatError(f"blocks[{position}] must be a map")
            for key in ("id", "offset", "clen", "ulen", "hash"):
                if key not in item:
                    raise MxaFormatError(
                        f"blocks[{position}] is missing required key {key!r}"
                    )
            if not fmt.is_uint(item["id"]) or item["id"] != position:
                raise MxaValidationError(
                    f"blocks[{position}].id must equal its array index (section 8.3)"
                )
            offset = item["offset"]
            clen = item["clen"]
            ulen = item["ulen"]
            if not all(fmt.is_uint(value) for value in (offset, clen, ulen)):
                raise MxaFormatError(
                    f"blocks[{position}] offset/clen/ulen must be unsigned integers"
                )
            digest = fmt.validate_hash_hex(item["hash"], self.hash_algo)
            if clen < fmt.BLOCK_HEADER_SIZE:
                raise MxaValidationError(
                    f"blocks[{position}].clen is smaller than a block header"
                )
            if offset < data_offset or offset + clen > index_offset:
                raise MxaValidationError(
                    f"blocks[{position}] lies outside the data region (section 13.10)"
                )
            entries.append(
                fmt.BlockEntry(
                    id=position, offset=offset, clen=clen, ulen=ulen, hash=digest
                )
            )

        self._index = index
        self._index_bytes = raw
        self._block_entries = tuple(entries)
        self._validate_block_references()

    @property
    def index(self) -> dict[str, Any]:
        if self._index is None:
            self._load_index()
        assert self._index is not None
        return self._index

    @property
    def block_entries(self) -> tuple[fmt.BlockEntry, ...]:
        if self._block_entries is None:
            self._load_index()
        assert self._block_entries is not None
        return self._block_entries

    def _validate_block_references(self) -> None:
        if self._members is None or self._block_entries is None:
            return
        count = len(self._block_entries)
        for member in self._members:
            for block_id in member.blocks:
                if block_id >= count:
                    raise MxaFormatError(
                        f"member {member.path!r} references block {block_id}, "
                        f"but the index contains {count} block(s)"
                    )

    # -- block access ------------------------------------------------------

    def _block_entry(self, block_id: int) -> fmt.BlockEntry:
        entries = self.block_entries
        if not 0 <= block_id < len(entries):
            raise MxaFormatError(f"block id {block_id} is out of range")
        return entries[block_id]

    def _check_payload_supported(self) -> None:
        if self.feature_flags & fmt.FLAG_ENCRYPTED or self.header.get("enc_algo"):
            raise MxaUnsupportedError(
                "encrypted payload blocks are not supported by this reader"
            )
        if self.feature_flags & fmt.FLAG_MULTIVOLUME:
            raise MxaUnsupportedError(
                "multi-volume containers are not supported by this reader"
            )

    def _read_block_header(self, entry: fmt.BlockEntry) -> tuple[int, int, int]:
        """Read and validate one 8-byte block header; returns (len, algo, flags)."""
        self._fp.seek(entry.offset)
        raw = fmt.read_exact(self._fp, fmt.BLOCK_HEADER_SIZE)
        length, algo, flags, reserved = fmt.BLOCK_HEADER_STRUCT.unpack(raw)
        if reserved != 0:
            raise MxaValidationError(
                f"block {entry.id} has non-zero reserved field"
            )
        if flags & ~fmt.KNOWN_BLOCK_FLAGS:
            raise MxaValidationError(
                f"block {entry.id} has reserved block_flags set (0x{flags:02x})"
            )
        if flags & fmt.BLOCK_FLAG_ENCRYPTED:
            raise MxaUnsupportedError(f"block {entry.id} is encrypted")
        if algo not in fmt.ALGO_NAMES:
            raise MxaUnsupportedError(
                f"block {entry.id} uses unknown compression algo_id {algo}"
            )
        if fmt.BLOCK_HEADER_SIZE + length != entry.clen:
            raise MxaValidationError(
                f"block {entry.id} header length ({length}) disagrees with "
                f"Index clen ({entry.clen}) (section 13.11)"
            )
        if flags & fmt.BLOCK_FLAG_MMAP_OK:
            if algo != fmt.ALGO_RAW:
                raise MxaValidationError(
                    f"block {entry.id} is MMAP_OK but compressed (section 7.5)"
                )
            if entry.offset % fmt.MMAP_ALIGNMENT:
                raise MxaValidationError(
                    f"block {entry.id} is MMAP_OK but not 4096-byte aligned"
                )
        return length, algo, flags

    def _read_block_payload(
        self, entry: fmt.BlockEntry, *, verify: bool = True
    ) -> bytes:
        length, algo, _flags = self._read_block_header(entry)
        payload = fmt.read_exact(self._fp, length)
        raw = fmt.decompress_payload(algo, payload, entry.ulen)
        if verify:
            digest = hashlib.sha256(raw).hexdigest()
            if not hmac.compare_digest(digest, entry.hash):
                raise MxaIntegrityError(
                    f"block {entry.id} hash mismatch "
                    f"(computed {digest}, index says {entry.hash})"
                )
        return raw

    def read_block(self, block_id: int, *, verify: bool = True) -> bytes:
        """Return the uncompressed bytes of one block."""
        self._check_payload_supported()
        return self._read_block_payload(self._block_entry(block_id), verify=verify)

    def read_block_mmap(self, block_id: int, *, verify: bool = True) -> memoryview:
        """Return an mmap-backed view of an MMAP_OK block (section 11.1).

        The view remains valid until both the reader and the view are closed.
        """
        self._check_payload_supported()
        entry = self._block_entry(block_id)
        length, algo, flags = self._read_block_header(entry)
        if not flags & fmt.BLOCK_FLAG_MMAP_OK:
            raise MxaUnsupportedError(f"block {block_id} is not MMAP_OK")
        if algo != fmt.ALGO_RAW:  # already checked, kept for clarity
            raise MxaUnsupportedError(f"block {block_id} is compressed")
        if length == 0:
            return memoryview(b"")
        payload_offset = entry.offset + fmt.BLOCK_HEADER_SIZE
        granularity = getattr(mmap, "ALLOCATIONGRANULARITY", 1) or 1
        map_offset = payload_offset - payload_offset % granularity
        delta = payload_offset - map_offset
        mapping = mmap.mmap(
            self._fp.fileno(),
            delta + length,
            access=mmap.ACCESS_READ,
            offset=map_offset,
        )
        self._mmaps.append(mapping)
        view = memoryview(mapping)[delta : delta + length]
        if verify:
            digest = hashlib.sha256(view).hexdigest()
            if not hmac.compare_digest(digest, entry.hash):
                raise MxaIntegrityError(f"block {block_id} hash mismatch")
        return view

    # -- member access -----------------------------------------------------

    def read_member(self, path: str, *, verify: bool = True) -> bytes:
        """Return the uncompressed bytes of a member, verifying hashes."""
        self._check_payload_supported()
        member = self.find_member(path)
        if member is None:
            raise MxaFormatError(f"no member named {path!r}")
        chunks: list[bytes] = []
        total = 0
        for block_id in member.blocks:
            chunk = self._read_block_payload(
                self._block_entry(block_id), verify=verify
            )
            chunks.append(chunk)
            total += len(chunk)
        if total != member.size:
            raise MxaIntegrityError(
                f"member {path!r} holds {total} bytes but metadata says {member.size}"
            )
        data = b"".join(chunks)
        if verify:
            digest = hashlib.sha256(data).hexdigest()
            if not hmac.compare_digest(digest, member.hash):
                raise MxaIntegrityError(
                    f"member {path!r} hash mismatch "
                    f"(computed {digest}, metadata says {member.hash})"
                )
        return data

    def iter_members(self) -> Iterator[fmt.Member]:
        return iter(self.members)

    # -- manifest ----------------------------------------------------------

    def _manifest_parts(self) -> Iterator[bytes]:
        assert self._header_bytes is not None
        self.metadata  # ensure metadata bytes are loaded
        assert self._metadata_bytes is not None
        self.index  # ensure index bytes are loaded
        assert self._index_bytes is not None
        data_offset = self.header["data_offset"]
        index_offset = self.header["index_offset"]
        yield self._fixed_bytes
        yield self._header_bytes
        yield self._metadata_bytes
        remaining = index_offset - data_offset
        self._fp.seek(data_offset)
        while remaining > 0:
            chunk = self._fp.read(min(_READ_CHUNK, remaining))
            if not chunk:
                raise MxaFormatError("unexpected end of file in the data region")
            remaining -= len(chunk)
            yield chunk
        yield self._index_bytes

    def compute_manifest_sha256(self) -> str:
        """Recompute the section 9.1 manifest hash and return it as hex."""
        footer = self.footer
        digest = fmt.manifest_sha256(
            self._manifest_parts(),
            index_offset=self.header["index_offset"],
            index_length=self.header["index_length"],
            signature_offset=footer.signature_offset,
        )
        return digest.hex()

    # -- probe / info ------------------------------------------------------

    def probe(self, *, full: bool = False) -> dict[str, Any]:
        """Describe an archive without fully verifying it (section 10).

        Reads the fixed header, Header, Metadata and Index.  At most one data
        block (the ``root/magic`` member) is read, and it is decompressed only
        if it is not stored raw.  The footer is not read unless *full* is true.
        """
        fixed = self.fixed
        info: dict[str, Any] = {
            "path": self.path,
            "file_size": self.file_size,
            "version": fixed.version,
            "feature_flags": fixed.feature_flags,
            "feature_flags_names": [
                name
                for bit, name in fmt.FEATURE_FLAG_NAMES.items()
                if fixed.feature_flags & bit
            ],
            "header": dict(self.header),
            "custom": self.metadata.get("custom"),
            "member_count": len(self.members),
            "block_count": len(self.block_entries),
            "members": [
                {
                    "path": member.path,
                    "size": member.size,
                    "hash": member.hash,
                    "blocks": list(member.blocks),
                    "mime": member.mime,
                    "mtime": member.mtime,
                    "mode": member.mode,
                }
                for member in self.members
            ],
        }

        magic_bytes, magic_error = self._probe_magic_block()
        payload_magic: dict[str, Any] | None = None
        if magic_bytes is not None:
            payload_magic = {
                "member": "root/magic",
                "size": len(magic_bytes),
                "hex": magic_bytes.hex(),
                "preview": _preview(magic_bytes),
            }
        info["payload_magic"] = payload_magic
        info["payload_magic_error"] = magic_error

        if full:
            footer = self.footer
            info["footer"] = {
                "index_offset": footer.index_offset,
                "index_length": footer.index_length,
                "manifest_sha256": footer.manifest_sha256.hex(),
                "signature_offset": footer.signature_offset,
            }
        return info

    def _probe_magic_block(self) -> tuple[bytes | None, str | None]:
        if self.feature_flags & fmt.FLAG_ENCRYPTED or self.header.get("enc_algo"):
            return None, "container is encrypted"
        member = self.find_member("root/magic")
        if member is None:
            return None, "no root/magic member"
        if not member.blocks:
            return None, "root/magic member is empty"
        try:
            entry = self._block_entry(member.blocks[0])
            length, algo, _flags = self._read_block_header(entry)
            if algo == fmt.ALGO_RAW:
                # Probe fast path: no decompression at all.
                payload = fmt.read_exact(self._fp, length)
                if len(payload) != entry.ulen:
                    raise MxaIntegrityError("raw magic block size mismatch")
                digest = hashlib.sha256(payload).hexdigest()
                if not hmac.compare_digest(digest, entry.hash):
                    raise MxaIntegrityError("root/magic block hash mismatch")
                return payload, None
            # Compressed magic: decompress this one block only.
            return self._read_block_payload(entry), None
        except (MxaFormatError, MxaIntegrityError, MxaUnsupportedError) as exc:
            return None, str(exc)

    # -- extraction --------------------------------------------------------

    def extract(
        self,
        destination: str | os.PathLike[str],
        members: list[str] | None = None,
        *,
        verify: bool = True,
        preserve_mode: bool = False,
        preserve_mtime: bool = False,
    ) -> list[str]:
        """Extract all (or the named) members below *destination*.

        Paths are resolved with an explicit containment check so a malicious
        archive cannot write outside the destination directory.
        """
        destination = os.fspath(destination)
        os.makedirs(destination, exist_ok=True)
        selected = list(members) if members is not None else [
            member.path for member in self.members
        ]
        written: list[str] = []
        seen: set[str] = set()
        for path in selected:
            member = self.find_member(path)
            if member is None:
                raise MxaFormatError(f"no member named {path!r}")
            target = fmt.safe_member_destination(destination, path)
            normalised_target = os.path.normcase(target)
            if normalised_target in seen:
                raise MxaFormatError(
                    f"member path {path!r} collides with another member on "
                    f"this filesystem"
                )
            seen.add(normalised_target)
            data = self.read_member(path, verify=verify)
            parent = os.path.dirname(target)
            if parent:
                os.makedirs(parent, exist_ok=True)
            with open(target, "wb") as stream:
                stream.write(data)
            if preserve_mode and member.mode is not None:
                try:
                    os.chmod(target, member.mode)
                except OSError:
                    pass
            if preserve_mtime and member.mtime is not None:
                _apply_mtime(target, member.mtime)
            written.append(target)
        return written

    # -- full verification -------------------------------------------------

    def verify(self, *, verify_manifest: bool = True) -> dict[str, Any]:
        """Verify the whole archive and return a small summary.

        Reads the footer (which validates its magic and agreement with the
        Header), checks every block header, unpacks every block and checks its
        hash, re-reads every member to check size and member hash, and finally
        recomputes the trailer manifest hash.
        """
        footer = self.footer
        for entry in self.block_entries:
            self._read_block_payload(entry, verify=True)
        for member in self.members:
            self.read_member(member.path, verify=True)
        manifest = "skipped"
        if verify_manifest:
            computed = self.compute_manifest_sha256()
            if not hmac.compare_digest(
                computed, footer.manifest_sha256.hex()
            ):
                raise MxaIntegrityError(
                    "manifest_sha256 mismatch "
                    f"(computed {computed}, footer says "
                    f"{footer.manifest_sha256.hex()})"
                )
            manifest = "ok"
        return {
            "members": len(self.members),
            "blocks": len(self.block_entries),
            "manifest": manifest,
            "signature_offset": footer.signature_offset,
        }


def _preview(data: bytes, limit: int = 32) -> str:
    chunk = data[:limit]
    text = "".join(
        chr(byte) if 32 <= byte < 127 else "." for byte in chunk
    )
    suffix = "..." if len(data) > limit else ""
    return text + suffix


def _apply_mtime(path: str, timestamp: str) -> None:
    from datetime import datetime

    try:
        value = timestamp.replace("Z", "+00:00")
        parsed = datetime.fromisoformat(value).timestamp()
    except ValueError:
        return
    try:
        os.utime(path, (parsed, parsed))
    except OSError:
        pass


def probe(path: str | os.PathLike[str], *, full: bool = False) -> dict[str, Any]:
    """Convenience wrapper: probe an archive and close it."""
    with MxaReader(path) as reader:
        return reader.probe(full=full)
