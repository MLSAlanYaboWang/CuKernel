"""CuCm v1 — multi-architecture command module (``.cucm``).

A CuCm is an MXA container with a required one-line ``description`` and one
executable payload for each architecture::

    description
    x86_64/<name>.bin
    aarch64/<name>.bin
    meta                  optional key=value text

Both payloads are mandatory.  A payload may be an MXA-wrapped CuEx, a raw
CuEx image, or a PoEx container, and must declare an entry point.
"""

from __future__ import annotations

import os
import re
import struct
from typing import Any

from .errors import CucoError, CucmError
from .mxautil import (
    MXA_MAGIC,
    build_mxa,
    format_key_value_text,
    is_mxa,
    open_mxa,
    parse_key_value_text,
    validate_text,
)

__all__ = [
    "ARCHITECTURES",
    "build_cucm",
    "parse_cucm",
    "validate_payload",
]

ARCHITECTURES = ("x86_64", "aarch64")


class CucmInfo(dict):
    """Parsed CuCm metadata.

    A plain ``dict`` (all documented keys are present) with a convenience
    ``select(arch)`` method mirroring the ``"select"`` key.
    """

    def select(self, arch: str) -> bytes:
        return self["select"](arch)

_CUEX_MAGIC = b"CUEX\x00\x00\x00\x00"
_POEX_MAGIC = b"PoEx"
_PODL_MAGIC = b"PoDL"
_ARCH_CODE = {"x86_64": 1, "aarch64": 2}
_NAME_RE = re.compile(r"[A-Za-z0-9][A-Za-z0-9._-]*\Z")
_CU_MAGIC_SIZE = 64
_CU_HEADER_SIZE = 0x100
_PO_HEADER_SIZE = 128
_PO_MEMBER_SIZE = 128
_PO_MAX_MEMBERS = 16


def _validate_name(name: Any) -> str:
    if not isinstance(name, str):
        raise CucoError(f"command name must be text, got {type(name).__name__}")
    if not _NAME_RE.fullmatch(name):
        raise CucoError(
            f"invalid command name {name!r}: expected letters, digits, '.', '_' "
            "or '-', starting with a letter or digit"
        )
    if len(name.encode("utf-8")) > 255:
        raise CucoError(f"command name {name!r} exceeds 255 UTF-8 bytes")
    return name


def _validate_description(description: Any) -> str:
    return validate_text(
        description,
        "CuCm description",
        max_bytes=4096,
        one_line=True,
    )


def _validate_meta(meta: Any) -> str:
    if isinstance(meta, str):
        values = parse_key_value_text(meta, "CuCm meta")
        return format_key_value_text(values, "CuCm meta")
    if isinstance(meta, dict):
        return format_key_value_text(meta, "CuCm meta")
    raise CucoError(
        f"CuCm meta must be a dict or key=value text, got {type(meta).__name__}"
    )


def _parse_cu_magic(blob: bytes, label: str, expected_arch: str) -> None:
    """Validate the 64-byte ``root/magic`` of an MXA-wrapped CuEx."""
    if len(blob) < _CU_MAGIC_SIZE:
        raise CucmError(
            f"{label}: root/magic is {len(blob)} bytes; a 64-byte CuMagic is required"
        )
    (
        magic,
        version,
        header_size,
        kind,
        _flags,
        _abi,
        _manifest_size,
        _string_size,
        entry_segment,
        _entry_offset,
        _kernel_abi,
        arch,
        _sys,
        reserved,
    ) = struct.unpack_from("<8sHHHHIIIIQIHHI", blob, 0)
    if magic != _CUEX_MAGIC:
        raise CucmError(f"{label}: root/magic identifies {magic!r}, not a CuEx")
    if version != 1:
        raise CucmError(f"{label}: unsupported CuMagic version {version}")
    if header_size != _CU_MAGIC_SIZE:
        raise CucmError(f"{label}: CuMagic header_size is {header_size}, expected 64")
    if kind != 1:
        raise CucmError(f"{label}: CuMagic kind is {kind}, expected CuEx (1)")
    if reserved != 0:
        raise CucmError(f"{label}: CuMagic reserved word at offset 48 is not zero")
    if entry_segment == 0xFFFFFFFF:
        raise CucmError(f"{label}: CuEx declares no entry point")
    # Beta 1.1.0: arch at bytes 44..45, sys at 46..47.  Zero = legacy/native.
    if arch not in (0, _ARCH_CODE[expected_arch]):
        raise CucmError(
            f"{label}: payload arch code {arch} does not match member arch "
            f"{expected_arch}"
        )


def _validate_raw_cuex(blob: bytes, label: str) -> None:
    """Validate a bare ``CuHeader`` (256 bytes) with an entry point."""
    if len(blob) < _CU_HEADER_SIZE:
        raise CucmError(
            f"{label}: raw CuEx is {len(blob)} bytes; a 256-byte CuHeader is required"
        )
    if blob[:8] != _CUEX_MAGIC:
        raise CucmError(f"{label}: raw image magic is {blob[:8]!r}, not CUEX")
    format_major, _format_minor, kind, header_size = struct.unpack_from("<HHHH", blob, 8)
    if format_major != 1:
        raise CucmError(f"{label}: unsupported CuHeader format major {format_major}")
    if kind != 1:
        raise CucmError(f"{label}: CuHeader kind is {kind}, expected CuEx (1)")
    if header_size != _CU_HEADER_SIZE:
        raise CucmError(
            f"{label}: CuHeader header_size is {header_size}, expected 256"
        )
    entry_point = struct.unpack_from("<Q", blob, 0x50)[0]
    if entry_point == 0:
        raise CucmError(f"{label}: raw CuEx declares no entry point")


def _validate_poex(blob: bytes, label: str) -> None:
    if len(blob) < _PO_HEADER_SIZE:
        raise CucmError(f"{label}: PoEx is smaller than its 128-byte header")
    magic, version, kind, header_size, count, _flags, entry = struct.unpack_from(
        "<4sHHHHII", blob, 0
    )
    total_size, table_offset = struct.unpack_from("<QQ", blob, 20)
    if magic != _POEX_MAGIC:
        raise CucmError(f"{label}: Po container magic is {magic!r}, not PoEx")
    if version != 1 or header_size != _PO_HEADER_SIZE:
        raise CucmError(f"{label}: unsupported PoEx version/header size")
    if kind != 1:
        raise CucmError(f"{label}: Po kind is {kind}, expected PoEx (1)")
    if total_size != len(blob):
        raise CucmError(
            f"{label}: PoEx total_size is {total_size}, actual size is {len(blob)}"
        )
    if table_offset != _PO_HEADER_SIZE:
        raise CucmError(f"{label}: PoEx member table offset is {table_offset}")
    if not 0 < count <= _PO_MAX_MEMBERS:
        raise CucmError(f"{label}: invalid PoEx member count {count}")
    table_end = _PO_HEADER_SIZE + count * _PO_MEMBER_SIZE
    if table_end > len(blob):
        raise CucmError(f"{label}: PoEx member table is out of bounds")
    if entry >= count:
        raise CucmError(f"{label}: PoEx entry index {entry} is out of range")
    record = table_offset + entry * _PO_MEMBER_SIZE
    entry_kind = struct.unpack_from("<H", blob, record + 48)[0]
    if entry_kind not in (1, 3):  # CuEx member or nested PoEx member
        raise CucmError(
            f"{label}: PoEx entry member kind is {entry_kind}, expected CuEx or PoEx"
        )
    member_offset, member_size = struct.unpack_from("<QQ", blob, record + 56)
    if member_size == 0 or member_offset + member_size > len(blob):
        raise CucmError(f"{label}: PoEx entry member is out of bounds")
    member = blob[member_offset : member_offset + member_size]
    if not (
        member[:8] == _CUEX_MAGIC
        or member[: len(MXA_MAGIC)] == MXA_MAGIC
        or member[:4] == _POEX_MAGIC
    ):
        raise CucmError(f"{label}: PoEx entry member is not a CuEx or PoEx image")


def validate_payload(blob: Any, arch: str, label: str = "payload") -> bytes:
    """Validate a CuCm payload and return it as bytes.

    Accepts an MXA-wrapped CuEx, a raw CuEx, or a PoEx container, and requires
    a declared entry point.  *arch* must be ``x86_64`` or ``aarch64``.
    """
    if arch not in ARCHITECTURES:
        raise CucoError(f"unknown architecture {arch!r}; expected x86_64 or aarch64")
    if not isinstance(blob, (bytes, bytearray, memoryview)):
        raise CucmError(f"{label} must be bytes, got {type(blob).__name__}")
    data = bytes(blob)
    if not data:
        raise CucmError(f"{label} must not be empty")
    if is_mxa(data):
        try:
            with open_mxa(data) as reader:
                reader.verify()
                paths = [member.path for member in reader.members]
                if "root/magic" not in paths:
                    raise CucmError(f"{label}: MXA-wrapped CuEx has no root/magic member")
                _parse_cu_magic(reader.read_member("root/magic"), label, arch)
        except CucmError:
            raise
        except Exception as exc:
            raise CucmError(f"{label}: invalid MXA-wrapped payload: {exc}") from exc
        return data
    if data[:8] == _CUEX_MAGIC:
        _validate_raw_cuex(data, label)
        return data
    if data[:4] == _POEX_MAGIC:
        _validate_poex(data, label)
        return data
    raise CucmError(
        f"{label} is neither an MXA-wrapped CuEx, a raw CuEx, nor a PoEx container"
    )


def build_cucm(
    name: str,
    description: str,
    payloads: dict[str, bytes],
    meta: dict | None = None,
    resources: dict[str, bytes] | None = None,
) -> bytes:
    """Build a canonical CuCm container and return its bytes."""
    name = _validate_name(name)
    description = _validate_description(description)
    if not isinstance(payloads, dict):
        raise CucoError(
            f"payloads must be a dict of architecture -> bytes, got "
            f"{type(payloads).__name__}"
        )
    extra = sorted(set(payloads) - set(ARCHITECTURES))
    if extra:
        raise CucoError(
            "unsupported CuCm architecture key(s): " + ", ".join(map(repr, extra))
        )
    missing = [arch for arch in ARCHITECTURES if arch not in payloads]
    if missing:
        raise CucoError(
            "CuCm requires both architectures; missing " + ", ".join(missing)
        )
    members: dict[str, bytes] = {"description": description.encode("utf-8")}
    for arch in ARCHITECTURES:
        payload = validate_payload(payloads[arch], arch, f"CuCm {arch} payload")
        members[f"{arch}/{name}.bin"] = payload
    if meta is not None:
        members["meta"] = _validate_meta(meta).encode("utf-8")
    for path, blob in (resources or {}).items():
        if not isinstance(path, str) or not path.startswith("resource/"):
            raise CucoError(
                f"CuCm resource path {path!r} must start with 'resource/'")
        if ".." in path.split("/") or "\\" in path or path.endswith("/"):
            raise CucoError(f"CuCm resource path {path!r} is not safe")
        if not isinstance(blob, (bytes, bytearray, memoryview)):
            raise CucoError(f"CuCm resource {path!r} must be bytes")
        members[path] = bytes(blob)
    return build_mxa(members)


def parse_cucm(blob_or_path: Any) -> dict:
    """Parse and validate a CuCm.

    Returns a dict with ``name``, ``description``, ``members`` (``arch ->
    bytes``), ``payloads`` (an alias), ``meta`` (dict or ``None``),
    ``member_names``, and ``select(arch)``.
    """
    source_path = os.fspath(blob_or_path) if isinstance(blob_or_path, (str, os.PathLike)) else None
    try:
        with open_mxa(blob_or_path) as reader:
            reader.verify()
            paths = [member.path for member in reader.members]
            path_set = set(paths)

            description_path = "description"
            if description_path not in path_set:
                raise CucmError("CuCm is missing its required 'description' member")

            x86_members = [p for p in paths if p.startswith("x86_64/")]
            arm_members = [p for p in paths if p.startswith("aarch64/")]
            if not x86_members:
                raise CucmError("CuCm is missing the required x86_64 payload")
            if not arm_members:
                raise CucmError("CuCm is missing the required aarch64 payload")
            if len(x86_members) != 1:
                raise CucmError(
                    "CuCm must contain exactly one x86_64 payload, found "
                    + ", ".join(x86_members)
                )
            if len(arm_members) != 1:
                raise CucmError(
                    "CuCm must contain exactly one aarch64 payload, found "
                    + ", ".join(arm_members)
                )
            x86_path, arm_path = x86_members[0], arm_members[0]
            for path in (x86_path, arm_path):
                if not path.endswith(".bin"):
                    raise CucmError(f"CuCm payload member {path!r} must end with '.bin'")
            x86_name = x86_path[len("x86_64/") : -len(".bin")]
            arm_name = arm_path[len("aarch64/") : -len(".bin")]
            if x86_name != arm_name:
                raise CucmError(
                    f"CuCm payload names disagree: {x86_name!r} vs {arm_name!r}"
                )
            name = _validate_name(x86_name)

            allowed = {"description", "meta", x86_path, arm_path}
            unknown = sorted(
                path for path in path_set
                if path not in allowed and not path.startswith("resource/"))
            if unknown:
                raise CucmError("unexpected CuCm member(s): " + ", ".join(unknown))

            description_bytes = reader.read_member(description_path)
            try:
                description = description_bytes.decode("utf-8")
            except UnicodeDecodeError as exc:
                raise CucmError(f"CuCm description is not valid UTF-8: {exc}") from exc
            description = _validate_description(description)

            members: dict[str, bytes] = {}
            for arch, path in (("x86_64", x86_path), ("aarch64", arm_path)):
                members[arch] = validate_payload(
                    reader.read_member(path), arch, f"CuCm {arch} payload {path!r}"
                )

            meta_values: dict[str, str] | None = None
            if "meta" in path_set:
                meta_bytes = reader.read_member("meta")
                try:
                    meta_text = meta_bytes.decode("utf-8")
                except UnicodeDecodeError as exc:
                    raise CucmError(f"CuCm meta is not valid UTF-8: {exc}") from exc
                meta_values = parse_key_value_text(meta_text, "CuCm meta")

            def select(arch: str) -> bytes:
                if arch not in members:
                    raise CucoError(
                        f"CuCm {name!r} has no {arch!r} payload; available: "
                        + ", ".join(sorted(members))
                    )
                return members[arch]

            resources = {
                path: reader.read_member(path)
                for path in paths if path.startswith("resource/")
            }
            return CucmInfo(
                {
                    "name": name,
                    "description": description,
                    "members": members,
                    "payloads": members,
                    "meta": meta_values,
                    "resources": resources,
                    "member_names": sorted(paths),
                    "path": source_path,
                    "select": select,
                }
            )
    except CucmError:
        raise
    except CucoError:
        raise
    except Exception as exc:
        raise CucmError(f"invalid CuCm container: {exc}") from exc
