#!/usr/bin/env python3
"""CuLinker - link ELF64 relocatable objects into an MXA-packaged CuEx.

The output follows ``docs/formats/MXA-DRAFT.md``:

    root/magic      CuMagic (64 bytes)
    root/manifest   CuManifest, followed by segment/symbol/reloc tables
    root/strings    shared UTF-8 string table
    seg/<n>         one MXA member per loadable segment

The linker is static and non-PIE by default.  It resolves every symbol and
relocation at link time, so a non-PIE CuEx has ``reloc_count == 0``.  A limited
PIE mode keeps 64-bit absolute references as ``RELATIVE64`` records for the
loader; 32-bit absolute references are rejected in PIE mode because the load
base cannot be folded into them.

Only ELF64 ``ET_REL`` objects for x86-64 are accepted in v1.  COFF objects,
CuDL, and CuSL are not implemented yet.
"""

from __future__ import annotations

import argparse
import hashlib
import os
import struct
import sys
import tempfile
from dataclasses import dataclass, field
from datetime import datetime, timezone
from pathlib import Path

# ---------------------------------------------------------------------------
# MXA import
# ---------------------------------------------------------------------------

TOOL_DIR = Path(__file__).resolve().parent
REPO_ROOT = TOOL_DIR.parent.parent
MXA_DIR = REPO_ROOT / "tools" / "mxa"
if MXA_DIR.is_dir():
    sys.path.insert(0, str(MXA_DIR))

try:
    from mxa import MxaError, MxaReader, build_archive
except ImportError as exc:  # pragma: no cover - exercised by broken installs
    raise SystemExit(
        "CuLinker: cannot import the MXA package from "
        f"{MXA_DIR}\n"
        f"  original error: {exc}"
    )

TOOL_ID = "culinker/1.0"

# ---------------------------------------------------------------------------
# MXA payload constants (MXA-DRAFT.md)
# ---------------------------------------------------------------------------

MAGIC_CUEX = b"CUEX\x00\x00\x00\x00"
MAGIC_CUDL = b"CUDL\x00\x00\x00\x00"
MAGIC_CUMF = 0x464D5543  # 'CUMF'

KIND_CUEX = 1
KIND_CUDL = 2
FORMAT_VERSION = 1
MAGIC_SIZE = 64
MANIFEST_HEADER_SIZE = 96
SEGMENT_RECORD_SIZE = 40
SYMBOL_RECORD_SIZE = 32
RELOC_RECORD_SIZE = 32
ABI_SYSV_AMD64 = 1

# CuEx architecture / system ABI fields (CuMagic bytes 44..47).
ARCH_ANY = 0
ARCH_X86_64 = 1
ARCH_AARCH64 = 2
SYS_ABI_ANY = 0
SYS_ABI_CU = 1
SYS_ABI_POSIX = 2
SYS_ABI_NT = 3
ARCH_NAMES = {"any": ARCH_ANY, "x86_64": ARCH_X86_64, "amd64": ARCH_X86_64,
              "aarch64": ARCH_AARCH64}
SYS_NAMES = {"any": SYS_ABI_ANY, "cu": SYS_ABI_CU, "posix": SYS_ABI_POSIX,
             "nt": SYS_ABI_NT}

# CuSegment flags
SEG_R = 0x1
SEG_W = 0x2
SEG_X = 0x4
SEG_BSS = 0x8

# CuMagic flags
MAGIC_FLAG_SIGNED = 0x1
MAGIC_FLAG_PIE = 0x2
MAGIC_FLAG_STRIPPED = 0x4

# CuSymbol flags
SYM_GLOBAL = 0x1
SYM_WEAK = 0x2
SYM_FUNC = 0x4
SYM_OBJECT = 0x8

# CuReloc types
REL_NONE = 0
REL_ABS64 = 1
REL_ABS32 = 2
REL_PC32 = 3
REL_PLT32 = 4
REL_RELATIVE64 = 5

# ELF constants
ELF_MAGIC = b"\x7fELF"
ELFCLASS64 = 2
ELFDATA2LSB = 1
ET_REL = 1
EM_X86_64 = 62
SHT_NULL = 0
SHT_PROGBITS = 1
SHT_SYMTAB = 2
SHT_STRTAB = 3
SHT_RELA = 4
SHT_NOBITS = 8
SHT_REL = 9
SHT_GROUP = 17
SHT_SYMTAB_SHNDX = 18

SHF_WRITE = 0x1
SHF_ALLOC = 0x2
SHF_EXECINSTR = 0x4
SHF_MERGE = 0x10
SHF_STRINGS = 0x20
SHF_TLS = 0x400

SHN_UNDEF = 0
SHN_ABS = 0xFFF1
SHN_COMMON = 0xFFF2
SHN_XINDEX = 0xFFFF

STB_LOCAL = 0
STB_GLOBAL = 1
STB_WEAK = 2
STB_GNU_UNIQUE = 10

STT_NOTYPE = 0
STT_OBJECT = 1
STT_FUNC = 2
STT_SECTION = 3
STT_FILE = 4
STT_COMMON = 5
STT_TLS = 6
STT_GNU_IFUNC = 10

GRP_COMDAT = 0x1

# x86-64 relocation types
R_X86_64_NONE = 0
R_X86_64_64 = 1
R_X86_64_PC32 = 2
R_X86_64_GOT32 = 3
R_X86_64_PLT32 = 4
R_X86_64_COPY = 5
R_X86_64_GLOB_DAT = 6
R_X86_64_JUMP_SLOT = 7
R_X86_64_RELATIVE = 8
R_X86_64_GOTPCREL = 9
R_X86_64_32 = 10
R_X86_64_32S = 11
R_X86_64_16 = 12
R_X86_64_PC16 = 13
R_X86_64_8 = 14
R_X86_64_PC8 = 15
R_X86_64_PC64 = 24
R_X86_64_GOTPCRELX = 41
R_X86_64_REX_GOTPCRELX = 42

RELOC_NAMES = {
    R_X86_64_NONE: "R_X86_64_NONE",
    R_X86_64_64: "R_X86_64_64",
    R_X86_64_PC32: "R_X86_64_PC32",
    R_X86_64_GOT32: "R_X86_64_GOT32",
    R_X86_64_PLT32: "R_X86_64_PLT32",
    R_X86_64_COPY: "R_X86_64_COPY",
    R_X86_64_GLOB_DAT: "R_X86_64_GLOB_DAT",
    R_X86_64_JUMP_SLOT: "R_X86_64_JUMP_SLOT",
    R_X86_64_RELATIVE: "R_X86_64_RELATIVE",
    R_X86_64_GOTPCREL: "R_X86_64_GOTPCREL",
    R_X86_64_32: "R_X86_64_32",
    R_X86_64_32S: "R_X86_64_32S",
    R_X86_64_16: "R_X86_64_16",
    R_X86_64_PC16: "R_X86_64_PC16",
    R_X86_64_8: "R_X86_64_8",
    R_X86_64_PC8: "R_X86_64_PC8",
    R_X86_64_PC64: "R_X86_64_PC64",
    R_X86_64_GOTPCRELX: "R_X86_64_GOTPCRELX",
    R_X86_64_REX_GOTPCRELX: "R_X86_64_REX_GOTPCRELX",
}

PAGE_SIZE = 0x1000
USER_ADDRESS_LIMIT = 0x0000_8000_0000_0000
MASK64 = 0xFFFFFFFFFFFFFFFF


class LinkError(Exception):
    """A deterministic, user-facing link failure."""


# ---------------------------------------------------------------------------
# Small helpers
# ---------------------------------------------------------------------------


def align_up(value: int, alignment: int) -> int:
    if alignment <= 1:
        return value
    return (value + alignment - 1) & ~(alignment - 1)


def is_power_of_two(value: int) -> bool:
    return value > 0 and (value & (value - 1)) == 0


def read_cstr(data: bytes, offset: int, what: str = "string") -> str:
    if offset < 0 or offset >= len(data):
        raise LinkError(f"{what} offset {offset} is out of bounds")
    end = data.find(b"\x00", offset)
    if end < 0:
        raise LinkError(f"{what} at offset {offset} is not NUL-terminated")
    try:
        return data[offset:end].decode("utf-8")
    except UnicodeDecodeError as exc:
        raise LinkError(f"{what} at offset {offset} is not valid UTF-8: {exc}")


def parse_int(text: str, what: str) -> int:
    original = text
    try:
        if text.lower().startswith("0x"):
            return int(text, 16)
        return int(text, 10)
    except ValueError:
        raise LinkError(f"{what} must be a decimal or 0x-prefixed integer, got {original!r}")


def is_weak_bind(bind: int) -> bool:
    return bind == STB_WEAK


# ---------------------------------------------------------------------------
# LD
# ---------------------------------------------------------------------------


@dataclass
class Section:
    index: int
    name: str
    type: int
    flags: int
    addr: int
    offset: int
    size: int
    link: int
    info: int
    addralign: int
    entsize: int
    data: bytes
    discarded: bool = False
    out_segment: int | None = None
    out_offset: int = 0
    out_vaddr: int = 0


@dataclass
class Symbol:
    index: int
    name: str
    value: int
    size: int
    info: int
    other: int
    shndx: int
    bind: int
    typ: int
    symtab_index: int
    obj_index: int
    local_address: int | None = None
    local_absolute: bool = False


@dataclass
class Reloc:
    obj_index: int
    target_index: int
    symtab_index: int
    sym_index: int
    offset: int
    rtype: int
    addend: int


@dataclass
class Group:
    signature: str
    flags: int
    members: list[int]


@dataclass
class ObjectFile:
    path: Path
    index: int
    data: bytes
    sections: list[Section]
    symtabs: dict[int, list[Symbol]]
    relocs: list[Reloc]
    groups: list[Group]

    def section(self, index: int) -> Section:
        if index < 0 or index >= len(self.sections):
            raise LinkError(f"{self.path.name}: section index {index} is out of bounds")
        return self.sections[index]

    def symbol(self, symtab_index: int, sym_index: int) -> Symbol:
        table = self.symtabs.get(symtab_index)
        if table is None:
            raise LinkError(
                f"{self.path.name}: relocation references missing symbol table "
                f"{symtab_index}"
            )
        if sym_index < 0 or sym_index >= len(table):
            raise LinkError(
                f"{self.path.name}: symbol index {sym_index} is out of bounds"
            )
        return table[sym_index]


def _parse_sections(obj: ObjectFile, raw: bytes, shoff: int, shentsize: int,
                    shnum: int, shstrndx: int) -> None:
    descriptors: list[tuple[int, int, int, int, int, int, int, int, int, int]] = []
    for index in range(shnum):
        off = shoff + index * shentsize
        if off + 64 > len(raw):
            raise LinkError(f"{obj.path.name}: section header {index} is out of bounds")
        descriptors.append(struct.unpack_from("<IIQQQQIIQQ", raw, off))

    if shstrndx == SHN_XINDEX:
        shstrndx = descriptors[0][6]
    if shstrndx < 0 or shstrndx >= shnum:
        raise LinkError(f"{obj.path.name}: invalid section-name string table index")

    shstr_off = descriptors[shstrndx][4]
    shstr_size = descriptors[shstrndx][5]
    if shstr_off > len(raw) or shstr_size > len(raw) - shstr_off:
        raise LinkError(f"{obj.path.name}: section-name string table is out of bounds")
    shstr = raw[shstr_off:shstr_off + shstr_size]
    sections: list[Section] = []
    for index, (name_off, sh_type, flags, addr, offset, size, link, info,
                addralign, entsize) in enumerate(descriptors):
        name = read_cstr(shstr, name_off, f"{obj.path.name} section name")
        if sh_type == SHT_NOBITS:
            data = b""
        else:
            if offset > len(raw) or size > len(raw) - offset:
                raise LinkError(
                    f"{obj.path.name}: section {name!r} extends past end of file"
                )
            data = raw[offset:offset + size]
        sections.append(Section(
            index=index,
            name=name,
            type=sh_type,
            flags=flags,
            addr=addr,
            offset=offset,
            size=size,
            link=link,
            info=info,
            addralign=addralign,
            entsize=entsize,
            data=data,
        ))
    obj.sections = sections


def _parse_symbols(obj: ObjectFile) -> None:
    for section in obj.sections:
        if section.type == SHT_SYMTAB_SHNDX:
            raise LinkError(
                f"{obj.path.name}: SHT_SYMTAB_SHNDX is not supported "
                "(extended symbol section indices)"
            )
        if section.type != SHT_SYMTAB:
            continue
        if section.link >= len(obj.sections):
            raise LinkError(
                f"{obj.path.name}: symbol table {section.name!r} has an invalid "
                "string-table link"
            )
        strtab = obj.sections[section.link].data
        entsize = section.entsize or 24
        if entsize < 24 or section.size % entsize != 0:
            raise LinkError(
                f"{obj.path.name}: malformed {section.name!r} entry size"
            )
        table: list[Symbol] = []
        for index in range(section.size // entsize):
            off = index * entsize
            st_name, st_info, st_other, st_shndx, st_value, st_size = (
                struct.unpack_from("<IBBHQQ", section.data, off)
            )
            if st_shndx == SHN_XINDEX:
                raise LinkError(
                    f"{obj.path.name}: SHN_XINDEX symbol index {index} is not supported"
                )
            name = read_cstr(strtab, st_name, f"{obj.path.name} symbol name")
            bind = st_info >> 4
            typ = st_info & 0x0F
            if typ == STT_GNU_IFUNC:
                raise LinkError(
                    f"{obj.path.name}: GNU IFUNC symbol {name!r} is not supported"
                )
            table.append(Symbol(
                index=index,
                name=name,
                value=st_value,
                size=st_size,
                info=st_info,
                other=st_other,
                shndx=st_shndx,
                bind=bind,
                typ=typ,
                symtab_index=section.index,
                obj_index=obj.index,
            ))
        obj.symtabs[section.index] = table


def _reloc_width(rtype: int) -> int:
    if rtype in (R_X86_64_64, R_X86_64_PC64):
        return 8
    if rtype in (R_X86_64_32, R_X86_64_32S, R_X86_64_PC32, R_X86_64_PLT32):
        return 4
    if rtype in (R_X86_64_16, R_X86_64_PC16):
        return 2
    if rtype in (R_X86_64_8, R_X86_64_PC8):
        return 1
    return 0


def _read_rel_addend(obj: ObjectFile, target: Section, offset: int, rtype: int) -> int:
    width = _reloc_width(rtype)
    if width == 0:
        return 0
    if target.type == SHT_NOBITS:
        return 0
    if offset + width > len(target.data):
        raise LinkError(
            f"{obj.path.name}: {target.name!r} addend read is out of bounds"
        )
    if width == 8:
        return struct.unpack_from("<q" if rtype == R_X86_64_PC64 else "<Q",
                                  target.data, offset)[0]
    if width == 4:
        fmt = "<i" if rtype in (R_X86_64_32S, R_X86_64_PC32, R_X86_64_PLT32) else "<I"
        return struct.unpack_from(fmt, target.data, offset)[0]
    if width == 2:
        fmt = "<h" if rtype == R_X86_64_PC16 else "<H"
        return struct.unpack_from(fmt, target.data, offset)[0]
    fmt = "<b" if rtype == R_X86_64_PC8 else "<B"
    return struct.unpack_from(fmt, target.data, offset)[0]


def _parse_relocs(obj: ObjectFile) -> None:
    for section in obj.sections:
        if section.type not in (SHT_RELA, SHT_REL):
            continue
        if section.info >= len(obj.sections):
            raise LinkError(
                f"{obj.path.name}: relocation section {section.name!r} has an "
                "invalid target section"
            )
        if section.link not in obj.symtabs:
            raise LinkError(
                f"{obj.path.name}: relocation section {section.name!r} has an "
                "invalid symbol-table link"
            )
        target = obj.sections[section.info]
        entsize = section.entsize or (24 if section.type == SHT_RELA else 16)
        if entsize <= 0 or section.size % entsize != 0:
            raise LinkError(
                f"{obj.path.name}: malformed {section.name!r} entry size"
            )
        for index in range(section.size // entsize):
            off = index * entsize
            if section.type == SHT_RELA:
                if entsize < 24:
                    raise LinkError(
                        f"{obj.path.name}: {section.name!r} entry is too small"
                    )
                r_offset, r_info, r_addend = struct.unpack_from("<QQq",
                                                                section.data, off)
            else:
                if entsize < 16:
                    raise LinkError(
                        f"{obj.path.name}: {section.name!r} entry is too small"
                    )
                r_offset, r_info = struct.unpack_from("<QQ", section.data, off)
                r_addend = None
            sym_index = r_info >> 32
            rtype = r_info & 0xFFFFFFFF
            if r_addend is None:
                r_addend = _read_rel_addend(obj, target, r_offset, rtype)
            obj.relocs.append(Reloc(
                obj_index=obj.index,
                target_index=target.index,
                symtab_index=section.link,
                sym_index=sym_index,
                offset=r_offset,
                rtype=rtype,
                addend=r_addend,
            ))


def _parse_groups(obj: ObjectFile) -> None:
    for section in obj.sections:
        if section.type != SHT_GROUP:
            continue
        if section.size < 4:
            raise LinkError(f"{obj.path.name}: malformed section group")
        flags = struct.unpack_from("<I", section.data, 0)[0]
        members: list[int] = []
        for off in range(4, section.size, 4):
            if off + 4 > section.size:
                break
            member = struct.unpack_from("<I", section.data, off)[0]
            if member >= len(obj.sections):
                raise LinkError(
                    f"{obj.path.name}: section group references section {member}"
                )
            members.append(member)
        signature = ""
        if section.link in obj.symtabs and section.info < len(obj.symtabs[section.link]):
            signature = obj.symtabs[section.link][section.info].name
        obj.groups.append(Group(signature=signature, flags=flags, members=members))


def parse_elf(path: Path, index: int) -> ObjectFile:
    if path.suffix.lower() == ".obj":
        raise LinkError(
            f"{path.name}: COFF .obj input is not supported; CuLinker v1 reads "
            "ELF64 ET_REL (use clang -target x86_64-unknown-none-elf or NASM -f elf64)"
        )
    raw = path.read_bytes()
    if len(raw) < 64 or raw[:4] != ELF_MAGIC:
        raise LinkError(f"{path.name}: not an ELF file")
    if raw[4] != ELFCLASS64:
        raise LinkError(f"{path.name}: only ELF64 is supported")
    if raw[5] != ELFDATA2LSB:
        raise LinkError(f"{path.name}: only little-endian ELF is supported")

    (e_type, e_machine, e_version, e_entry, e_phoff, e_shoff, e_flags,
     e_ehsize, e_phentsize, e_phnum, e_shentsize, e_shnum, e_shstrndx) = (
        struct.unpack_from("<HHIQQQIHHHHHH", raw, 16)
    )
    if e_type != ET_REL:
        raise LinkError(
            f"{path.name}: only relocatable objects (ET_REL) are accepted, "
            f"got e_type={e_type}"
        )
    if e_machine != EM_X86_64:
        raise LinkError(
            f"{path.name}: only x86-64 objects are supported, got e_machine={e_machine}"
        )
    if e_version != 1:
        raise LinkError(f"{path.name}: unsupported ELF version {e_version}")
    if e_shentsize != 64:
        raise LinkError(f"{path.name}: unexpected section-header size {e_shentsize}")
    if e_shoff == 0 or e_shoff + e_shnum * e_shentsize > len(raw):
        raise LinkError(f"{path.name}: section-header table is out of bounds")
    if e_shnum == 0:
        if e_shoff + 64 > len(raw):
            raise LinkError(f"{path.name}: extended section count is out of bounds")
        e_shnum = struct.unpack_from("<Q", raw, e_shoff + 32)[0]
    if e_shnum == 0:
        raise LinkError(f"{path.name}: object has no section headers")
    if e_shoff + e_shnum * e_shentsize > len(raw):
        raise LinkError(f"{path.name}: section-header table is out of bounds")
    if e_shstrndx == SHN_XINDEX:
        e_shstrndx = struct.unpack_from("<I", raw, e_shoff + 40)[0]

    obj = ObjectFile(
        path=path,
        index=index,
        data=raw,
        sections=[],
        symtabs={},
        relocs=[],
        groups=[],
    )
    _parse_sections(obj, raw, e_shoff, e_shentsize, e_shnum, e_shstrndx)
    _parse_symbols(obj)
    _parse_relocs(obj)
    _parse_groups(obj)
    return obj


# ---------------------------------------------------------------------------
# Symbol collection and layout
# ---------------------------------------------------------------------------


@dataclass
class CommonSpec:
    name: str
    size: int = 0
    align: int = 1
    weak: bool = True
    first: Symbol | None = None


@dataclass
class GlobalDef:
    name: str
    sym: Symbol
    section: Section | None
    weak: bool
    absolute: bool = False
    common: bool = False
    common_offset: int = 0
    address: int | None = None
    out_segment: int | None = None
    out_value: int = 0


@dataclass
class Segment:
    index: int
    name: str
    flags: int
    vaddr: int
    mem_size: int
    align: int
    data: bytearray

    @property
    def file_size(self) -> int:
        return 0 if self.flags & SEG_BSS else self.mem_size


@dataclass
class ManifestSymbol:
    name: str
    flags: int
    segment: int
    value: int
    size: int


@dataclass
class RelocRecord:
    rtype: int
    segment: int
    offset: int
    addend: int
    symbol: int = 0xFFFFFFFF


@dataclass
class ImportRecord:
    name: str
    library: str | None
    weak: bool


@dataclass
class ExportRecord:
    name: str
    symbol: int


@dataclass
class DependencyRecord:
    soname: str
    weak: bool


@dataclass
class LinkedImage:
    segments: list[Segment]
    symbols: list[ManifestSymbol]
    relocs: list[RelocRecord]
    entry_segment: int
    entry_offset: int
    entry_name: str
    image_base: int
    pie: bool
    build_id: int
    kind: int = KIND_CUEX
    soname: str | None = None
    imports: list[ImportRecord] = field(default_factory=list)
    exports: list[ExportRecord] = field(default_factory=list)
    dependencies: list[DependencyRecord] = field(default_factory=list)
    arch: int = ARCH_ANY
    sys: int = SYS_ABI_ANY


@dataclass
class LinkConfig:
    entry: str | None
    image_base: int
    pie: bool
    defsyms: dict[str, int]
    build_id: int | None = None
    allow_kernel_addresses: bool = False
    dynamic: bool = False
    allow_undefined: bool = False
    soname: str | None = None
    needed: list[str] = field(default_factory=list)


class StringTable:
    def __init__(self) -> None:
        self.data = bytearray(b"\x00")
        self.offsets: dict[str, int] = {"": 0}

    def add(self, text: str) -> int:
        existing = self.offsets.get(text)
        if existing is not None:
            return existing
        offset = len(self.data)
        self.data += text.encode("utf-8") + b"\x00"
        self.offsets[text] = offset
        return offset


def _collect_comdat(objects: list[ObjectFile]) -> None:
    seen: dict[str, int] = {}
    for obj in objects:
        for group in obj.groups:
            if not (group.flags & GRP_COMDAT):
                continue
            if not group.signature:
                raise LinkError(
                    f"{obj.path.name}: COMDAT group has no signature symbol"
                )
            if group.signature in seen:
                for member in group.members:
                    obj.sections[member].discarded = True
            else:
                seen[group.signature] = obj.index


def _collect_globals(
    objects: list[ObjectFile],
) -> tuple[dict[str, GlobalDef], dict[str, CommonSpec], list[tuple[ObjectFile, Symbol]]]:
    defs: dict[str, GlobalDef] = {}
    commons: dict[str, CommonSpec] = {}
    local_commons: list[tuple[ObjectFile, Symbol]] = []

    for obj in objects:
        for symbols in obj.symtabs.values():
            for sym in symbols:
                if sym.shndx == SHN_UNDEF:
                    continue
                if sym.bind == STB_LOCAL:
                    if sym.shndx == SHN_COMMON:
                        local_commons.append((obj, sym))
                    continue
                if sym.bind not in (STB_GLOBAL, STB_WEAK, STB_GNU_UNIQUE):
                    continue
                if sym.typ in (STT_FILE, STT_SECTION):
                    continue
                if sym.typ == STT_TLS:
                    raise LinkError(
                        f"{obj.path.name}: TLS symbol {sym.name!r} is not supported"
                    )
                if sym.shndx == SHN_COMMON:
                    spec = commons.get(sym.name)
                    if spec is None:
                        commons[sym.name] = CommonSpec(
                            name=sym.name,
                            size=sym.size,
                            align=max(1, sym.value),
                            weak=is_weak_bind(sym.bind),
                            first=sym,
                        )
                    else:
                        spec.size = max(spec.size, sym.size)
                        spec.align = max(spec.align, max(1, sym.value))
                        spec.weak = spec.weak and is_weak_bind(sym.bind)
                    continue
                if sym.shndx == SHN_ABS:
                    candidate = GlobalDef(
                        name=sym.name,
                        sym=sym,
                        section=None,
                        weak=is_weak_bind(sym.bind),
                        absolute=True,
                        address=sym.value,
                    )
                elif sym.shndx < len(obj.sections):
                    sec = obj.sections[sym.shndx]
                    if sec.discarded:
                        continue
                    if not (sec.flags & SHF_ALLOC):
                        continue
                    candidate = GlobalDef(
                        name=sym.name,
                        sym=sym,
                        section=sec,
                        weak=is_weak_bind(sym.bind),
                    )
                else:
                    raise LinkError(
                        f"{obj.path.name}: symbol {sym.name!r} has unsupported "
                        f"section index 0x{sym.shndx:x}"
                    )

                existing = defs.get(sym.name)
                if existing is None:
                    defs[sym.name] = candidate
                elif not existing.weak and not candidate.weak:
                    raise LinkError(
                        f"duplicate definition of {sym.name!r}: "
                        f"{objects[existing.sym.obj_index].path.name} and "
                        f"{obj.path.name}"
                    )
                elif existing.weak and not candidate.weak:
                    defs[sym.name] = candidate
                # existing strong beats candidate weak; weak vs weak keeps first

    return defs, commons, local_commons


def _collect_undefined(
    objects: list[ObjectFile],
) -> dict[str, Symbol]:
    """Return the first undefined global/weak symbol for each name."""
    undefined: dict[str, Symbol] = {}
    for obj in objects:
        for symbols in obj.symtabs.values():
            for sym in symbols:
                if sym.shndx != SHN_UNDEF or sym.bind == STB_LOCAL:
                    continue
                if sym.typ in (STT_FILE, STT_SECTION):
                    continue
                if not sym.name:
                    continue
                existing = undefined.get(sym.name)
                if existing is None or (
                        existing.bind == STB_WEAK and sym.bind == STB_GLOBAL):
                    undefined[sym.name] = sym
    return undefined


def _layout_segments(
    objects: list[ObjectFile],
    defs: dict[str, GlobalDef],
    commons: dict[str, CommonSpec],
    local_commons: list[tuple[ObjectFile, Symbol]],
    config: LinkConfig,
) -> tuple[list[Segment], dict[str, int], dict[tuple[int, int], int], Segment | None]:
    buckets: dict[int, list[Section]] = {
        SEG_R | SEG_X: [],
        SEG_R: [],
        SEG_R | SEG_W: [],
        SEG_R | SEG_W | SEG_BSS: [],
    }

    for obj in objects:
        for sec in obj.sections:
            if sec.discarded or not (sec.flags & SHF_ALLOC):
                continue
            if sec.flags & SHF_TLS:
                raise LinkError(
                    f"{obj.path.name}: TLS section {sec.name!r} is not supported"
                )
            # NASM does not set SHF_EXECINSTR on a plain `section .text.boot`
            # declaration, so treat the conventional text names as executable
            # even when the flag is missing.
            exec_by_name = (
                sec.name == ".text"
                or sec.name.startswith(".text.")
                or sec.name in (".init", ".fini", ".plt")
                or sec.name.startswith(".init.")
                or sec.name.startswith(".fini.")
                or sec.name.startswith(".plt.")
            )
            executable = bool(sec.flags & SHF_EXECINSTR) or exec_by_name
            if (sec.flags & SHF_WRITE) and executable:
                raise LinkError(
                    f"{obj.path.name}: section {sec.name!r} is both writable and "
                    "executable (W^X violation)"
                )
            if sec.type == SHT_NOBITS:
                key = SEG_R | SEG_W | SEG_BSS
            elif executable:
                key = SEG_R | SEG_X
            elif sec.flags & SHF_WRITE:
                key = SEG_R | SEG_W
            else:
                key = SEG_R
            buckets[key].append(sec)

    global_common_names = [name for name in commons if name not in defs]
    global_common_names.sort()
    local_commons_sorted = sorted(
        local_commons,
        key=lambda item: (str(item[0].path).lower(), item[1].name, item[1].index),
    )

    segments: list[Segment] = []
    global_common_offsets: dict[str, int] = {}
    local_common_offsets: dict[tuple[int, int], int] = {}

    order = [
        SEG_R | SEG_X,
        SEG_R,
        SEG_R | SEG_W,
        SEG_R | SEG_W | SEG_BSS,
    ]

    cursor = PAGE_SIZE if config.pie else config.image_base

    for key in order:
        sections = buckets[key]
        is_bss = bool(key & SEG_BSS)
        common_names = global_common_names if is_bss else []
        if not sections and not common_names and not (is_bss and local_commons_sorted):
            continue

        vaddr = align_up(cursor, PAGE_SIZE)
        offset = 0
        for sec in sections:
            align = max(1, sec.addralign)
            offset = align_up(offset, align)
            sec.out_segment = len(segments)
            sec.out_offset = offset
            sec.out_vaddr = vaddr + offset
            offset += sec.size

        if is_bss:
            for name in common_names:
                spec = commons[name]
                align = max(8, spec.align)
                offset = align_up(offset, align)
                global_common_offsets[name] = offset
                offset += spec.size
            for obj, sym in local_commons_sorted:
                align = max(8, max(1, sym.value))
                offset = align_up(offset, align)
                local_common_offsets[(obj.index, sym.index)] = offset
                offset += sym.size

        mem_size = offset
        data = bytearray() if is_bss else bytearray(mem_size)
        segment = Segment(
            index=len(segments),
            name=f"seg/{len(segments)}",
            flags=key,
            vaddr=vaddr,
            mem_size=mem_size,
            align=PAGE_SIZE,
            data=data,
        )
        segments.append(segment)
        cursor = vaddr + mem_size

    if not segments:
        raise LinkError("no allocatable sections found in the input objects")

    if not config.pie and not config.allow_kernel_addresses:
        end = max(seg.vaddr + seg.mem_size for seg in segments)
        if end > USER_ADDRESS_LIMIT:
            raise LinkError(
                f"non-PIE image ends at 0x{end:x}, beyond the user canonical "
                f"limit 0x{USER_ADDRESS_LIMIT:x}; lower --image-base, or pass "
                "--allow-kernel-addresses for a kernel-image experiment"
            )

    bss = next((seg for seg in segments if seg.flags & SEG_BSS), None)

    for name, gd in defs.items():
        if gd.absolute:
            gd.out_segment = None
            gd.out_value = gd.sym.value
            continue
        if gd.section is None:
            raise LinkError(f"global symbol {name!r} has no section")
        sec = gd.section
        if sec.out_segment is None:
            raise LinkError(
                f"global symbol {name!r} is defined in non-loadable section "
                f"{sec.name!r}"
            )
        gd.out_segment = sec.out_segment
        gd.out_value = sec.out_offset + gd.sym.value
        gd.address = sec.out_vaddr + gd.sym.value

    for name in global_common_names:
        spec = commons[name]
        if bss is None:
            raise LinkError(f"common symbol {name!r} has no BSS segment")
        offset = global_common_offsets[name]
        sym = spec.first
        assert sym is not None
        gd = GlobalDef(
            name=name,
            sym=sym,
            section=None,
            weak=spec.weak,
            common=True,
            common_offset=offset,
            address=bss.vaddr + offset,
            out_segment=bss.index,
            out_value=offset,
        )
        defs[name] = gd

    for obj in objects:
        for symbols in obj.symtabs.values():
            for sym in symbols:
                if sym.bind != STB_LOCAL:
                    continue
                if sym.shndx == SHN_UNDEF:
                    continue
                if sym.shndx == SHN_ABS:
                    sym.local_address = sym.value
                    sym.local_absolute = True
                    continue
                if sym.shndx == SHN_COMMON:
                    key = (obj.index, sym.index)
                    if key not in local_common_offsets:
                        raise LinkError(
                            f"{obj.path.name}: local common symbol {sym.name!r} "
                            "was not allocated"
                        )
                    if bss is None:
                        raise LinkError(
                            f"{obj.path.name}: local common symbol {sym.name!r} "
                            "has no BSS segment"
                        )
                    sym.local_address = bss.vaddr + local_common_offsets[key]
                    continue
                if sym.shndx >= len(obj.sections):
                    raise LinkError(
                        f"{obj.path.name}: local symbol {sym.name!r} has invalid "
                        f"section index 0x{sym.shndx:x}"
                    )
                sec = obj.sections[sym.shndx]
                if sec.discarded or not (sec.flags & SHF_ALLOC):
                    sym.local_address = None
                    continue
                if sec.out_segment is None:
                    sym.local_address = None
                    continue
                sym.local_address = sec.out_vaddr + sym.value

    return segments, global_common_offsets, local_common_offsets, bss


def _build_builtin_symbols(
    segments: list[Segment], config: LinkConfig
) -> dict[str, tuple[int, bool]]:
    by_flags: dict[int, Segment] = {}
    for seg in segments:
        by_flags.setdefault(seg.flags, seg)

    def add_pair(table: dict[str, tuple[int, bool]], base: str,
                 segment: Segment | None) -> None:
        if segment is None:
            return
        table[f"__{base}_start"] = (segment.vaddr, False)
        table[f"__{base}_end"] = (segment.vaddr + segment.mem_size, False)

    table: dict[str, tuple[int, bool]] = {}
    add_pair(table, "text", by_flags.get(SEG_R | SEG_X))
    add_pair(table, "rodata", by_flags.get(SEG_R))
    add_pair(table, "data", by_flags.get(SEG_R | SEG_W))
    bss = by_flags.get(SEG_R | SEG_W | SEG_BSS)
    add_pair(table, "bss", bss)

    image_end = max(seg.vaddr + seg.mem_size for seg in segments)
    table["__image_base"] = (0 if config.pie else config.image_base, False)
    table["__image_end"] = (image_end, False)
    table["__kernel_end"] = (image_end, False)
    table["_end"] = (image_end, False)
    if bss is None:
        table.setdefault("__bss_start", (image_end, False))
        table.setdefault("__bss_end", (image_end, False))

    for name, value in config.defsyms.items():
        # In non-PIE mode a --defsym value is an absolute address.  In PIE mode
        # it is treated as an image-relative offset, which is what a linker
        # symbol such as __bss_start means for a position-independent image.
        table[name] = (value, not config.pie)

    return table


def _resolve_global_symbol(
    obj: ObjectFile,
    reloc: Reloc,
    defs: dict[str, GlobalDef],
    defsyms: dict[str, tuple[int, bool]],
) -> tuple[int, bool]:
    sym = obj.symbol(reloc.symtab_index, reloc.sym_index)
    if sym.bind == STB_LOCAL:
        if sym.local_address is None:
            raise LinkError(
                f"{obj.path.name}: local symbol {sym.name or '<section>'!r} is "
                "not in a loadable section"
            )
        return sym.local_address, sym.local_absolute

    gd = defs.get(sym.name)
    if gd is not None:
        if gd.address is None:
            raise LinkError(f"global symbol {sym.name!r} was not laid out")
        return gd.address, gd.absolute

    entry = defsyms.get(sym.name)
    if entry is not None:
        return entry

    if sym.bind == STB_WEAK:
        return 0, True

    raise LinkError(f"{obj.path.name}: undefined symbol {sym.name!r}")


def _apply_relocations(
    objects: list[ObjectFile],
    segments: list[Segment],
    defs: dict[str, GlobalDef],
    defsyms: dict[str, tuple[int, bool]],
    undefined: dict[str, Symbol],
    symbol_index: dict[str, int],
    config: LinkConfig,
) -> list[RelocRecord]:
    records: list[RelocRecord] = []

    for obj in objects:
        for sec in obj.sections:
            if sec.discarded or sec.out_segment is None:
                continue
            if sec.type == SHT_NOBITS:
                continue
            if len(sec.data) != sec.size:
                raise LinkError(
                    f"{obj.path.name}: section {sec.name!r} size disagrees with "
                    "its file bytes"
                )
            seg = segments[sec.out_segment]
            seg.data[sec.out_offset:sec.out_offset + sec.size] = sec.data

    for obj in objects:
        for reloc in obj.relocs:
            if reloc.target_index >= len(obj.sections):
                raise LinkError(
                    f"{obj.path.name}: relocation target section is out of bounds"
                )
            target = obj.sections[reloc.target_index]
            if target.discarded or target.out_segment is None:
                continue
            if target.type == SHT_NOBITS:
                raise LinkError(
                    f"{obj.path.name}: relocation in BSS section {target.name!r} "
                    "cannot be resolved at link time"
                )
            width = _reloc_width(reloc.rtype)
            if width == 0:
                if reloc.rtype == R_X86_64_NONE:
                    continue
                name = RELOC_NAMES.get(reloc.rtype, f"type {reloc.rtype}")
                raise LinkError(
                    f"{obj.path.name}: unsupported relocation {name} in "
                    f"{target.name!r}"
                )
            if reloc.offset + width > target.size:
                raise LinkError(
                    f"{obj.path.name}: relocation in {target.name!r} at "
                    f"0x{reloc.offset:x} is out of bounds"
                )

            seg = segments[target.out_segment]
            field_offset = target.out_offset + reloc.offset
            place = target.out_vaddr + reloc.offset
            sym = obj.symbol(reloc.symtab_index, reloc.sym_index)
            if (config.allow_undefined and sym.bind != STB_LOCAL and
                    sym.name in undefined and sym.name not in defs and
                    sym.name not in defsyms):
                record_type = {
                    R_X86_64_64: REL_ABS64,
                    R_X86_64_PC32: REL_PC32,
                    R_X86_64_PLT32: REL_PLT32,
                }.get(reloc.rtype)
                if record_type is None:
                    raise LinkError(
                        f"{obj.path.name}: dynamic relocation "
                        f"{RELOC_NAMES.get(reloc.rtype, reloc.rtype)} against "
                        f"undefined symbol {sym.name!r} is not supported; "
                        "compile with -fPIC and use 64-bit or PC-relative "
                        "references")
                records.append(RelocRecord(
                    rtype=record_type,
                    segment=target.out_segment,
                    offset=field_offset,
                    addend=reloc.addend,
                    symbol=symbol_index[sym.name],
                ))
                struct.pack_into("<Q" if width == 8 else "<I", seg.data,
                                 field_offset, 0)
                continue
            sym_value, sym_absolute = _resolve_global_symbol(obj, reloc, defs, defsyms)
            addend = reloc.addend
            if len(seg.data) < field_offset + width:
                raise LinkError(
                    f"{obj.path.name}: relocation writes past the end of {seg.name}"
                )

            if reloc.rtype == R_X86_64_64:
                absolute = (sym_value + addend) & MASK64
                if config.pie and not sym_absolute:
                    records.append(RelocRecord(
                        rtype=REL_RELATIVE64,
                        segment=target.out_segment,
                        offset=field_offset,
                        addend=absolute,
                    ))
                    struct.pack_into("<Q", seg.data, field_offset, 0)
                else:
                    struct.pack_into("<Q", seg.data, field_offset, absolute)

            elif reloc.rtype == R_X86_64_PC32 or reloc.rtype == R_X86_64_PLT32:
                if config.pie and sym_absolute and sym_value != 0:
                    raise LinkError(
                        f"{obj.path.name}: PC-relative relocation against absolute "
                        f"symbol {obj.symbol(reloc.symtab_index, reloc.sym_index).name!r} "
                        "cannot be represented in PIE mode"
                    )
                value = sym_value + addend - place
                if value < -0x80000000 or value > 0x7FFFFFFF:
                    raise LinkError(
                        f"{obj.path.name}: PC32 relocation overflow in "
                        f"{target.name!r} at 0x{reloc.offset:x} "
                        f"(value 0x{value & MASK64:x})"
                    )
                struct.pack_into("<i", seg.data, field_offset, value)

            elif reloc.rtype == R_X86_64_32:
                if config.pie and not sym_absolute:
                    raise LinkError(
                        f"{obj.path.name}: 32-bit absolute relocation in PIE mode; "
                        "compile the object as position independent"
                    )
                value = (sym_value + addend) & MASK64
                if value > 0xFFFFFFFF:
                    raise LinkError(
                        f"{obj.path.name}: ABS32 relocation overflow in "
                        f"{target.name!r} at 0x{reloc.offset:x}"
                    )
                struct.pack_into("<I", seg.data, field_offset, value)

            elif reloc.rtype == R_X86_64_32S:
                if config.pie and not sym_absolute:
                    raise LinkError(
                        f"{obj.path.name}: 32-bit absolute relocation in PIE mode; "
                        "compile the object as position independent"
                    )
                # R_X86_64_32S checks that the low 32 bits, sign-extended,
                # reproduce the 64-bit value.  That is exactly what the kernel
                # code model relies on for 0xffffffff80xxxxxx addresses.
                absolute = (sym_value + addend) & MASK64
                signed = absolute if absolute < 0x8000_0000_0000_0000 else (
                    absolute - 0x1_0000_0000_0000_0000
                )
                trunc = absolute & 0xFFFFFFFF
                sign_extended = trunc - 0x1_0000_0000 if trunc & 0x8000_0000 else trunc
                if sign_extended != signed:
                    raise LinkError(
                        f"{obj.path.name}: ABS32S relocation overflow in "
                        f"{target.name!r} at 0x{reloc.offset:x} "
                        f"(value 0x{absolute:x}); kernel code-model objects "
                        "may need --image-base 0xFFFFFFFF80000000 "
                        "--allow-kernel-addresses"
                    )
                struct.pack_into("<i", seg.data, field_offset, sign_extended)

            elif reloc.rtype == R_X86_64_PC64:
                value = sym_value + addend - place
                if value < -0x8000_0000_0000_0000 or value > 0x7FFF_FFFF_FFFF_FFFF:
                    raise LinkError(
                        f"{obj.path.name}: PC64 relocation overflow in "
                        f"{target.name!r} at 0x{reloc.offset:x}"
                    )
                struct.pack_into("<q", seg.data, field_offset, value)

            elif reloc.rtype in (R_X86_64_GOT32, R_X86_64_GOTPCREL,
                                 R_X86_64_GOTPCRELX, R_X86_64_REX_GOTPCRELX):
                raise LinkError(
                    f"{obj.path.name}: GOT relocation "
                    f"{RELOC_NAMES.get(reloc.rtype, reloc.rtype)} in "
                    f"{target.name!r} is not supported; link non-PIC objects "
                    "(-fno-pic -fno-pie)"
                )

            else:
                raise LinkError(
                    f"{obj.path.name}: unsupported relocation "
                    f"{RELOC_NAMES.get(reloc.rtype, reloc.rtype)} in {target.name!r}"
                )

    if config.pie:
        records.sort(key=lambda item: (item.segment, item.offset))
    return records


def _find_entry_symbol(
    objects: list[ObjectFile],
    defs: dict[str, GlobalDef],
    name: str,
) -> tuple[int, int, str]:
    gd = defs.get(name)
    if gd is not None:
        if gd.absolute or gd.out_segment is None:
            raise LinkError(f"entry symbol {name!r} is not in a loadable segment")
        return gd.out_segment, gd.out_value, name

    candidates: list[tuple[int, int, Section, Symbol]] = []
    for obj in objects:
        for symbols in obj.symtabs.values():
            for sym in symbols:
                if sym.name != name or sym.bind == STB_LOCAL:
                    continue
                if sym.shndx == SHN_UNDEF or sym.shndx == SHN_ABS:
                    continue
                if sym.shndx >= len(obj.sections):
                    continue
                sec = obj.sections[sym.shndx]
                if sec.discarded or sec.out_segment is None:
                    continue
                candidates.append((obj.index, sym.index, sec, sym))
    if not candidates:
        raise LinkError(
            f"entry symbol {name!r} was not found; pass --entry SYMBOL"
        )
    candidates.sort(key=lambda item: (item[0], item[1]))
    _, _, sec, sym = candidates[0]
    return sec.out_segment, sec.out_offset + sym.value, name


def _build_manifest_symbols(
    defs: dict[str, GlobalDef],
    undefined: dict[str, Symbol] | None = None,
) -> list[ManifestSymbol]:
    symbols: list[ManifestSymbol] = []
    for name, gd in defs.items():
        if gd.out_segment is None:
            continue
        if gd.sym.typ not in (STT_NOTYPE, STT_OBJECT, STT_FUNC, STT_COMMON):
            continue
        flags = SYM_GLOBAL
        if gd.weak:
            flags = SYM_WEAK
        if gd.sym.typ == STT_FUNC:
            flags |= SYM_FUNC
        elif gd.sym.typ in (STT_OBJECT, STT_COMMON):
            flags |= SYM_OBJECT
        symbols.append(ManifestSymbol(
            name=name,
            flags=flags,
            segment=gd.out_segment,
            value=gd.out_value,
            size=gd.sym.size,
        ))
    for name, sym in (undefined or {}).items():
        if name in defs:
            continue
        flags = SYM_GLOBAL
        if sym.bind == STB_WEAK:
            flags = SYM_WEAK
        if sym.typ == STT_FUNC:
            flags |= SYM_FUNC
        elif sym.typ == STT_OBJECT:
            flags |= SYM_OBJECT
        symbols.append(ManifestSymbol(
            name=name,
            flags=flags,
            segment=0xFFFFFFFF,
            value=0,
            size=0,
        ))
    symbols.sort(key=lambda item: (item.name.encode("utf-8"), item.segment, item.value))
    return symbols


def _compute_build_id(
    segments: list[Segment],
    symbols: list[ManifestSymbol],
    config: LinkConfig,
    override: int | None,
) -> int:
    if override is not None:
        return override & 0xFFFFFFFFFFFFFFFF
    digest = hashlib.sha256()
    for seg in segments:
        digest.update(seg.name.encode("utf-8"))
        digest.update(struct.pack("<QQQ", seg.vaddr, seg.mem_size, seg.flags))
        digest.update(bytes(seg.data))
    for sym in symbols:
        digest.update(sym.name.encode("utf-8"))
        digest.update(struct.pack("<IIQ", sym.flags, sym.segment, sym.value))
    return int.from_bytes(digest.digest()[:8], "little")


def link_objects(objects: list[ObjectFile], config: LinkConfig) -> LinkedImage:
    _collect_comdat(objects)
    defs, commons, local_commons = _collect_globals(objects)
    segments, _, _, _ = _layout_segments(
        objects, defs, commons, local_commons, config
    )
    defsyms = _build_builtin_symbols(segments, config)

    if config.entry:
        entry_segment, entry_offset, entry_name = _find_entry_symbol(
            objects, defs, config.entry
        )
    else:
        entry_segment = entry_offset = -1
        entry_name = ""
        for candidate in ("_start", "main", "kernel_entry"):
            try:
                entry_segment, entry_offset, entry_name = _find_entry_symbol(
                    objects, defs, candidate
                )
                break
            except LinkError:
                continue
        if entry_segment < 0 and not config.dynamic:
            raise LinkError(
                "no entry symbol found (tried _start, main, kernel_entry); "
                "pass --entry SYMBOL"
            )

    if entry_segment >= 0:
        entry_seg = segments[entry_segment]
        if not (entry_seg.flags & SEG_X):
            raise LinkError(
                f"entry symbol {entry_name!r} is in {entry_seg.name}, which "
                "is not executable"
            )
        if entry_offset >= entry_seg.mem_size:
            raise LinkError(
                f"entry symbol {entry_name!r} lies outside {entry_seg.name}"
            )

    undefined = (_collect_undefined(objects)
                 if (config.dynamic or config.allow_undefined) else {})
    symbols = _build_manifest_symbols(defs, undefined)
    symbol_index = {symbol.name: index
                    for index, symbol in enumerate(symbols)}

    relocs = _apply_relocations(objects, segments, defs, defsyms, undefined,
                                symbol_index, config)

    imports = [
        ImportRecord(name=name,
                     library=None,
                     weak=undefined[name].bind == STB_WEAK)
        for name in sorted(undefined) if name not in defs
    ]
    exports = [
        ExportRecord(name=name, symbol=symbol_index[name])
        for name in sorted(defs)
        if not defs[name].absolute and name in symbol_index
    ]
    dependencies = [DependencyRecord(soname=name, weak=False)
                    for name in config.needed]
    build_id = _compute_build_id(segments, symbols, config, config.build_id)

    return LinkedImage(
        segments=segments,
        symbols=symbols,
        relocs=relocs,
        entry_segment=entry_segment if entry_segment >= 0 else 0xFFFFFFFF,
        entry_offset=entry_offset if entry_offset >= 0 else 0,
        entry_name=entry_name,
        image_base=0 if config.pie else config.image_base,
        pie=config.pie,
        build_id=build_id,
        kind=KIND_CUDL if config.dynamic else KIND_CUEX,
        soname=config.soname,
        imports=imports,
        exports=exports,
        dependencies=dependencies,
    )


# ---------------------------------------------------------------------------
# CuEx / MXA writing
# ---------------------------------------------------------------------------


def _pack_segment_records(image: LinkedImage, strings: StringTable) -> bytes:
    output = bytearray()
    for seg in image.segments:
        output += struct.pack(
            "<IIQQQII",
            strings.add(seg.name),
            seg.flags,
            seg.vaddr,
            seg.file_size,
            seg.mem_size,
            seg.align,
            0,
        )
    return bytes(output)


def _pack_symbol_records(image: LinkedImage, strings: StringTable) -> bytes:
    output = bytearray()
    for sym in image.symbols:
        output += struct.pack(
            "<IIIIQQ",
            strings.add(sym.name),
            sym.flags,
            sym.segment,
            0,
            sym.value,
            sym.size,
        )
    return bytes(output)


def _pack_reloc_records(image: LinkedImage) -> bytes:
    output = bytearray()
    for reloc in image.relocs:
        output += struct.pack(
            "<IIIIQq",
            reloc.rtype,
            reloc.symbol,
            reloc.segment,
            0,
            reloc.offset,
            reloc.addend,
        )
    return bytes(output)


def _pack_import_records(image: LinkedImage, strings: StringTable) -> bytes:
    output = bytearray()
    for entry in image.imports:
        library = strings.add(entry.library) if entry.library else 0
        output += struct.pack(
            "<IIII",
            strings.add(entry.name),
            library,
            1 if entry.weak else 0,
            0,
        )
    return bytes(output)


def _pack_export_records(image: LinkedImage, strings: StringTable) -> bytes:
    output = bytearray()
    for entry in image.exports:
        output += struct.pack(
            "<IIII",
            strings.add(entry.name),
            entry.symbol,
            0,
            0,
        )
    return bytes(output)


def _pack_depend_records(image: LinkedImage, strings: StringTable) -> bytes:
    output = bytearray()
    for entry in image.dependencies:
        output += struct.pack(
            "<IIII",
            strings.add(entry.soname),
            0,
            1 if entry.weak else 0,
            0,
        )
    return bytes(output)


def _pack_manifest(
    image: LinkedImage,
    strings: StringTable,
    segment_bytes: bytes,
    symbol_bytes: bytes,
    reloc_bytes: bytes,
    import_bytes: bytes,
    export_bytes: bytes,
    depend_bytes: bytes,
) -> bytes:
    segment_table = MANIFEST_HEADER_SIZE
    symbol_table = segment_table + len(segment_bytes)
    reloc_table = symbol_table + len(symbol_bytes)
    import_table = reloc_table + len(reloc_bytes)
    export_table = import_table + len(import_bytes)
    dep_table = export_table + len(export_bytes)
    cap_table = dep_table + len(depend_bytes)
    total_size = cap_table

    header = struct.pack(
        "<IHH" + "I" * 17 + "4xQII",
        MAGIC_CUMF,
        FORMAT_VERSION,
        image.kind,
        total_size,
        0,
        len(strings.data),
        len(image.segments),
        segment_table,
        len(image.symbols),
        symbol_table,
        len(image.relocs),
        reloc_table,
        len(image.imports),
        import_table,
        len(image.exports),
        export_table,
        len(image.dependencies),
        dep_table,
        0,
        cap_table,
        image.build_id,
        ABI_SYSV_AMD64,
        0,
    )
    if len(header) != MANIFEST_HEADER_SIZE:
        raise LinkError(
            f"internal error: CuManifest header is {len(header)} bytes, "
            f"expected {MANIFEST_HEADER_SIZE}"
        )
    return (header + segment_bytes + symbol_bytes + reloc_bytes +
            import_bytes + export_bytes + depend_bytes)


def _pack_magic(image: LinkedImage, manifest_size: int,
                string_size: int) -> bytes:
    flags = MAGIC_FLAG_PIE if image.pie else 0
    magic = MAGIC_CUDL if image.kind == KIND_CUDL else MAGIC_CUEX
    body = struct.pack(
        "<8sHHHHIIIIQIHHI",
        magic,
        FORMAT_VERSION,
        MAGIC_SIZE,
        image.kind,
        flags,
        ABI_SYSV_AMD64,
        manifest_size,
        string_size,
        image.entry_segment,
        image.entry_offset,
        0,
        image.arch,
        image.sys,
        0,
    )
    if len(body) > MAGIC_SIZE:
        raise LinkError("internal error: CuMagic exceeds 64 bytes")
    return body + b"\x00" * (MAGIC_SIZE - len(body))


def build_cuex(image: LinkedImage) -> tuple[bytes, dict[str, bytes]]:
    strings = StringTable()
    segment_bytes = _pack_segment_records(image, strings)
    symbol_bytes = _pack_symbol_records(image, strings)
    reloc_bytes = _pack_reloc_records(image)
    import_bytes = _pack_import_records(image, strings)
    export_bytes = _pack_export_records(image, strings)
    depend_bytes = _pack_depend_records(image, strings)
    manifest = _pack_manifest(image, strings, segment_bytes, symbol_bytes,
                             reloc_bytes, import_bytes, export_bytes,
                             depend_bytes)
    magic = _pack_magic(image, len(manifest), len(strings.data))

    members: dict[str, bytes] = {
        "root/magic": magic,
        "root/manifest": manifest,
        "root/strings": bytes(strings.data),
    }
    for seg in image.segments:
        members[seg.name] = bytes(seg.data)

    return magic, members


def pack_mxa(members: dict[str, bytes], created: str) -> bytes:
    return build_archive(
        members,
        compression="none",
        block_size=64 * 1024,
        created=created,
        tool=TOOL_ID,
        canonical=True,
    )


# ---------------------------------------------------------------------------
# Verification
# ---------------------------------------------------------------------------


def _unpack_manifest(blob: bytes) -> tuple:
    if len(blob) < MANIFEST_HEADER_SIZE:
        raise LinkError("root/manifest is smaller than the fixed header")
    values = struct.unpack_from("<IHH" + "I" * 17 + "4xQII", blob, 0)
    return values


def verify_cuex(magic: bytes, manifest: bytes, strings: bytes,
                read_segment,
                allow_kernel_addresses: bool = False) -> dict[str, int]:
    if len(magic) != MAGIC_SIZE:
        raise LinkError(f"root/magic is {len(magic)} bytes, expected {MAGIC_SIZE}")

    (magic_bytes, version, header_size, kind, flags, abi, manifest_size,
     string_size, entry_segment, entry_offset, kernel_abi, arch, sys,
     reserved) = (
        struct.unpack_from("<8sHHHHIIIIQIHHI", magic, 0)
    )
    if kind == KIND_CUEX:
        expected_magic = MAGIC_CUEX
    elif kind == KIND_CUDL:
        expected_magic = MAGIC_CUDL
    else:
        raise LinkError(f"CuMagic.kind {kind} is not CuEx or CuDL")
    if magic_bytes != expected_magic:
        raise LinkError(
            f"bad magic {magic_bytes!r} for kind {kind}")
    if version != FORMAT_VERSION:
        raise LinkError(f"unsupported CuMagic version {version}")
    if header_size != MAGIC_SIZE:
        raise LinkError(f"CuMagic.header_size is {header_size}, expected {MAGIC_SIZE}")
    if flags & ~(MAGIC_FLAG_SIGNED | MAGIC_FLAG_PIE | MAGIC_FLAG_STRIPPED):
        raise LinkError(f"CuMagic has unknown flag bits 0x{flags:x}")
    if abi != ABI_SYSV_AMD64:
        raise LinkError(f"CuMagic.abi is {abi}, expected {ABI_SYSV_AMD64}")
    if manifest_size != len(manifest):
        raise LinkError("CuMagic.manifest_size disagrees with root/manifest")
    if string_size != len(strings):
        raise LinkError("CuMagic.string_size disagrees with root/strings")
    if kernel_abi != 0:
        raise LinkError("CuMagic.kernel_abi must be zero for CuEx")
    if arch not in (ARCH_ANY, ARCH_X86_64, ARCH_AARCH64):
        raise LinkError(f"CuMagic.arch is invalid: {arch}")
    if sys not in (SYS_ABI_ANY, SYS_ABI_CU, SYS_ABI_POSIX, SYS_ABI_NT):
        raise LinkError(f"CuMagic.sys is invalid: {sys}")
    if reserved != 0:
        raise LinkError("CuMagic.reserved must be zero")

    (manifest_magic, manifest_version, manifest_kind, total_size, manifest_flags,
     manifest_string_size, segment_count, segment_table, symbol_count,
     symbol_table, reloc_count, reloc_table, import_count, import_table,
     export_count, export_table, dep_count, dep_table, cap_count, cap_table,
     build_id, manifest_abi, manifest_reserved) = _unpack_manifest(manifest)

    if manifest_magic != MAGIC_CUMF:
        raise LinkError(f"bad CuManifest magic 0x{manifest_magic:08x}")
    if manifest_version != FORMAT_VERSION:
        raise LinkError(f"unsupported CuManifest version {manifest_version}")
    if manifest_kind != kind:
        raise LinkError(
            f"CuManifest.kind is {manifest_kind}, expected {kind}")
    if total_size != len(manifest):
        raise LinkError("CuManifest.size disagrees with root/manifest length")
    if manifest_flags != 0:
        raise LinkError("CuManifest.flags must be zero")
    if manifest_string_size != len(strings):
        raise LinkError("CuManifest.string_size disagrees with root/strings")
    if manifest_abi != ABI_SYSV_AMD64:
        raise LinkError("CuManifest.abi must be 1")
    if manifest_reserved != 0:
        raise LinkError("CuManifest.reserved must be zero")
    if cap_count != 0:
        raise LinkError("user capability tables are not implemented")

    def check_table(name: str, offset: int, count: int, record_size: int) -> None:
        if offset % 8 != 0:
            raise LinkError(f"{name} offset is not 8-byte aligned")
        if offset < MANIFEST_HEADER_SIZE:
            raise LinkError(f"{name} overlaps the manifest header")
        if count and offset + count * record_size > total_size:
            raise LinkError(f"{name} extends past the manifest")

    check_table("segment_table", segment_table, segment_count, SEGMENT_RECORD_SIZE)
    check_table("symbol_table", symbol_table, symbol_count, SYMBOL_RECORD_SIZE)
    check_table("reloc_table", reloc_table, reloc_count, RELOC_RECORD_SIZE)
    check_table("import_table", import_table, import_count, 16)
    check_table("export_table", export_table, export_count, 16)
    check_table("dep_table", dep_table, dep_count, 16)
    check_table("cap_table", cap_table, cap_count, 16)

    if segment_count == 0:
        raise LinkError("CuEx has no segments")

    segments: list[tuple[int, int, int, int, int, str]] = []
    seen_segment_names: set[str] = set()
    for index in range(segment_count):
        off = segment_table + index * SEGMENT_RECORD_SIZE
        name_off, seg_flags, vaddr, file_size, mem_size, align, seg_reserved = (
            struct.unpack_from("<IIQQQII", manifest, off)
        )
        if seg_reserved != 0:
            raise LinkError("CuSegment.reserved must be zero")
        if seg_flags & ~(SEG_R | SEG_W | SEG_X | SEG_BSS):
            raise LinkError(f"{index}: CuSegment has unknown flags 0x{seg_flags:x}")
        if (seg_flags & SEG_W) and (seg_flags & SEG_X):
            raise LinkError(f"{index}: segment is both writable and executable")
        if not is_power_of_two(align) or align < 16:
            raise LinkError(f"{index}: CuSegment.align is not a power of two >= 16")
        if vaddr % align != 0:
            raise LinkError(f"{index}: CuSegment.vaddr is not aligned")
        if file_size > mem_size:
            raise LinkError(f"{index}: CuSegment.file_size > mem_size")
        if seg_flags & SEG_BSS:
            if file_size != 0:
                raise LinkError(f"{index}: BSS segment has file bytes")
        name = read_cstr(strings, name_off, f"segment {index} name")
        if name in seen_segment_names:
            raise LinkError(f"duplicate segment name {name!r}")
        seen_segment_names.add(name)
        member = read_segment(name)
        if len(member) != file_size:
            raise LinkError(
                f"{index}: member {name!r} is {len(member)} bytes, "
                f"CuSegment says {file_size}"
            )
        if (not allow_kernel_addresses
                and not (flags & MAGIC_FLAG_PIE)
                and vaddr + mem_size > USER_ADDRESS_LIMIT):
            raise LinkError(f"{index}: segment exceeds the user canonical range")
        segments.append((seg_flags, vaddr, file_size, mem_size, align, name))

    ordered = sorted(segments, key=lambda item: item[1])
    for left, right in zip(ordered, ordered[1:]):
        if left[1] + left[3] > right[1]:
            raise LinkError("segments overlap in virtual address space")

    if entry_segment != 0xFFFFFFFF:
        if entry_segment >= segment_count:
            raise LinkError("entry_segment is out of bounds")
        seg_flags, _, _, mem_size, _, _ = segments[entry_segment]
        if not (seg_flags & SEG_X):
            raise LinkError("entry segment is not executable")
        if entry_offset >= mem_size:
            raise LinkError("entry_offset lies outside the entry segment")

    seen_symbol_names: set[str] = set()
    for index in range(symbol_count):
        off = symbol_table + index * SYMBOL_RECORD_SIZE
        name_off, sym_flags, segment, sym_reserved, value, size = (
            struct.unpack_from("<IIIIQQ", manifest, off)
        )
        if sym_reserved != 0:
            raise LinkError("CuSymbol.reserved must be zero")
        if sym_flags & ~(SYM_GLOBAL | SYM_WEAK | SYM_FUNC | SYM_OBJECT):
            raise LinkError(f"symbol {index}: unknown flags 0x{sym_flags:x}")
        symbol_name = read_cstr(strings, name_off, f"symbol {index} name")
        if symbol_name in seen_symbol_names:
            raise LinkError(f"duplicate symbol name {symbol_name!r}")
        seen_symbol_names.add(symbol_name)
        if segment != 0xFFFFFFFF:
            if segment >= segment_count:
                raise LinkError(f"symbol {index}: segment index is out of bounds")
            mem_size = segments[segment][3]
            if value > mem_size or size > mem_size - value:
                raise LinkError(f"symbol {index}: range is outside its segment")
        elif value != 0 or size != 0:
            raise LinkError(
                f"symbol {index}: undefined symbol must have zero value and size")

    if kind == KIND_CUEX and entry_segment == 0xFFFFFFFF:
        raise LinkError("CuEx must have an entry point")

    for index in range(reloc_count):
        off = reloc_table + index * RELOC_RECORD_SIZE
        rtype, symbol, segment, reloc_reserved, offset, addend = (
            struct.unpack_from("<IIIIQQ", manifest, off)
        )
        if reloc_reserved != 0:
            raise LinkError("CuReloc.reserved must be zero")
        if rtype not in (REL_ABS64, REL_ABS32, REL_PC32, REL_PLT32, REL_RELATIVE64):
            raise LinkError(f"relocation {index}: unknown type {rtype}")
        if segment >= segment_count:
            raise LinkError(f"relocation {index}: segment index is out of bounds")
        width = 8 if rtype in (REL_ABS64, REL_RELATIVE64) else 4
        mem_size = segments[segment][3]
        if offset + width > mem_size:
            raise LinkError(f"relocation {index}: target is out of bounds")
        if symbol != 0xFFFFFFFF and symbol >= symbol_count:
            raise LinkError(f"relocation {index}: symbol index is out of bounds")

    return {
        "segments": segment_count,
        "symbols": symbol_count,
        "relocs": reloc_count,
        "manifest_size": len(manifest),
        "string_size": len(strings),
        "entry_segment": entry_segment,
        "entry_offset": entry_offset,
        "build_id": build_id,
        "pie": 1 if flags & MAGIC_FLAG_PIE else 0,
    }


def verify_file(path: Path,
                allow_kernel_addresses: bool = False) -> dict[str, int]:
    with MxaReader(path) as archive:
        archive.verify()
        magic = archive.read_member("root/magic", verify=False)
        manifest = archive.read_member("root/manifest", verify=False)
        strings = archive.read_member("root/strings", verify=False)
        return verify_cuex(
            magic,
            manifest,
            strings,
            lambda member_name: archive.read_member(member_name, verify=False),
            allow_kernel_addresses=allow_kernel_addresses,
        )


# ---------------------------------------------------------------------------
# CLI
# ---------------------------------------------------------------------------


def _elf_machine(path: Path) -> int | None:
    try:
        header = path.read_bytes()[:20]
    except OSError:
        return None
    if len(header) < 20 or header[:4] != ELF_MAGIC:
        return None
    return struct.unpack_from("<H", header, 18)[0]


def expand_inputs(raw_inputs: list[str]) -> list[Path]:
    paths: list[Path] = []
    for raw in raw_inputs:
        path = Path(raw)
        if path.is_dir():
            found = []
            for candidate in sorted(path.rglob("*.o")):
                machine = _elf_machine(candidate)
                # build/obj is shared by the AMD64 and AArch64 kernel builds;
                # ignore objects for another architecture when walking a
                # directory.  An explicitly named object still reports the
                # precise format error from parse_elf.
                if machine is not None and machine != EM_X86_64:
                    continue
                found.append(candidate)
            if not found:
                raise LinkError(f"no x86-64 .o files found under {path}")
            paths.extend(found)
        elif path.is_file():
            paths.append(path)
        else:
            raise LinkError(f"input does not exist: {path}")

    unique: list[Path] = []
    seen: set[Path] = set()
    for path in sorted(paths, key=lambda item: str(item).lower()):
        key = path.resolve()
        if key in seen:
            continue
        seen.add(key)
        unique.append(path)
    return unique


def default_output(raw_inputs: list[str]) -> Path:
    first = Path(raw_inputs[0])
    if first.is_dir():
        stem = first.name
    else:
        stem = first.name
        if stem.lower().endswith(".o"):
            stem = stem[:-2]
    if not stem:
        stem = "linked"
    return Path.cwd() / "CuEx" / (stem + ".cuex")


def resolve_timestamp(value: str | None) -> str:
    if value:
        if value.lower() == "now":
            return datetime.now(timezone.utc).replace(microsecond=0).isoformat().replace(
                "+00:00", "Z"
            )
        return value
    epoch = os.environ.get("SOURCE_DATE_EPOCH")
    if epoch:
        try:
            seconds = int(epoch, 10)
        except ValueError:
            raise LinkError("SOURCE_DATE_EPOCH must be an integer")
        return datetime.fromtimestamp(seconds, timezone.utc).replace(
            microsecond=0
        ).isoformat().replace("+00:00", "Z")
    return "1970-01-01T00:00:00Z"


def write_tree(directory: Path, members: dict[str, bytes],
               image: LinkedImage) -> None:
    directory.mkdir(parents=True, exist_ok=True)
    for name, data in members.items():
        path = directory / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(data)

    if image.entry_segment < len(image.segments):
        entry_text = (
            f"entry: {image.entry_name} -> "
            f"{image.segments[image.entry_segment].name}"
            f"+0x{image.entry_offset:x}")
    else:
        entry_text = "entry: none"
    lines = [
        "CuLinker layout",
        f"kind: {'CuDL' if image.kind == KIND_CUDL else 'CuEx'}",
        f"soname: {image.soname or '-'}",
        f"pie: {'yes' if image.pie else 'no'}",
        f"image_base: 0x{image.image_base:x}",
        entry_text,
        f"build_id: 0x{image.build_id:016x}",
        "",
    ]
    for seg in image.segments:
        permission = ""
        permission += "R" if seg.flags & SEG_R else "-"
        permission += "W" if seg.flags & SEG_W else "-"
        permission += "X" if seg.flags & SEG_X else "-"
        permission += "B" if seg.flags & SEG_BSS else "-"
        lines.append(
            f"{seg.name}: {permission} vaddr=0x{seg.vaddr:016x} "
            f"file=0x{seg.file_size:x} mem=0x{seg.mem_size:x} "
            f"align=0x{seg.align:x}"
        )
    lines.append("")
    for sym in image.symbols:
        lines.append(
            f"symbol {sym.name}: seg={sym.segment} value=0x{sym.value:x} "
            f"size=0x{sym.size:x} flags=0x{sym.flags:x}"
        )
    for reloc in image.relocs:
        lines.append(
            f"reloc type={reloc.rtype} seg={reloc.segment} "
            f"offset=0x{reloc.offset:x} addend=0x{reloc.addend:x}"
        )
    (directory / "layout.txt").write_text("\n".join(lines) + "\n", encoding="utf-8")


def _write_verified(blob: bytes, output: Path, verify: bool,
                    allow_kernel_addresses: bool = False) -> dict[str, int] | None:
    output.parent.mkdir(parents=True, exist_ok=True)
    descriptor, temporary = tempfile.mkstemp(
        prefix=".cuex-", suffix=".tmp", dir=str(output.parent)
    )
    temp_path = Path(temporary)
    try:
        with os.fdopen(descriptor, "wb") as stream:
            stream.write(blob)
            stream.flush()
            os.fsync(stream.fileno())
        summary = (
            verify_file(temp_path,
                        allow_kernel_addresses=allow_kernel_addresses)
            if verify else None
        )
        os.replace(temp_path, output)
        return summary
    except BaseException:
        try:
            temp_path.unlink()
        except OSError:
            pass
        raise


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        prog="CuLinker",
        description=(
            "Link ELF64 ET_REL objects into an MXA-packaged CuEx "
            "(root/magic, root/manifest, root/strings, seg/<n>)."
        ),
    )
    parser.add_argument(
        "inputs",
        nargs="+",
        metavar="OBJ",
        help="ELF64 relocatable object files or directories containing *.o",
    )
    parser.add_argument(
        "-o", "--output", type=Path,
        help="output .cuex path (default: CuEx/<name>.cuex)",
    )
    parser.add_argument(
        "--entry", metavar="SYMBOL",
        help="entry symbol (default: _start, main, then kernel_entry)",
    )
    parser.add_argument(
        "--image-base", metavar="ADDR", default=None,
        help="non-PIE load address (default: 0x400000)",
    )
    parser.add_argument(
        "--pie", action="store_true",
        help="emit a position-independent image (limited: no 32-bit absolutes)",
    )
    parser.add_argument(
        "--dynamic", "--cudl", action="store_true", dest="dynamic",
        help="emit a CuDL dynamic library (implies --pie)",
    )
    parser.add_argument(
        "--soname", metavar="NAME",
        help="CuDL soname (required with --dynamic)",
    )
    parser.add_argument(
        "--needed", action="append", default=[], metavar="SONAME",
        help="record a CuDL dependency (repeatable)",
    )
    parser.add_argument(
        "--allow-kernel-addresses", action="store_true",
        help="permit non-PIE addresses outside the user canonical range "
             "(kernel-image experiments; strict CuEx loaders reject these)",
    )
    parser.add_argument(
        "--defsym", action="append", default=[], metavar="NAME=VALUE",
        help="define an absolute symbol (repeatable; VALUE accepts 0x... and decimal)",
    )
    parser.add_argument(
        "--build-id", metavar="HEX", default=None,
        help="override the deterministic 64-bit build id",
    )
    parser.add_argument(
        "--timestamp", metavar="ISO", default=None,
        help="MXA creation timestamp; 'now' or ISO 8601 (default: SOURCE_DATE_EPOCH or epoch)",
    )
    parser.add_argument(
        "--arch", choices=("any", "x86_64", "amd64", "aarch64"),
        default="x86_64",
        help="CuMagic target arch (default: x86_64)",
    )
    parser.add_argument(
        "--sys", choices=("any", "cu", "posix", "nt"), default="cu",
        help="CuMagic system ABI (default: cu)",
    )
    parser.add_argument(
        "--keep-tree", type=Path, metavar="DIR",
        help="also write the unpacked member tree (root/... and seg/...) to DIR",
    )
    parser.add_argument(
        "--no-verify", action="store_true",
        help="skip reopening and validating the output with MxaReader",
    )
    parser.add_argument(
        "-v", "--verbose", action="store_true",
        help="print per-segment and per-symbol details",
    )
    parser.add_argument(
        "-q", "--quiet", action="store_true",
        help="suppress progress output",
    )
    return parser


def main(argv: list[str] | None = None) -> int:
    parser = build_parser()
    args = parser.parse_args(argv)

    def log(message: str) -> None:
        if not args.quiet:
            print(f"[culinker] {message}", flush=True)

    try:
        if args.dynamic and args.image_base is not None:
            raise LinkError("--dynamic and --image-base are mutually exclusive")
        if args.dynamic:
            args.pie = True
            if not args.soname:
                raise LinkError("--dynamic requires --soname NAME")
        allow_undefined = args.dynamic or bool(args.needed)
        if allow_undefined:
            args.pie = True
        if args.pie and args.image_base is not None:
            raise LinkError("--pie and --image-base are mutually exclusive")
        image_base = 0 if args.pie else (
            parse_int(args.image_base, "--image-base")
            if args.image_base is not None else 0x400000
        )
        if not args.pie:
            if image_base <= 0:
                raise LinkError("--image-base must be greater than zero")
            if image_base % PAGE_SIZE:
                image_base = align_up(image_base, PAGE_SIZE)

        defsyms: dict[str, int] = {}
        for item in args.defsym:
            if "=" not in item:
                raise LinkError(f"--defsym expects NAME=VALUE, got {item!r}")
            name, raw_value = item.split("=", 1)
            name = name.strip()
            if not name:
                raise LinkError("--defsym symbol name must not be empty")
            defsyms[name] = parse_int(raw_value.strip(), f"--defsym {name}")

        build_id = None
        if args.build_id is not None:
            build_id = parse_int(args.build_id, "--build-id")

        config = LinkConfig(
            entry=args.entry,
            image_base=image_base,
            pie=args.pie,
            defsyms=defsyms,
            build_id=build_id,
            allow_kernel_addresses=args.allow_kernel_addresses,
            dynamic=args.dynamic,
            allow_undefined=allow_undefined,
            soname=args.soname,
            needed=list(args.needed),
        )

        inputs = expand_inputs(args.inputs)
        log(f"reading {len(inputs)} object(s)")
        objects = [parse_elf(path, index) for index, path in enumerate(inputs)]

        image = link_objects(objects, config)
        image.arch = ARCH_NAMES[args.arch]
        image.sys = SYS_NAMES[args.sys]
        magic, members = build_cuex(image)
        timestamp = resolve_timestamp(args.timestamp)
        blob = pack_mxa(members, timestamp)

        output = args.output or default_output(args.inputs)
        if args.dynamic and args.output is None:
            output = output.with_suffix(".cudl")
        summary = _write_verified(
            blob,
            output,
            verify=not args.no_verify,
            allow_kernel_addresses=args.allow_kernel_addresses,
        )

        if args.keep_tree:
            write_tree(args.keep_tree, members, image)
            log(f"wrote member tree to {args.keep_tree}")

        if not args.quiet:
            log(
                f"linked {len(objects)} object(s): {len(image.segments)} segment(s), "
                f"{len(image.symbols)} global symbol(s), "
                f"{len(image.relocs)} relocation(s)"
            )
            if args.verbose:
                for seg in image.segments:
                    permissions = "".join((
                        "R" if seg.flags & SEG_R else "-",
                        "W" if seg.flags & SEG_W else "-",
                        "X" if seg.flags & SEG_X else "-",
                        "B" if seg.flags & SEG_BSS else "-",
                    ))
                    log(
                        f"  {seg.name}: {permissions} vaddr=0x{seg.vaddr:016x} "
                        f"file=0x{seg.file_size:x} mem=0x{seg.mem_size:x}"
                    )
            if image.entry_segment < len(image.segments):
                entry_seg = image.segments[image.entry_segment]
                log(
                    f"entry {image.entry_name} = {entry_seg.name}"
                    f"+0x{image.entry_offset:x}"
                )
            else:
                log("entry none (dynamic library)")
            log(f"wrote {output} ({len(blob)} bytes)")
            if summary is not None:
                log(
                    "verified: kind=CuEx "
                    f"segments={summary['segments']} "
                    f"symbols={summary['symbols']} "
                    f"relocs={summary['relocs']} "
                    f"pie={summary['pie']}"
                )
            else:
                log("verification skipped (--no-verify)")
        return 0

    except LinkError as exc:
        print(f"CuLinker: error: {exc}", file=sys.stderr)
        return 2
    except MxaError as exc:
        print(f"CuLinker: MXA error: {exc}", file=sys.stderr)
        return 2
    except OSError as exc:
        print(f"CuLinker: error: {exc}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
