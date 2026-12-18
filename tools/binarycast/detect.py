"""Input format detection plus inspect/verify for existing Cu containers."""

from __future__ import annotations

import hashlib
import struct
from dataclasses import dataclass, field
from pathlib import Path

from . import ar, cuex_writer, elf, pe
from .common import (
    ARCH_AARCH64,
    ARCH_ANY,
    ARCH_NAMES,
    ARCH_X86_64,
    BinaryCastError,
    KIND_BY_MAGIC,
    KIND_NAMES,
    MxaError,
    MxaReader,
    SYS_ANY,
    SYS_CU,
    SYS_NT,
    align_up,
    is_power_of_two,
    kind_name,
    read_cstr,
    require,
)

MXA_MAGIC = b"MXA\x00\x00\x00\x00\x00"
PO_MAGICS = {b"PoEx": "poex", b"PoDL": "podl"}

ELF_MAGIC = b"\x7fELF"
ELF64 = 2
ELFDATA2LSB = 1
ET_EXEC = 2
ET_DYN = 3
ET_REL = 1
EM_X86_64 = 62
EM_AARCH64 = 183

PE_SIGNATURE = b"PE\x00\x00"
PE32_MAGIC = 0x10B
PE32PLUS_MAGIC = 0x20B
IMAGE_FILE_DLL = 0x2000

PO_HEADER = struct.Struct("<4sHHHHIIQQ92s")
PO_MEMBER = struct.Struct("<48sHHIQQQ32s16s")
PO_HEADER_SIZE = 128
PO_MEMBER_SIZE = 128
PO_MAX_MEMBERS = 16
PO_KIND_POEX = 1
PO_KIND_PODL = 2
PO_MEMBER_CUEX = 1
PO_MEMBER_POEX = 3
PO_MEMBER_PODL = 4

CUPACK_HEADER_SIZE = 256
CUPACK_TOC_SIZE = 64
CUPACK_TOC_FLAG_COMPRESSED = 0x10
CUPACK_TOC_FLAG_HASHED = 0x20
CUPACK_TOC_FLAG_ZERO_FILL = 0x40
CUPACK_TOC_FLAG_SYNTHETIC = 0x80
CUPACK_KNOWN_FLAGS = 0x1FF


@dataclass
class Detection:
    path: Path
    format: str
    container: str
    kind: str | None
    arch: int
    sys: int
    entry: int | None
    size: int
    detail: str = ""
    extra: dict = field(default_factory=dict)


# ---------------------------------------------------------------------------
# Detection
# ---------------------------------------------------------------------------


def _arch_from_elf(machine: int) -> int:
    if machine == EM_X86_64:
        return ARCH_X86_64
    if machine == EM_AARCH64:
        return ARCH_AARCH64
    return ARCH_ANY


def _detect_elf(raw: bytes, path: Path) -> Detection:
    if len(raw) < 20:
        return Detection(path, "elf-invalid", "elf", None, ARCH_ANY, SYS_ANY,
                         None, len(raw), "truncated ELF header")
    if raw[4] != ELF64 or raw[5] != ELFDATA2LSB:
        return Detection(path, "elf-invalid", "elf", None, ARCH_ANY, SYS_ANY,
                         None, len(raw), "not a little-endian ELF64 file")
    e_type, machine = struct.unpack_from("<HH", raw, 16)
    entry = struct.unpack_from("<Q", raw, 24)[0] if len(raw) >= 32 else 0
    arch = _arch_from_elf(machine)
    if e_type == ET_REL:
        kind = "cusl"
        detail = "ET_REL"
    elif path.suffix.lower() == ".so" or ".so." in path.name:
        kind = "cudl"
        detail = "ET_DYN" if e_type == ET_DYN else f"e_type={e_type}"
    elif e_type == ET_EXEC:
        kind = "cuex"
        detail = "ET_EXEC"
    elif e_type == ET_DYN:
        kind = "cudl" if entry == 0 else "cuex"
        detail = "ET_DYN"
    else:
        kind = None
        detail = f"e_type={e_type}"
    return Detection(path, "elf64", "elf", kind, arch, SYS_CU, entry,
                     len(raw), detail,
                     {"e_type": e_type, "machine": machine})


def _detect_pe(raw: bytes, path: Path) -> Detection:
    if len(raw) < 0x40:
        return Detection(path, "pe-invalid", "pe", None, ARCH_ANY, SYS_ANY,
                         None, len(raw), "truncated DOS header")
    e_lfanew = struct.unpack_from("<I", raw, 0x3C)[0]
    if e_lfanew + 24 > len(raw) or raw[e_lfanew:e_lfanew + 4] != PE_SIGNATURE:
        return Detection(path, "pe-invalid", "pe", None, ARCH_ANY, SYS_ANY,
                         None, len(raw), "missing PE signature")
    machine, section_count, _timestamp, _symtab, _nsyms, optional_size, \
        characteristics = struct.unpack_from("<HHIIIHH", raw, e_lfanew + 4)
    arch = ARCH_X86_64 if machine == 0x8664 else (
        ARCH_AARCH64 if machine == 0xAA64 else ARCH_ANY)
    kind = "cudl" if characteristics & IMAGE_FILE_DLL else "cuex"
    optional = e_lfanew + 24
    magic = struct.unpack_from("<H", raw, optional)[0] if optional + 2 <= len(raw) else 0
    fmt = "pe32+" if magic == PE32PLUS_MAGIC else (
        "pe32" if magic == PE32_MAGIC else "pe-invalid")
    entry = 0
    image_base = 0
    if magic == PE32PLUS_MAGIC and optional + 112 <= len(raw):
        entry_rva = struct.unpack_from("<I", raw, optional + 16)[0]
        image_base = struct.unpack_from("<Q", raw, optional + 24)[0]
        entry = image_base + entry_rva
    elif magic == PE32_MAGIC and optional + 96 <= len(raw):
        entry_rva = struct.unpack_from("<I", raw, optional + 16)[0]
        image_base = struct.unpack_from("<I", raw, optional + 28)[0]
        entry = image_base + entry_rva
    return Detection(path, fmt, "pe", kind, arch, SYS_NT, entry, len(raw),
                     f"machine=0x{machine:04x}",
                     {"machine": machine, "sections": section_count,
                      "characteristics": characteristics,
                      "optional_magic": magic,
                      "image_base": image_base,
                      "optional_size": optional_size})


def _detect_mxa(path: Path, size: int) -> Detection:
    try:
        with MxaReader(path) as archive:
            paths = {member.path for member in archive.members}
            if "root/magic" in paths:
                blob = archive.read_member("root/magic", verify=False)
                if len(blob) >= 48 and blob[:4] in (b"CUEX", b"CUDL",
                                                    b"CUSL", b"CUKM"):
                    kind_number = struct.unpack_from("<H", blob, 12)[0]
                    header_size = struct.unpack_from("<H", blob, 10)[0]
                    arch = struct.unpack_from("<H", blob, 44)[0]
                    sys = struct.unpack_from("<H", blob, 46)[0]
                    if kind_number not in KIND_NAMES:
                        kind_number = KIND_BY_MAGIC.get(blob[:8], 0)
                    return Detection(
                        path, "mxa-" + kind_name(kind_number), "mxa",
                        kind_name(kind_number), arch, sys, None, size,
                        f"CuMagic header_size={header_size}",
                        {"header_size": header_size,
                         "members": len(paths)})
            if "description" in paths and any(
                    name.startswith("x86_64/") and name.endswith(".bin")
                    for name in paths) and any(
                    name.startswith("aarch64/") and name.endswith(".bin")
                    for name in paths):
                return Detection(path, "mxa-cucm", "mxa", "cucm",
                                 ARCH_ANY, SYS_ANY, None, size,
                                 "command module", {"members": len(paths)})
            if {"belonging", "arch", "version", "rely"} <= paths and any(
                    name.startswith("prog/") for name in paths):
                return Detection(path, "mxa-cupk", "mxa", "cupk",
                                 ARCH_ANY, SYS_ANY, None, size,
                                 "software package", {"members": len(paths)})
            if {"32x32.png", "64x64.png", "128x128.png"} <= paths:
                return Detection(path, "mxa-cuic", "mxa", "cuic",
                                 ARCH_ANY, SYS_ANY, None, size,
                                 "icon archive", {"members": len(paths)})
            if "font.bin" in paths:
                return Detection(path, "mxa-cufo", "mxa", "cufo",
                                 ARCH_ANY, SYS_ANY, None, size,
                                 "bitmap font", {"members": len(paths)})
            if "driver.tab" in paths and any(
                    name.startswith("x86_64/") and name.endswith(".drv")
                    for name in paths) and any(
                    name.startswith("aarch64/") and name.endswith(".drv")
                    for name in paths):
                return Detection(path, "mxa-cudv", "mxa", "cudv",
                                 ARCH_ANY, SYS_ANY, None, size,
                                 "driver package", {"members": len(paths)})
            return Detection(path, "mxa", "mxa", None, ARCH_ANY, SYS_ANY,
                             None, size, "MXA container",
                             {"members": len(paths)})
    except MxaError as exc:
        raise BinaryCastError(f"{path}: malformed MXA container: {exc}")


def _detect_po(raw: bytes, path: Path) -> Detection:
    if len(raw) < PO_HEADER_SIZE:
        return Detection(path, "po-invalid", "po", None, ARCH_ANY, SYS_ANY,
                         None, len(raw), "truncated Po header")
    fields = PO_HEADER.unpack_from(raw, 0)
    magic, version, kind, header_size, count, _flags, entry, total_size, \
        table_offset, _reserved = fields
    kind_name_text = PO_MAGICS.get(magic, "po-invalid")
    if kind_name_text == "podl" and path.suffix.lower() == ".posl":
        kind_name_text = "posl"
    entry_value = entry if kind == PO_KIND_POEX else None
    return Detection(path, kind_name_text, "po", kind_name_text,
                     ARCH_ANY, SYS_ANY, entry_value, len(raw),
                     f"members={count}",
                     {"version": version, "kind": kind,
                      "header_size": header_size, "count": count,
                      "total_size": total_size,
                      "table_offset": table_offset})


def _detect_cupack(raw: bytes, path: Path) -> Detection | None:
    if len(raw) < CUPACK_HEADER_SIZE:
        return None
    magic = raw[:8]
    kind_number = KIND_BY_MAGIC.get(magic)
    if kind_number is None:
        return None
    header_size = struct.unpack_from("<H", raw, 14)[0]
    if header_size != CUPACK_HEADER_SIZE:
        return None
    version = struct.unpack_from("<H", raw, 8)[0]
    entry = struct.unpack_from("<Q", raw, 80)[0]
    return Detection(path, "cupack-" + kind_name(kind_number), "cupack",
                     kind_name(kind_number), ARCH_ANY, SYS_ANY, entry,
                     len(raw), f"CuPack format_major={version}",
                     {"kind": kind_number, "format_major": version})


def detect(path: Path) -> Detection:
    path = Path(path)
    if not path.is_file():
        raise BinaryCastError(f"input does not exist: {path}")
    raw = path.read_bytes()
    if raw[:8] == b"!<arch>\n":
        return Detection(path, "ar", "ar", "cusl", ARCH_ANY, SYS_CU, None,
                         len(raw), "static archive")
    if raw[:8] == b"!<thin>\n":
        return Detection(path, "ar-thin", "ar", "cusl", ARCH_ANY, SYS_CU,
                         None, len(raw),
                         "thin archives are not supported")
    if raw[:4] == ELF_MAGIC:
        return _detect_elf(raw, path)
    if raw[:2] == b"MZ":
        return _detect_pe(raw, path)
    if raw[:8] == MXA_MAGIC:
        return _detect_mxa(path, len(raw))
    if raw[:4] in PO_MAGICS:
        return _detect_po(raw, path)
    cupack = _detect_cupack(raw, path)
    if cupack is not None:
        return cupack
    return Detection(path, "raw", "raw", None, ARCH_ANY, SYS_CU, None,
                     len(raw), "unrecognised binary")


# ---------------------------------------------------------------------------
# Po containers
# ---------------------------------------------------------------------------


def _po_members(raw: bytes, header) -> list[dict]:
    magic, version, kind, header_size, count, flags, entry, total_size, \
        table_offset, _reserved = header
    require(len(raw) >= PO_HEADER_SIZE, "Po container is smaller than its header")
    require(version == 1 and header_size == PO_HEADER_SIZE,
            f"unsupported Po version/header ({version}/{header_size})")
    require(magic in PO_MAGICS, "bad Po magic")
    expected_kind = PO_KIND_POEX if magic == b"PoEx" else PO_KIND_PODL
    require(kind == expected_kind, "Po magic and kind disagree")
    require(total_size == len(raw), "Po total_size mismatch")
    require(table_offset == PO_HEADER_SIZE,
            f"Po member table offset is {table_offset}, expected 128")
    require(0 < count <= PO_MAX_MEMBERS, f"bad Po member count {count}")
    table_end = PO_HEADER_SIZE + count * PO_MEMBER_SIZE
    require(table_end <= len(raw), "Po member table is out of bounds")
    if kind == PO_KIND_POEX:
        require(entry < count, "PoEx entry index is out of range")
    else:
        require(entry == 0xFFFFFFFF, "PoDL must not have an entry")
    members: list[dict] = []
    names: set[str] = set()
    ranges: list[tuple[int, int]] = []
    for index in range(count):
        offset = table_offset + index * PO_MEMBER_SIZE
        (raw_name, member_kind, member_flags, reserved, member_offset,
         member_size, image_base, digest, reserved2) = PO_MEMBER.unpack_from(
            raw, offset)
        name = raw_name.split(b"\x00", 1)[0].decode("utf-8")
        require(name and name not in names,
                f"empty or duplicate Po member name at index {index}")
        names.add(name)
        require(member_kind in (PO_MEMBER_CUEX, PO_MEMBER_PODL,
                                PO_MEMBER_POEX),
                f"Po member {name!r} has an unknown kind")
        require(member_flags <= 1, f"Po member {name!r} has bad flags")
        require(reserved == 0 and reserved2 == b"\x00" * 16,
                f"Po member {name!r} has non-zero reserved fields")
        require(member_offset >= table_end and member_offset % 16 == 0,
                f"Po member {name!r} has a bad offset")
        require(member_size != 0 and
                member_offset + member_size <= len(raw),
                f"Po member {name!r} is out of bounds")
        data = raw[member_offset:member_offset + member_size]
        require(hashlib.sha256(data).digest() == digest,
                f"Po member {name!r} hash mismatch")
        if data[:8] == MXA_MAGIC:
            detected = PO_MEMBER_CUEX
        elif data[:4] == b"PoEx":
            detected = PO_MEMBER_POEX
        elif data[:4] == b"PoDL":
            detected = PO_MEMBER_PODL
        else:
            detected = None
        require(detected == member_kind,
                f"Po member {name!r} kind/magic mismatch")
        ranges.append((member_offset, member_offset + member_size))
        members.append({
            "name": name, "kind": member_kind, "flags": member_flags,
            "offset": member_offset, "size": member_size,
            "image_base": image_base,
        })
    ranges.sort()
    for previous, current in zip(ranges, ranges[1:]):
        require(previous[1] <= current[0], "Po members overlap")
    if kind == PO_KIND_POEX:
        entry_kind = members[entry]["kind"]
        require(entry_kind in (PO_MEMBER_CUEX, PO_MEMBER_POEX),
                "PoEx entry member must be a CuEx or PoEx")
    else:
        require(all(member["kind"] != PO_MEMBER_POEX for member in members),
                "a PoDL/PoSL must not contain a PoEx member")
    return members


def _inspect_po(path: Path) -> dict:
    raw = path.read_bytes()
    header = PO_HEADER.unpack_from(raw, 0)
    members = _po_members(raw, header)
    label = "poex" if header[0] == b"PoEx" else "podl"
    if label == "podl" and path.suffix.lower() == ".posl":
        label = "posl"
    return {
        "format": label,
        "kind": label,
        "arch": ARCH_ANY,
        "sys": SYS_ANY,
        "entry": (members[header[6]]["name"]
                  if header[2] == PO_KIND_POEX else None),
        "entry_index": header[6] if header[2] == PO_KIND_POEX else None,
        "members": len(members),
        "objects": 0,
        "segments": 0,
        "symbols": 0,
        "imports": 0,
        "exports": 0,
        "member_names": [member["name"] for member in members],
    }


def _verify_po(path: Path) -> dict:
    summary = _inspect_po(path)
    summary["verify"] = "ok"
    return summary


# ---------------------------------------------------------------------------
# Raw CuPack containers
# ---------------------------------------------------------------------------


def _parse_cupack(raw: bytes, path: Path, verify_hashes: bool) -> dict:
    require(len(raw) >= CUPACK_HEADER_SIZE,
            f"{path.name}: file is smaller than the CuPack header")
    magic = raw[:8]
    kind_number = KIND_BY_MAGIC.get(magic)
    require(kind_number is not None, f"{path.name}: bad CuPack magic")
    format_major, format_minor = struct.unpack_from("<HH", raw, 8)
    kind, header_size = struct.unpack_from("<HH", raw, 12)
    require(kind == kind_number, f"{path.name}: CuPack kind/magic disagree")
    require(header_size == CUPACK_HEADER_SIZE and format_major == 1,
            f"{path.name}: unsupported CuPack header/version")
    file_size = struct.unpack_from("<Q", raw, 32)[0]
    toc_offset = struct.unpack_from("<Q", raw, 40)[0]
    toc_count = struct.unpack_from("<I", raw, 48)[0]
    toc_entry_size, toc_reserved = struct.unpack_from("<HH", raw, 52)
    string_offset, string_size = struct.unpack_from("<QQ", raw, 56)
    data_offset = struct.unpack_from("<Q", raw, 72)[0]
    entry_point = struct.unpack_from("<Q", raw, 80)[0]
    image_base = struct.unpack_from("<Q", raw, 88)[0]
    header_digest = raw[112:144]
    require(file_size == len(raw),
            f"{path.name}: CuPack file_size {file_size} != {len(raw)}")
    require(toc_offset == CUPACK_HEADER_SIZE,
            f"{path.name}: CuPack toc_offset is {toc_offset}, expected 256")
    require(toc_entry_size == CUPACK_TOC_SIZE and toc_reserved == 0,
            f"{path.name}: unsupported CuPack TOC entry size")
    require(toc_count <= 1_000_000,
            f"{path.name}: implausible CuPack TOC count {toc_count}")
    require(toc_offset + toc_count * toc_entry_size <= len(raw),
            f"{path.name}: CuPack TOC is out of bounds")
    require(string_offset <= len(raw) and
            string_size <= len(raw) - string_offset,
            f"{path.name}: CuPack string table is out of bounds")
    require(data_offset % 8 == 0 and data_offset >= string_offset + string_size
            and data_offset <= len(raw),
            f"{path.name}: CuPack data_offset is invalid")
    if verify_hashes:
        header = bytearray(raw[:CUPACK_HEADER_SIZE])
        header[112:144] = b"\x00" * 32
        require(hashlib.sha256(bytes(header)).digest() == header_digest,
                f"{path.name}: CuPack header digest mismatch")
    strings = raw[string_offset:string_offset + string_size]
    entries: list[dict] = []
    names: set[bytes] = set()
    previous_name: bytes | None = None
    for index in range(toc_count):
        offset = toc_offset + index * toc_entry_size
        (name_offset, name_length, flags, member_offset, stored_size,
         logical_size, compression, alignment, digest,
         reserved) = struct.unpack_from("<IHHQQQII16sQ", raw, offset)
        require(name_offset + name_length <= string_size,
                f"{path.name}: CuPack member {index} name is out of bounds")
        name = strings[name_offset:name_offset + name_length]
        require(name and b"\x00" not in name,
                f"{path.name}: CuPack member {index} has an invalid name")
        try:
            name.decode("utf-8")
        except UnicodeDecodeError:
            raise BinaryCastError(
                f"{path.name}: CuPack member {index} name is not UTF-8")
        require(name not in names,
                f"{path.name}: duplicate CuPack member {name!r}")
        names.add(name)
        if previous_name is not None:
            require(previous_name < name,
                    f"{path.name}: CuPack TOC is not sorted by name")
        previous_name = name
        require((flags & ~CUPACK_KNOWN_FLAGS) == 0,
                f"{path.name}: CuPack member {name!r} has unknown flags")
        require(reserved == 0,
                f"{path.name}: CuPack member {name!r} has reserved bits")
        require(alignment == 0 or
                (is_power_of_two(alignment) and 8 <= alignment <= 2 * 1024 * 1024),
                f"{path.name}: CuPack member {name!r} has bad alignment")
        if alignment and member_offset % alignment != 0:
            raise BinaryCastError(
                f"{path.name}: CuPack member {name!r} offset is not aligned")
        require(member_offset <= len(raw) and
                stored_size <= len(raw) - member_offset,
                f"{path.name}: CuPack member {name!r} data is out of bounds")
        if flags & CUPACK_TOC_FLAG_ZERO_FILL:
            require(stored_size == 0,
                    f"{path.name}: zero-fill member {name!r} has file bytes")
        require(stored_size <= logical_size,
                f"{path.name}: CuPack member {name!r} stored_size > logical_size")
        require(((flags & CUPACK_TOC_FLAG_COMPRESSED) != 0) == (compression != 0),
                f"{path.name}: CuPack member {name!r} compression flags disagree")
        if (flags & CUPACK_TOC_FLAG_HASHED) and verify_hashes:
            data = raw[member_offset:member_offset + stored_size]
            require(hashlib.sha256(data).digest()[:16] == digest,
                    f"{path.name}: CuPack member {name!r} digest mismatch")
        entries.append({
            "name": name.decode("utf-8"), "flags": flags,
            "offset": member_offset, "stored_size": stored_size,
            "logical_size": logical_size, "compression": compression,
            "alignment": alignment,
        })
    return {
        "format": "cupack-" + kind_name(kind),
        "container": "cupack",
        "kind": kind_name(kind),
        "arch": ARCH_ANY,
        "sys": SYS_ANY,
        "entry": entry_point,
        "image_base": image_base,
        "members": len(entries),
        "toc_count": toc_count,
        "segments": sum(1 for entry in entries
                        if entry["flags"] & 0x0002),
        "imports": 0,
        "exports": 0,
        "symbols": 0,
        "member_names": [entry["name"] for entry in entries],
    }


# ---------------------------------------------------------------------------
# MXA package inspection / verification
# ---------------------------------------------------------------------------


def _read_mxa_members(path: Path) -> tuple[list[str], dict[str, int], MxaReader]:
    archive = MxaReader(path)
    return ([member.path for member in archive.members],
            {member.path: member.size for member in archive.members},
            archive)


def _inspect_mxa_package(path: Path, kind: str) -> dict:
    try:
        with MxaReader(path) as archive:
            paths = [member.path for member in archive.members]
            sizes = {member.path: member.size for member in archive.members}
            summary = {
                "format": "mxa-" + kind,
                "kind": kind,
                "arch": ARCH_ANY,
                "sys": SYS_ANY,
                "entry": None,
                "members": len(paths),
                "segments": 0,
                "objects": 0,
                "symbols": 0,
                "imports": 0,
                "exports": 0,
                "member_names": paths,
            }
            if kind == "cucm":
                summary["payload_members"] = [
                    name for name in paths
                    if (name.startswith("x86_64/") or
                        name.startswith("aarch64/")) and name.endswith(".bin")]
            elif kind == "cupk":
                summary["payload_members"] = [
                    name for name in paths if name.startswith("prog/")]
            elif kind == "cuic":
                summary["payload_members"] = [
                    name for name in paths if name.endswith(".png")]
            elif kind == "cufo":
                summary["payload_members"] = ["font.bin"]
            elif kind == "cudv":
                summary["payload_members"] = [
                    name for name in paths if name.endswith(".drv")]
            return summary
    except MxaError as exc:
        raise BinaryCastError(f"{path}: cannot read MXA container: {exc}")


def _verify_mxa_package(path: Path, kind: str) -> dict:
    try:
        with MxaReader(path) as archive:
            archive.verify()
            paths = [member.path for member in archive.members]
            path_set = set(paths)
            if kind == "cucm":
                description = archive.read_member("description", verify=False)
                require(1 <= len(description) <= 4096 and
                        b"\x00" not in description,
                        "CuCm description is empty, too large, or contains NUL")
                stem = path.stem
                x86 = f"x86_64/{stem}.bin"
                arm = f"aarch64/{stem}.bin"
                if x86 not in path_set:
                    x86 = next((name for name in paths
                                if name.startswith("x86_64/") and
                                name.endswith(".bin")), "")
                if arm not in path_set:
                    arm = next((name for name in paths
                                if name.startswith("aarch64/") and
                                name.endswith(".bin")), "")
                require(x86 and arm, "CuCm is missing an arch payload")
                for member in (x86, arm):
                    payload = archive.read_member(member, verify=False)
                    require(payload[:8] == MXA_MAGIC or payload[:4] in PO_MAGICS,
                            f"CuCm payload {member!r} is not CuEx/PoEx")
            elif kind == "cupk":
                for name in ("belonging", "arch", "version", "rely"):
                    require(name in path_set, f"CuPk is missing {name}")
                    archive.read_member(name, verify=False)
                programs = [name for name in paths if name.startswith("prog/")]
                require(programs, "CuPk has no prog/ member")
                allowed = (".cuex", ".cudl", ".cusl", ".poex", ".podl",
                           ".posl", ".cudv", ".cuss", ".cucm")
                for name in programs:
                    require(name.lower().endswith(allowed),
                            f"CuPk prog member {name!r} has an unsupported type")
            elif kind == "cuic":
                for name in ("32x32.png", "64x64.png", "128x128.png"):
                    require(name in path_set, f"CuIc is missing {name}")
                    payload = archive.read_member(name, verify=False)
                    require(payload[:8] == b"\x89PNG\r\n\x1a\n",
                            f"CuIc member {name!r} is not a PNG")
            elif kind == "cufo":
                require(path_set == {"font.bin"} or path_set == {"font.bin", "meta"},
                        "CuFont extra members are not allowed")
                font = archive.read_member("font.bin", verify=False)
                require(len(font) >= 64 and font[:4] == b"CUF1",
                        "CuFont font.bin has a bad CUF1 header")
            elif kind == "cudv":
                for name in ("description", "driver.tab"):
                    require(name in path_set, f"CuDv is missing {name}")
                    archive.read_member(name, verify=False)
                for arch in ("x86_64", "aarch64"):
                    members = [name for name in paths
                               if name.startswith(arch + "/") and
                               name.endswith(".drv")]
                    require(len(members) == 1,
                            f"CuDv needs one {arch} .drv payload")
                    require(archive.read_member(members[0], verify=False),
                            f"CuDv {arch} payload is empty")
            return {
                "format": "mxa-" + kind,
                "kind": kind,
                "arch": ARCH_ANY,
                "sys": SYS_ANY,
                "entry": None,
                "members": len(paths),
                "segments": 0,
                "objects": 0,
                "symbols": 0,
                "imports": 0,
                "exports": 0,
                "verify": "ok",
            }
    except MxaError as exc:
        raise BinaryCastError(f"{path}: MXA verification failed: {exc}")


# ---------------------------------------------------------------------------
# Public inspect / verify dispatch
# ---------------------------------------------------------------------------


def inspect(detection: Detection) -> dict:
    path = detection.path
    if detection.container == "elf":
        if detection.format != "elf64":
            return _basic_summary(detection)
        try:
            if detection.extra.get("e_type") == ET_REL:
                return elf.inspect_relocatable(path)
            return elf.inspect(path)
        except BinaryCastError as exc:
            summary = _basic_summary(detection)
            summary["note"] = str(exc)
            return summary
    if detection.container == "pe":
        if detection.format != "pe32+":
            summary = _basic_summary(detection)
            summary["note"] = "PE32 images are detected but not converted"
            return summary
        try:
            return pe.inspect(path)
        except BinaryCastError as exc:
            summary = _basic_summary(detection)
            summary["note"] = str(exc)
            return summary
    if detection.container == "ar":
        try:
            return ar.inspect(path)
        except BinaryCastError as exc:
            summary = _basic_summary(detection)
            summary["note"] = str(exc)
            return summary
    if detection.container == "po":
        return _inspect_po(path)
    if detection.container == "cupack":
        return _parse_cupack(path.read_bytes(), path, verify_hashes=False)
    if detection.container == "mxa":
        if detection.kind in ("cuex", "cudl", "cusl", "cukm"):
            try:
                return cuex_writer.inspect_mxa(path)
            except BinaryCastError as exc:
                summary = _basic_summary(detection)
                summary["note"] = str(exc)
                return summary
        if detection.kind in ("cucm", "cupk", "cuic"):
            return _inspect_mxa_package(path, detection.kind)
        summary = _basic_summary(detection)
        with MxaReader(path) as archive:
            summary["member_names"] = [member.path for member in archive.members]
            summary["members"] = len(summary["member_names"])
        return summary
    return _basic_summary(detection)


def verify(detection: Detection) -> dict:
    path = detection.path
    if detection.container == "po":
        return _verify_po(path)
    if detection.container == "cupack":
        return _parse_cupack(path.read_bytes(), path, verify_hashes=True)
    if detection.container == "mxa":
        if detection.kind in ("cuex", "cudl", "cusl", "cukm"):
            summary = cuex_writer.verify_file(path)
            summary["verify"] = "ok"
            return summary
        if detection.kind in ("cucm", "cupk", "cuic"):
            return _verify_mxa_package(path, detection.kind)
        try:
            with MxaReader(path) as archive:
                archive.verify()
        except MxaError as exc:
            raise BinaryCastError(f"{path}: MXA verification failed: {exc}")
        summary = _basic_summary(detection)
        summary["verify"] = "ok"
        return summary
    raise BinaryCastError(
        f"{path}: --verify applies to Cu containers (CuEx/CuDL/CuSL/CuKm/"
        "CuCm/CuPk/CuIc/PoEx/PoDL) or to converted output, not to a host "
        "binary")


def _basic_summary(detection: Detection) -> dict:
    summary = {
        "format": detection.format,
        "kind": detection.kind,
        "arch": detection.arch,
        "sys": detection.sys,
        "entry": detection.entry,
        "members": detection.extra.get("members", 0),
        "segments": 0,
        "objects": 0,
        "symbols": 0,
        "imports": detection.extra.get("imports", 0),
        "exports": detection.extra.get("exports", 0),
    }
    if "machine" in detection.extra:
        summary["machine"] = detection.extra["machine"]
    if "sections" in detection.extra:
        summary["sections"] = detection.extra["sections"]
    if "image_base" in detection.extra:
        summary["image_base"] = detection.extra["image_base"]
    return summary
