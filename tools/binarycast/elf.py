"""ELF64 executable/shared-object parsing and static CuEx/CuDL conversion.

Only ELF64 little-endian ``ET_EXEC`` and ``ET_DYN`` images are converted.
``ET_REL`` objects belong in a CuSL and are handled by :mod:`binarycast.ar`.

The converter is deliberately static:

* every ``PT_LOAD`` becomes an MXA ``seg/<n>`` member;
* ``R_*_RELATIVE`` and ``ABS64``/``GLOB_DAT``/``JUMP_SLOT`` relocations that
  reference a symbol defined in the same image are applied at conversion
  time using the chosen load base;
* dynamic imports (``DT_NEEDED`` or undefined global dynamic symbols) and
  every other relocation type are rejected with a precise diagnostic.

Nothing is copied from a host runtime and no host code is executed.
"""

from __future__ import annotations

import struct
from dataclasses import dataclass, field
from pathlib import Path

from .common import (
    ARCH_AARCH64,
    ARCH_NAMES,
    ARCH_X86_64,
    BinaryCastError,
    ConversionImage,
    ConvertOptions,
    OutExport,
    OutImport,
    OutSegment,
    OutSymbol,
    CUDL_DEFAULT_BASE,
    CUEX_DEFAULT_BASE,
    CU_USER_MAX_END,
    CU_USER_MIN_BASE,
    PAGE_SIZE,
    SEG_BSS,
    SEG_EXEC,
    SEG_READ,
    SEG_WRITE,
    SYS_CU,
    SYM_FUNC,
    SYM_GLOBAL,
    SYM_OBJECT,
    SYM_WEAK,
    USER_ADDRESS_LIMIT,
    align_down,
    align_up,
    arch_name,
    compute_build_id,
    find_segment_for_address,
    is_power_of_two,
    parse_int,
    read_cstr,
    require,
)

ELF_MAGIC = b"\x7fELF"
ELFCLASS64 = 2
ELFDATA2LSB = 1
EV_CURRENT = 1

ET_REL = 1
ET_EXEC = 2
ET_DYN = 3

EM_X86_64 = 62
EM_AARCH64 = 183

PT_LOAD = 1
PT_DYNAMIC = 2
PT_TLS = 7

PF_X = 0x1
PF_W = 0x2
PF_R = 0x4

SHT_PROGBITS = 1
SHT_SYMTAB = 2
SHT_STRTAB = 3
SHT_RELA = 4
SHT_DYNAMIC = 6
SHT_REL = 9
SHT_DYNSYM = 11

SHF_WRITE = 0x1
SHF_ALLOC = 0x2
SHF_EXECINSTR = 0x4
SHF_TLS = 0x400

SHN_UNDEF = 0
SHN_ABS = 0xFFF1
SHN_COMMON = 0xFFF2
SHN_XINDEX = 0xFFFF

STB_LOCAL = 0
STB_GLOBAL = 1
STB_WEAK = 2

STT_NOTYPE = 0
STT_OBJECT = 1
STT_FUNC = 2
STT_SECTION = 3
STT_FILE = 4
STT_COMMON = 5
STT_TLS = 6

STV_DEFAULT = 0
STV_PROTECTED = 3

DT_NULL = 0
DT_NEEDED = 1
DT_PLTRELSZ = 2
DT_PLTREL = 20
DT_HASH = 4
DT_STRTAB = 5
DT_SYMTAB = 6
DT_RELA = 7
DT_RELASZ = 8
DT_RELAENT = 9
DT_STRSZ = 10
DT_SYMENT = 11
DT_SONAME = 14
DT_REL = 17
DT_RELSZ = 18
DT_RELENT = 19
DT_TEXTREL = 22
DT_JMPREL = 23
DT_GNU_HASH = 0x6FFFFEF5

# Relocation type names and the set the static converter can apply.
X86_64_RELOCS = {
    0: "R_X86_64_NONE",
    1: "R_X86_64_64",
    2: "R_X86_64_PC32",
    4: "R_X86_64_PLT32",
    5: "R_X86_64_COPY",
    6: "R_X86_64_GLOB_DAT",
    7: "R_X86_64_JUMP_SLOT",
    8: "R_X86_64_RELATIVE",
    9: "R_X86_64_GOTPCREL",
    10: "R_X86_64_32",
    11: "R_X86_64_32S",
    16: "R_X86_64_DTPMOD64",
    17: "R_X86_64_DTPOFF64",
    18: "R_X86_64_TPOFF64",
    24: "R_X86_64_PC64",
    37: "R_X86_64_IRELATIVE",
    41: "R_X86_64_GOTPCRELX",
    42: "R_X86_64_REX_GOTPCRELX",
}
AARCH64_RELOCS = {
    0: "R_AARCH64_NONE",
    257: "R_AARCH64_ABS64",
    258: "R_AARCH64_ABS32",
    259: "R_AARCH64_ABS16",
    260: "R_AARCH64_PREL64",
    261: "R_AARCH64_PREL32",
    262: "R_AARCH64_PREL16",
    1024: "R_AARCH64_COPY",
    1025: "R_AARCH64_GLOB_DAT",
    1026: "R_AARCH64_JUMP_SLOT",
    1027: "R_AARCH64_RELATIVE",
    1028: "R_AARCH64_TLS_DTPMOD64",
    1029: "R_AARCH64_TLS_DTPREL64",
    1030: "R_AARCH64_TLS_TPREL64",
    1031: "R_AARCH64_TLSDESC",
    1032: "R_AARCH64_IRELATIVE",
}

# Relocation types that produce a 64-bit write at the target.
REL_64BIT = {
    EM_X86_64: {1, 6, 7, 8},
    EM_AARCH64: {257, 1025, 1026, 1027},
}
# Types resolved as B + A.
REL_RELATIVE = {EM_X86_64: 8, EM_AARCH64: 1027}
# Types resolved as S + A (or S for GLOB_DAT/JUMP_SLOT).
REL_SYMBOL = {
    EM_X86_64: {1: "ABS64", 6: "GLOB_DAT", 7: "JUMP_SLOT"},
    EM_AARCH64: {257: "ABS64", 1025: "GLOB_DAT", 1026: "JUMP_SLOT"},
}
REL_NONE = {EM_X86_64: 0, EM_AARCH64: 0}


def _reloc_name(machine: int, rtype: int) -> str:
    table = X86_64_RELOCS if machine == EM_X86_64 else AARCH64_RELOCS
    return table.get(rtype, f"relocation type {rtype}")


@dataclass
class ProgramHeader:
    index: int
    p_type: int
    flags: int
    offset: int
    vaddr: int
    paddr: int
    filesz: int
    memsz: int
    align: int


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


@dataclass
class ElfSymbolEntry:
    index: int
    name: str
    value: int
    size: int
    bind: int
    typ: int
    other: int
    shndx: int

    @property
    def visibility(self) -> int:
        return self.other & 0x3


@dataclass
class ElfReloc:
    offset: int
    rtype: int
    symbol: int
    addend: int
    source: str


@dataclass
class SymbolCandidate:
    name: str
    value: int
    size: int
    bind: int
    typ: int
    shndx: int
    visibility: int = STV_DEFAULT


class ElfFile:
    """A validated ELF64 ET_EXEC / ET_DYN file."""

    def __init__(self, path: Path):
        self.path = Path(path)
        self.raw = self.path.read_bytes()
        self.phdrs: list[ProgramHeader] = []
        self.loads: list[ProgramHeader] = []
        self.sections: list[Section] = []
        self.section_by_name: dict[str, Section] = {}
        self.symbols: dict[str, SymbolCandidate] = {}
        self.dynsymbols: list[ElfSymbolEntry] = []
        self.dynsymbols_complete = False
        self.relocs: list[ElfReloc] = []
        self.dynamic_tags: dict[int, list[int]] = {}
        self.needed: list[str] = []
        self.soname: str | None = None
        self.has_dynamic = False
        self.has_textrel = False
        self.has_tls = False
        self.link_base = 0
        self._strtab: bytes | None = None
        self._dynstr: bytes | None = None
        self._parse_header()
        self._parse_program_headers()
        self._parse_sections()
        self._validate_loads()
        self._parse_dynamic()

    # -- header ---------------------------------------------------------

    def _parse_header(self) -> None:
        raw = self.raw
        require(len(raw) >= 64, f"{self.path.name}: file is smaller than an ELF64 header")
        require(raw[:4] == ELF_MAGIC, f"{self.path.name}: not an ELF file")
        require(raw[4] == ELFCLASS64,
                f"{self.path.name}: only ELF64 is supported (EI_CLASS={raw[4]})")
        require(raw[5] == ELFDATA2LSB,
                f"{self.path.name}: only little-endian ELF is supported")
        require(raw[6] == EV_CURRENT,
                f"{self.path.name}: unsupported ELF version {raw[6]}")
        (self.e_type, self.e_machine, self.e_version, self.e_entry, self.e_phoff,
         self.e_shoff, self.e_flags, self.e_ehsize, self.e_phentsize,
         self.e_phnum, self.e_shentsize, self.e_shnum,
         self.e_shstrndx) = struct.unpack_from("<HHIQQQIHHHHHH", raw, 16)

        if self.e_type == ET_REL:
            raise BinaryCastError(
                f"{self.path.name}: ELF ET_REL objects are not executables; "
                "pack them into a CuSL archive (.a/.lib) instead"
            )
        require(self.e_type in (ET_EXEC, ET_DYN),
                f"{self.path.name}: unsupported ELF e_type {self.e_type}; "
                "only ET_EXEC and ET_DYN are converted")
        require(self.e_machine in (EM_X86_64, EM_AARCH64),
                f"{self.path.name}: unsupported ELF machine {self.e_machine}; "
                "only EM_X86_64 (62) and EM_AARCH64 (183) are supported")
        require(self.e_version == EV_CURRENT,
                f"{self.path.name}: unsupported ELF e_version {self.e_version}")
        if self.e_phnum == 0xFFFF:
            raise BinaryCastError(
                f"{self.path.name}: extended program-header counts (PN_XNUM) "
                "are not supported"
            )
        require(self.e_phentsize == 56,
                f"{self.path.name}: unexpected program-header size "
                f"{self.e_phentsize}")
        require(self.e_phnum > 0, f"{self.path.name}: ELF has no program headers")
        require(self.e_phoff + self.e_phnum * self.e_phentsize <= len(raw),
                f"{self.path.name}: program-header table is out of bounds")
        if self.e_shoff:
            require(self.e_shentsize == 64,
                    f"{self.path.name}: unexpected section-header size "
                    f"{self.e_shentsize}")
        self.arch = ARCH_X86_64 if self.e_machine == EM_X86_64 else ARCH_AARCH64

    # -- program headers ------------------------------------------------

    def _parse_program_headers(self) -> None:
        for index in range(self.e_phnum):
            offset = self.e_phoff + index * self.e_phentsize
            (p_type, p_flags, p_offset, p_vaddr, p_paddr, p_filesz, p_memsz,
             p_align) = struct.unpack_from("<IIQQQQQQ", self.raw, offset)
            phdr = ProgramHeader(index, p_type, p_flags, p_offset, p_vaddr,
                                 p_paddr, p_filesz, p_memsz, p_align)
            self.phdrs.append(phdr)
            if p_type == PT_LOAD and p_memsz != 0:
                if p_filesz > p_memsz:
                    raise BinaryCastError(
                        f"{self.path.name}: PT_LOAD segment {index} has "
                        f"p_filesz {p_filesz} > p_memsz {p_memsz}"
                    )
                if p_offset + p_filesz > len(self.raw):
                    raise BinaryCastError(
                        f"{self.path.name}: PT_LOAD segment {index} extends "
                        "past end of file"
                    )
                self.loads.append(phdr)
            elif p_type == PT_TLS:
                self.has_tls = True

    def _validate_loads(self) -> None:
        require(self.loads, f"{self.path.name}: ELF has no loadable PT_LOAD segments")
        ordered = sorted(self.loads, key=lambda item: item.vaddr)
        for left, right in zip(ordered, ordered[1:]):
            if left.vaddr + left.memsz > right.vaddr:
                raise BinaryCastError(
                    f"{self.path.name}: PT_LOAD segments overlap in virtual "
                    f"address space at 0x{right.vaddr:x}"
                )
        for segment in self.loads:
            if (segment.flags & PF_W) and (segment.flags & PF_X):
                raise BinaryCastError(
                    f"{self.path.name}: PT_LOAD at 0x{segment.vaddr:x} is both "
                    "writable and executable (W+X); the Cu formats forbid this"
                )
            if not (segment.flags & PF_R):
                raise BinaryCastError(
                    f"{self.path.name}: PT_LOAD at 0x{segment.vaddr:x} is not "
                    "readable; Cu segments must be readable"
                )
            if segment.vaddr + segment.memsz > USER_ADDRESS_LIMIT:
                raise BinaryCastError(
                    f"{self.path.name}: PT_LOAD at 0x{segment.vaddr:x} lies "
                    "outside the user canonical address range"
                )
            if segment.align != 0 and not is_power_of_two(segment.align):
                raise BinaryCastError(
                    f"{self.path.name}: PT_LOAD at 0x{segment.vaddr:x} has "
                    f"non-power-of-two alignment {segment.align}"
                )
        self.link_base = align_down(min(seg.vaddr for seg in self.loads), PAGE_SIZE)

    # -- sections -------------------------------------------------------

    def _parse_sections(self) -> None:
        raw = self.raw
        if not self.e_shoff:
            return
        shnum = self.e_shnum
        shstrndx = self.e_shstrndx
        if shnum == 0:
            if self.e_shoff + 64 > len(raw):
                raise BinaryCastError(
                    f"{self.path.name}: extended section count is out of bounds")
            shnum = struct.unpack_from("<Q", raw, self.e_shoff + 32)[0]
        require(self.e_shoff + shnum * 64 <= len(raw),
                f"{self.path.name}: section-header table is out of bounds")
        if shstrndx == SHN_XINDEX:
            shstrndx = struct.unpack_from("<I", raw, self.e_shoff + 40)[0]
        descriptors = [struct.unpack_from("<IIQQQQIIQQ", raw,
                                          self.e_shoff + i * 64)
                       for i in range(shnum)]
        if shstrndx == 0:
            shstr = b""
        else:
            require(shstrndx < shnum,
                    f"{self.path.name}: invalid section-name string table index")
            shstr_off, shstr_size = descriptors[shstrndx][4], descriptors[shstrndx][5]
            require(shstr_off + shstr_size <= len(raw),
                    f"{self.path.name}: section-name string table is out of bounds")
            shstr = raw[shstr_off:shstr_off + shstr_size]

        for index, (name_off, sh_type, flags, addr, offset, size, link, info,
                    addralign, entsize) in enumerate(descriptors):
            name = read_cstr(shstr, name_off,
                             f"{self.path.name} section name") if shstr else ""
            if sh_type == 8:  # SHT_NOBITS
                data = b""
            else:
                require(offset + size <= len(raw),
                        f"{self.path.name}: section {name!r} extends past end "
                        "of file")
                data = raw[offset:offset + size]
            section = Section(index, name, sh_type, flags, addr, offset, size,
                              link, info, addralign, entsize, data)
            self.sections.append(section)
            if name:
                self.section_by_name.setdefault(name, section)
            if sh_type == SHT_DYNSYM:
                self.has_dynamic = True

        if self.section_by_name.get(".dynsym") is not None:
            self._parse_dynsym_section()
        if self.section_by_name.get(".symtab") is not None:
            self._parse_symtab_section()

    def _symbols_from_section(self, section: Section) -> list[ElfSymbolEntry]:
        require(section.link < len(self.sections),
                f"{self.path.name}: symbol table {section.name!r} has an "
                "invalid string-table link")
        strtab = self.sections[section.link].data
        entsize = section.entsize or 24
        require(entsize >= 24 and section.size % entsize == 0,
                f"{self.path.name}: malformed {section.name!r} entry size")
        result: list[ElfSymbolEntry] = []
        for index in range(section.size // entsize):
            name_off, info, other, shndx, value, size = struct.unpack_from(
                "<IBBHQQ", section.data, index * entsize)
            name = read_cstr(strtab, name_off,
                             f"{self.path.name} symbol name") if strtab else ""
            if shndx == SHN_XINDEX:
                raise BinaryCastError(
                    f"{self.path.name}: SHN_XINDEX symbol indices are not supported")
            result.append(ElfSymbolEntry(
                index=index, name=name, value=value, size=size,
                bind=info >> 4, typ=info & 0xF, other=other, shndx=shndx))
        return result

    def _parse_dynsym_section(self) -> None:
        section = self.section_by_name[".dynsym"]
        self.dynsymbols = self._symbols_from_section(section)
        self.dynsymbols_complete = True
        self._strtab = self.sections[section.link].data

    def _parse_symtab_section(self) -> None:
        try:
            table = self._symbols_from_section(self.section_by_name[".symtab"])
        except BinaryCastError:
            raise
        for entry in table:
            self._consider_symbol(entry)

    def _consider_symbol(self, entry: ElfSymbolEntry) -> None:
        if entry.typ in (STT_FILE, STT_SECTION, STT_COMMON):
            return
        if entry.typ == STT_TLS:
            self.has_tls = True
            return
        if entry.bind not in (STB_GLOBAL, STB_WEAK):
            return
        if entry.shndx in (SHN_UNDEF, SHN_ABS, SHN_COMMON):
            return
        candidate = SymbolCandidate(entry.name, entry.value, entry.size,
                                    entry.bind, entry.typ, entry.shndx,
                                    entry.visibility)
        previous = self.symbols.get(entry.name)
        if previous is None or self._symbol_rank(candidate) > self._symbol_rank(previous):
            self.symbols[entry.name] = candidate

    @staticmethod
    def _symbol_rank(candidate: SymbolCandidate) -> tuple[int, int, int]:
        return (1 if candidate.bind == STB_GLOBAL else 0,
                1 if candidate.typ == STT_FUNC else 0,
                candidate.size)

    # -- dynamic section ------------------------------------------------

    def _dynamic_bytes(self) -> bytes | None:
        section = self.section_by_name.get(".dynamic")
        if section is not None:
            return section.data
        for phdr in self.phdrs:
            if phdr.p_type == PT_DYNAMIC:
                require(phdr.offset + phdr.filesz <= len(self.raw),
                        f"{self.path.name}: PT_DYNAMIC is out of bounds")
                return self.raw[phdr.offset:phdr.offset + phdr.filesz]
        return None

    def _parse_dynamic(self) -> None:
        blob = self._dynamic_bytes()
        if blob is None:
            # Relocation sections can exist without a .dynamic/PT_DYNAMIC
            # segment (for example in a synthetic or partially linked image).
            # TLS is rejected by convert(), not here, so inspection still
            # reports the file structure.
            self._parse_relocations()
            return
        self.has_dynamic = True
        for offset in range(0, len(blob) - 15, 16):
            tag, value = struct.unpack_from("<qQ", blob, offset)
            if tag == DT_NULL:
                break
            self.dynamic_tags.setdefault(tag, []).append(value)

        if not self.dynsymbols_complete:
            self._parse_dynsym_from_tags()

        if DT_TEXTREL in self.dynamic_tags:
            self.has_textrel = True

        dynstr = self._dynstr
        if dynstr is None and DT_STRTAB in self.dynamic_tags:
            dynstr = self._dynamic_strtab()
        if dynstr is not None:
            for str_off in self.dynamic_tags.get(DT_NEEDED, []):
                try:
                    self.needed.append(read_cstr(dynstr, str_off, "DT_NEEDED"))
                except BinaryCastError:
                    pass
            for str_off in self.dynamic_tags.get(DT_SONAME, []):
                try:
                    self.soname = read_cstr(dynstr, str_off, "DT_SONAME")
                except BinaryCastError:
                    pass

        self._parse_relocations()

    def _vaddr_to_offset(self, vaddr: int, width: int = 1) -> int | None:
        for segment in self.loads:
            if segment.vaddr <= vaddr and vaddr + width <= segment.vaddr + segment.filesz:
                return segment.offset + (vaddr - segment.vaddr)
        return None

    def _read_vaddr(self, vaddr: int, width: int) -> bytes | None:
        offset = self._vaddr_to_offset(vaddr, width)
        if offset is None:
            return None
        return self.raw[offset:offset + width]

    def _dynamic_strtab(self) -> bytes | None:
        addrs = self.dynamic_tags.get(DT_STRTAB)
        if not addrs:
            return None
        vaddr = addrs[0]
        size = self.dynamic_tags.get(DT_STRSZ, [0])[0]
        if size:
            offset = self._vaddr_to_offset(vaddr, size)
            if offset is None:
                return None
            return self.raw[offset:offset + size]
        offset = self._vaddr_to_offset(vaddr)
        if offset is None:
            return None
        for segment in self.loads:
            if segment.vaddr <= vaddr < segment.vaddr + segment.filesz:
                end = segment.offset + segment.filesz
                return self.raw[offset:end]
        return None

    def _dynsym_count_from_hash(self) -> int | None:
        addrs = self.dynamic_tags.get(DT_HASH)
        if addrs:
            blob = self._read_vaddr(addrs[0], 8)
            if blob is not None:
                _nbucket, nchain = struct.unpack("<II", blob)
                return nchain
        addrs = self.dynamic_tags.get(DT_GNU_HASH)
        if addrs:
            return self._gnu_hash_count(addrs[0])
        return None

    def _gnu_hash_count(self, vaddr: int) -> int | None:
        header = self._read_vaddr(vaddr, 16)
        if header is None:
            return None
        nbuckets, symoffset, bloom_size, _bloom_shift = struct.unpack("<IIII", header)
        buckets_va = vaddr + 16 + bloom_size * 8
        buckets = self._read_vaddr(buckets_va, nbuckets * 4)
        if buckets is None:
            return None
        chains_va = buckets_va + nbuckets * 4
        maximum = symoffset
        for index in range(nbuckets):
            bucket = struct.unpack_from("<I", buckets, index * 4)[0]
            if bucket == 0:
                continue
            if bucket < symoffset:
                return None
            symbol = bucket
            while True:
                value = self._read_vaddr(chains_va + (symbol - symoffset) * 4, 4)
                if value is None:
                    return None
                chain = struct.unpack("<I", value)[0]
                maximum = max(maximum, symbol + 1)
                if chain & 1:
                    break
                symbol += 1
                if symbol - symoffset > 0x1000000:
                    return None
        return maximum

    def _parse_dynsym_from_tags(self) -> None:
        symtab = self.dynamic_tags.get(DT_SYMTAB)
        if not symtab:
            return
        symtab_va = symtab[0]
        sym_ent = self.dynamic_tags.get(DT_SYMENT, [24])[0]
        if sym_ent < 24:
            raise BinaryCastError(
                f"{self.path.name}: DT_SYMENT is {sym_ent}, expected 24")
        dynstr = self._dynamic_strtab()
        if dynstr is None:
            return
        self._dynstr = dynstr
        self._strtab = dynstr
        count = self._dynsym_count_from_hash()
        if count is None:
            self.dynsymbols_complete = False
            return
        if count > 0x100000:
            raise BinaryCastError(
                f"{self.path.name}: dynamic symbol count {count} is implausible")
        for index in range(count):
            blob = self._read_vaddr(symtab_va + index * sym_ent, sym_ent)
            if blob is None:
                raise BinaryCastError(
                    f"{self.path.name}: dynamic symbol {index} is out of bounds")
            name_off, info, other, shndx, value, size = struct.unpack_from(
                "<IBBHQQ", blob, 0)
            name = read_cstr(dynstr, name_off,
                             f"{self.path.name} dynamic symbol name")
            self.dynsymbols.append(ElfSymbolEntry(
                index=index, name=name, value=value, size=size,
                bind=info >> 4, typ=info & 0xF, other=other, shndx=shndx))
        self.dynsymbols_complete = True

    def _parse_relocations(self) -> None:
        # Prefer section headers: they name the tables and give exact bounds.
        dynamic_sections = [section for section in self.sections
                            if section.type in (SHT_RELA, SHT_REL)
                            and section.info == 0]
        if dynamic_sections:
            for section in dynamic_sections:
                self._parse_reloc_section(section)
            return

        for tag, size_tag, ent_tag, is_rela in (
            (DT_RELA, DT_RELASZ, DT_RELAENT, True),
            (DT_REL, DT_RELSZ, DT_RELENT, False),
        ):
            addrs = self.dynamic_tags.get(tag)
            if not addrs:
                continue
            vaddr = addrs[0]
            size = self.dynamic_tags.get(size_tag, [0])[0]
            entsize = self.dynamic_tags.get(ent_tag, [24 if is_rela else 16])[0]
            if size == 0:
                continue
            self._parse_reloc_blob(vaddr, size, entsize, is_rela,
                                   f"DT_{'RELA' if is_rela else 'REL'}")

        jmprel = self.dynamic_tags.get(DT_JMPREL)
        if jmprel:
            vaddr = jmprel[0]
            size = self.dynamic_tags.get(DT_PLTRELSZ, [0])[0]
            pltrel = self.dynamic_tags.get(DT_PLTREL, [7])[0]
            is_rela = pltrel == DT_RELA
            entsize = 24 if is_rela else 16
            if size:
                self._parse_reloc_blob(vaddr, size, entsize, is_rela, "DT_JMPREL")

    def _parse_reloc_section(self, section: Section) -> None:
        entsize = section.entsize or (24 if section.type == SHT_RELA else 16)
        if entsize <= 0 or section.size % entsize != 0:
            raise BinaryCastError(
                f"{self.path.name}: malformed relocation section {section.name!r}")
        is_rela = section.type == SHT_RELA
        for index in range(section.size // entsize):
            if is_rela:
                r_offset, r_info, r_addend = struct.unpack_from(
                    "<QQq", section.data, index * entsize)
            else:
                r_offset, r_info = struct.unpack_from(
                    "<QQ", section.data, index * entsize)
                r_addend = self._rel_addend(r_offset, r_info)
            self.relocs.append(ElfReloc(
                offset=r_offset, rtype=r_info & 0xFFFFFFFF,
                symbol=r_info >> 32, addend=r_addend,
                source=section.name))

    def _parse_reloc_blob(self, vaddr: int, size: int, entsize: int,
                          is_rela: bool, source: str) -> None:
        require(entsize >= 16 and size % entsize == 0,
                f"{self.path.name}: malformed {source} relocation table")
        offset = self._vaddr_to_offset(vaddr, size)
        if offset is None:
            raise BinaryCastError(
                f"{self.path.name}: {source} relocation table is out of bounds")
        blob = self.raw[offset:offset + size]
        for index in range(size // entsize):
            if is_rela:
                r_offset, r_info, r_addend = struct.unpack_from(
                    "<QQq", blob, index * entsize)
            else:
                r_offset, r_info = struct.unpack_from(
                    "<QQ", blob, index * entsize)
                r_addend = self._rel_addend(r_offset, r_info)
            self.relocs.append(ElfReloc(
                offset=r_offset, rtype=r_info & 0xFFFFFFFF,
                symbol=r_info >> 32, addend=r_addend, source=source))

    def _rel_addend(self, r_offset: int, r_info: int) -> int:
        rtype = r_info & 0xFFFFFFFF
        if rtype not in REL_64BIT[self.e_machine]:
            return 0
        blob = self._read_vaddr(r_offset, 8)
        if blob is None:
            raise BinaryCastError(
                f"{self.path.name}: REL relocation target 0x{r_offset:x} "
                "is out of bounds")
        return struct.unpack("<q", blob)[0]

    # -- analysis -------------------------------------------------------

    def _dyn_symbol_at(self, index: int) -> ElfSymbolEntry | None:
        if index < len(self.dynsymbols):
            return self.dynsymbols[index]
        return None

    def unresolved_imports(self) -> list[ElfSymbolEntry]:
        return [entry for entry in self.dynsymbols
                if entry.shndx == SHN_UNDEF and entry.name and
                entry.bind in (STB_GLOBAL, STB_WEAK)]

    def resolved_exports(self) -> list[ElfSymbolEntry]:
        return [entry for entry in self.dynsymbols
                if entry.shndx not in (SHN_UNDEF, SHN_ABS, SHN_COMMON) and
                entry.name and entry.bind in (STB_GLOBAL, STB_WEAK) and
                entry.typ in (STT_NOTYPE, STT_OBJECT, STT_FUNC) and
                entry.visibility in (STV_DEFAULT, STV_PROTECTED)]

    def check_dynamic_requirements(self) -> None:
        if self.needed:
            names = ", ".join(self.needed)
            raise BinaryCastError(
                f"{self.path.name}: the image requires shared libraries "
                f"(DT_NEEDED: {names}); dynamic binding is not implemented, "
                "so this ELF cannot be converted statically")
        for entry in self.unresolved_imports():
            if entry.bind != STB_WEAK:
                raise BinaryCastError(
                    f"{self.path.name}: unresolved dynamic import "
                    f"{entry.name!r} requires runtime symbol binding")
        referenced = {reloc.symbol for reloc in self.relocs
                      if reloc.rtype in REL_SYMBOL[self.e_machine]}
        for index in referenced:
            entry = self._dyn_symbol_at(index)
            if entry is not None and entry.shndx == SHN_UNDEF and entry.name:
                raise BinaryCastError(
                    f"{self.path.name}: relocation references undefined "
                    f"dynamic symbol {entry.name!r}; runtime binding is not "
                    "implemented")

    def inspect(self) -> dict:
        symbol_count = 0
        seen: set[str] = set()
        for entry in list(self.dynsymbols) + [
            entry for section in self.sections
            if section.type == SHT_SYMTAB
            for entry in self._symbols_from_section(section)
        ]:
            if (entry.name and entry.shndx not in (SHN_UNDEF, SHN_ABS, SHN_COMMON)
                    and entry.bind in (STB_GLOBAL, STB_WEAK) and entry.name not in seen):
                seen.add(entry.name)
                symbol_count += 1
        return {
            "format": "elf64",
            "type": "exec" if self.e_type == ET_EXEC else "dyn",
            "machine": self.e_machine,
            "arch": self.arch,
            "sys": SYS_CU,
            "entry": self.e_entry,
            "image_base": self.link_base,
            "sections": len(self.sections),
            "segments": len(self.loads),
            "symbols": symbol_count,
            "imports": len(self.unresolved_imports()),
            "exports": len(self.resolved_exports()),
            "relocations": len(self.relocs),
            "needed": list(self.needed),
            "soname": self.soname,
            "tls": self.has_tls,
        }


# ---------------------------------------------------------------------------
# Conversion
# ---------------------------------------------------------------------------


def _select_kind(elf: ElfFile, options: ConvertOptions) -> str:
    suffix = (options.path or elf.path).suffix.lower()
    if suffix == ".so" or ".so." in (options.path or elf.path).name:
        default = "cudl"
    elif suffix == ".elf":
        default = "cuex"
    else:
        default = "cuex" if elf.e_type == ET_EXEC or elf.e_entry else "cudl"
    if options.kind is not None and options.kind != default:
        raise BinaryCastError(
            f"{elf.path.name}: an ELF {'executable' if default == 'cuex' else 'shared object'} "
            f"converts to a {default.upper()}, not {options.kind.upper()}")
    return default


def _default_base(elf: ElfFile, kind: str) -> int:
    if elf.e_type == ET_EXEC:
        return elf.link_base
    if elf.link_base:
        return elf.link_base
    return CUEX_DEFAULT_BASE if kind == "cuex" else CUDL_DEFAULT_BASE


def _checked_entry(elf: ElfFile, segments: list[OutSegment],
                   found: tuple[int, int] | None, description: str) -> tuple[int, int]:
    if found is None:
        raise BinaryCastError(
            f"{elf.path.name}: entry {description} does not fall inside a "
            "loadable segment")
    segment_index, offset = found
    segment = segments[segment_index]
    if offset >= segment.mem_size:
        raise BinaryCastError(
            f"{elf.path.name}: entry {description} lies at or beyond the end "
            "of its segment")
    if not (segment.flags & SEG_EXEC):
        raise BinaryCastError(
            f"{elf.path.name}: entry {description} is not in an executable "
            "segment")
    return segment_index, offset


def _resolve_entry(elf: ElfFile, segments: list[OutSegment], bias: int,
                   output_base: int, entry_spec: str | None) -> tuple[int, int]:
    """Return ``(segment_index, offset)`` or ``(0xFFFFFFFF, 0)``."""
    by_name = {symbol.name: symbol for symbol in elf.symbols.values()}
    if entry_spec:
        if entry_spec in by_name:
            symbol = by_name[entry_spec]
            found = find_segment_for_address(segments, symbol.value + bias)
            return _checked_entry(elf, segments, found,
                                  f"symbol {entry_spec!r}")
        value = parse_int(entry_spec, "--entry")
        candidates = [value]
        if elf.e_type == ET_EXEC:
            candidates.append(elf.link_base + value)
        else:
            candidates.append(output_base + value)
        for candidate in candidates:
            found = find_segment_for_address(segments, candidate)
            if found is not None:
                return _checked_entry(elf, segments, found,
                                      f"address 0x{candidate:x}")
        raise BinaryCastError(
            f"{elf.path.name}: --entry {entry_spec!r} does not name a symbol "
            "or fall inside a loadable segment")

    if elf.e_entry == 0:
        if elf.e_type == ET_DYN:
            return 0xFFFFFFFF, 0
        raise BinaryCastError(
            f"{elf.path.name}: ET_EXEC image has no entry point; pass --entry")
    found = find_segment_for_address(segments, elf.e_entry + bias)
    return _checked_entry(elf, segments, found,
                          f"point 0x{elf.e_entry + bias:x}")


def convert(path: Path, options: ConvertOptions) -> ConversionImage:
    elf = ElfFile(path)
    options.path = Path(path)
    kind = _select_kind(elf, options)

    if options.arch is not None and options.arch != elf.arch:
        raise BinaryCastError(
            f"{path.name}: input is {arch_name(elf.arch)} but --arch selects "
            f"{arch_name(options.arch)}")

    elf.check_dynamic_requirements()
    if elf.has_tls:
        raise BinaryCastError(
            f"{path.name}: TLS segments/sections are not supported")

    output_base = options.image_base if options.image_base is not None else _default_base(elf, kind)
    require(output_base > 0, f"{path.name}: image base must be non-zero")
    require(output_base % PAGE_SIZE == 0,
            f"{path.name}: image base 0x{output_base:x} is not page-aligned")
    if elf.e_type == ET_EXEC and options.image_base is not None and \
            options.image_base != elf.link_base:
        raise BinaryCastError(
            f"{path.name}: ET_EXEC is linked at 0x{elf.link_base:x}; rebasing "
            "it is unsafe because absolute addresses are already resolved. "
            "Omit --image-base or use a PIE/ET_DYN input")
    highest = max(segment.vaddr + segment.memsz for segment in elf.loads)
    if output_base + (highest - elf.link_base) > USER_ADDRESS_LIMIT:
        raise BinaryCastError(
            f"{path.name}: image at 0x{output_base:x} exceeds the user "
            "canonical address range")

    bias = output_base - elf.link_base
    segments: list[OutSegment] = []
    for index, phdr in enumerate(elf.loads):
        flags = SEG_READ
        if phdr.flags & PF_W:
            flags |= SEG_WRITE
        if phdr.flags & PF_X:
            flags |= SEG_EXEC
        require(phdr.align == 0 or is_power_of_two(phdr.align),
                f"{path.name}: PT_LOAD alignment {phdr.align} is not a power "
                "of two")

        # The Beta 1.1 user loader maps page-granular segments: it requires
        # the segment vaddr to be page-aligned and copies file bytes from
        # the start of the segment.  Pad at the front so the original bytes
        # land at their link-time addresses.
        vaddr = phdr.vaddr + bias
        aligned = align_down(vaddr, PAGE_SIZE)
        padding = vaddr - aligned
        if phdr.filesz == 0:
            data = b""
            flags |= SEG_BSS
        else:
            data = b"\x00" * padding + elf.raw[phdr.offset:phdr.offset + phdr.filesz]
        segments.append(OutSegment(
            name=f"seg/{index}", flags=flags, vaddr=aligned, data=data,
            mem_size=phdr.memsz + padding, align=PAGE_SIZE))

    ordered = sorted(segments, key=lambda item: item.vaddr)
    for left, right in zip(ordered, ordered[1:]):
        if align_up(left.vaddr + left.mem_size, PAGE_SIZE) > right.vaddr:
            raise BinaryCastError(
                f"{path.name}: PT_LOAD segments at 0x{left.vaddr:x} and "
                f"0x{right.vaddr:x} share a page; the page-granular CuEx "
                "loader cannot map them with distinct permissions")

    _apply_relocations(elf, segments, bias)

    # Symbols: prefer .symtab, fall back to .dynsym.
    if not elf.symbols and elf.dynsymbols:
        for entry in elf.dynsymbols:
            elf._consider_symbol(entry)

    symbols: list[OutSymbol] = []
    symbol_sources: dict[str, tuple[int, int]] = {}
    for name in sorted(elf.symbols):
        candidate = elf.symbols[name]
        found = find_segment_for_address(segments, candidate.value + bias, candidate.size)
        if found is None:
            if candidate.size:
                raise BinaryCastError(
                    f"{path.name}: symbol {name!r} at 0x{candidate.value:x} "
                    "does not fit inside a loadable segment")
            continue
        segment_index, offset = found
        flags = SYM_GLOBAL if candidate.bind == STB_GLOBAL else SYM_WEAK
        if candidate.typ == STT_FUNC:
            flags |= SYM_FUNC
        else:
            flags |= SYM_OBJECT
        symbols.append(OutSymbol(name, flags, segment_index, offset,
                                 candidate.size))
        symbol_sources[name] = (segment_index, offset)
    symbols.sort(key=lambda item: (item.name.encode("utf-8"), item.segment,
                                   item.value))
    symbol_index = {}
    for index, symbol in enumerate(symbols):
        symbol_index.setdefault(symbol.name, index)

    entry_segment, entry_offset = _resolve_entry(
        elf, segments, bias, output_base, options.entry)
    if kind == "cuex" and entry_segment == 0xFFFFFFFF:
        raise BinaryCastError(f"{path.name}: CuEx requires an entry point")

    image = ConversionImage(
        kind=kind,
        arch=options.arch if options.arch is not None else elf.arch,
        sys=options.sys if options.sys is not None else SYS_CU,
        entry_segment=entry_segment,
        entry_offset=entry_offset,
        segments=segments,
        symbols=symbols,
        soname=(elf.soname or Path(path).name) if kind == "cudl" else None,
    )

    if kind in ("cuex", "cudl"):
        for segment in segments:
            if (segment.vaddr < CU_USER_MIN_BASE or
                    segment.vaddr + segment.mem_size > CU_USER_MAX_END):
                hint = ("pass --image-base for ET_DYN input"
                        if elf.e_type == ET_DYN
                        else "relink the ET_EXEC inside the window")
                image.add_warning(
                    "the Beta 1.1 user loader only maps segments in "
                    f"[0x{CU_USER_MIN_BASE:x}, 0x{CU_USER_MAX_END:x}); this "
                    f"image will be rejected until it is placed in that "
                    f"window ({hint})")
                break

    if kind == "cudl":
        for entry in elf.unresolved_imports():
            image.imports.append(OutImport(entry.name, None,
                                           entry.bind == STB_WEAK))
        seen_exports: set[str] = set()
        for entry in elf.resolved_exports():
            if entry.name in seen_exports:
                continue
            index = symbol_index.get(entry.name)
            if index is None:
                continue
            seen_exports.add(entry.name)
            symbol = symbols[index]
            image.exports.append(OutExport(
                name=entry.name, symbol=index,
                kind=1 if entry.typ == STT_FUNC else 2,
                weak=entry.bind == STB_WEAK,
                segment=symbol.segment, value=symbol.value))
        if elf.has_dynamic and not elf.dynsymbols_complete:
            image.add_warning(
                "dynamic symbols could not be fully enumerated (stripped "
                "section headers and no usable hash table)")
        if elf.soname is None:
            image.add_warning(
                "shared object has no DT_SONAME; using the input file name "
                f"{Path(path).name!r} as the soname")
    else:
        if elf.relocs:
            image.add_warning(
                f"{len(elf.relocs)} base-relative relocation(s) were applied "
                "statically; the output is a fixed-base image")

    if elf.has_textrel:
        image.add_warning(
            "input advertises DT_TEXTREL; relocations were applied statically "
            "and the output has no relocation table")

    image.build_id = compute_build_id(image.segments, image.symbols)
    return image


def _apply_relocations(elf: ElfFile, segments: list[OutSegment], bias: int) -> None:
    if not elf.relocs:
        return
    machine = elf.e_machine
    supported = REL_64BIT[machine]
    relative = REL_RELATIVE[machine]
    symbol_types = REL_SYMBOL[machine]
    # Replace the immutable bytes with mutable buffers for patching.
    buffers = [bytearray(segment.data) for segment in segments]
    for reloc in elf.relocs:
        if reloc.rtype == REL_NONE[machine]:
            continue
        if reloc.rtype not in supported:
            raise BinaryCastError(
                f"{elf.path.name}: unsupported relocation "
                f"{_reloc_name(machine, reloc.rtype)} in {reloc.source} at "
                f"0x{reloc.offset:x}; binaryCast only applies 64-bit "
                "base-relative and image-defined absolute relocations")
        if reloc.rtype == relative:
            value = (bias + reloc.addend) & 0xFFFFFFFFFFFFFFFF
        else:
            entry = elf._dyn_symbol_at(reloc.symbol)
            if reloc.symbol == 0:
                if reloc.rtype == 1 or reloc.rtype == 257:  # ABS64
                    if bias != 0 and reloc.addend not in (0,):
                        raise BinaryCastError(
                            f"{elf.path.name}: absolute relocation at "
                            f"0x{reloc.offset:x} cannot be rebased to "
                            f"0x{elf.link_base + bias:x}; omit --image-base")
                    value = reloc.addend & 0xFFFFFFFFFFFFFFFF
                else:
                    raise BinaryCastError(
                        f"{elf.path.name}: {_reloc_name(machine, reloc.rtype)} "
                        f"at 0x{reloc.offset:x} has no symbol")
            else:
                if entry is None:
                    if not elf.dynsymbols_complete:
                        raise BinaryCastError(
                            f"{elf.path.name}: relocation at 0x{reloc.offset:x} "
                            "references dynamic symbol "
                            f"{reloc.symbol}, but the dynamic symbol table "
                            "could not be enumerated")
                    raise BinaryCastError(
                        f"{elf.path.name}: relocation at 0x{reloc.offset:x} "
                        f"references missing symbol index {reloc.symbol}")
                if entry.shndx == SHN_UNDEF:
                    raise BinaryCastError(
                        f"{elf.path.name}: relocation at 0x{reloc.offset:x} "
                        f"references undefined symbol {entry.name!r}; runtime "
                        "binding is not implemented")
                value = (bias + entry.value + reloc.addend) & 0xFFFFFFFFFFFFFFFF
        found = None
        for index, segment in enumerate(segments):
            # Relocation offsets are link-time virtual addresses; output
            # segment addresses carry the rebase delta.
            link_vaddr = segment.vaddr - bias
            if link_vaddr <= reloc.offset:
                offset = reloc.offset - link_vaddr
                if offset + 8 <= len(buffers[index]):
                    found = (index, offset)
                    break
                if offset + 8 <= segment.mem_size:
                    raise BinaryCastError(
                        f"{elf.path.name}: relocation at 0x{reloc.offset:x} "
                        "targets zero-fill (BSS) bytes; this cannot be "
                        "applied statically")
        if found is None:
            raise BinaryCastError(
                f"{elf.path.name}: relocation at 0x{reloc.offset:x} does not "
                "fall inside a file-backed loadable segment")
        index, offset = found
        struct.pack_into("<Q", buffers[index], offset, value)
    for segment, buffer in zip(segments, buffers):
        segment.data = bytes(buffer)


def inspect_relocatable(path: Path) -> dict:
    """Inspect an ELF64 ET_REL object without requiring load segments."""
    path = Path(path)
    raw = path.read_bytes()
    require(len(raw) >= 64 and raw[:4] == ELF_MAGIC,
            f"{path.name}: not an ELF file")
    require(raw[4] == ELFCLASS64 and raw[5] == ELFDATA2LSB,
            f"{path.name}: only little-endian ELF64 is supported")
    (e_type, machine, _version, _entry, _phoff, shoff, _flags, _ehsize,
     _phentsize, _phnum, shentsize, shnum, shstrndx) = struct.unpack_from(
        "<HHIQQQIHHHHHH", raw, 16)
    require(e_type == ET_REL,
            f"{path.name}: not an ELF relocatable object (e_type={e_type})")
    require(machine in (EM_X86_64, EM_AARCH64),
            f"{path.name}: unsupported ELF machine {machine}")
    arch = ARCH_X86_64 if machine == EM_X86_64 else ARCH_AARCH64
    require(shentsize == 64 and shoff and shoff + shnum * 64 <= len(raw),
            f"{path.name}: section-header table is out of bounds")
    descriptors = [struct.unpack_from("<IIQQQQIIQQ", raw, shoff + i * 64)
                   for i in range(shnum)]
    if shstrndx == SHN_XINDEX:
        shstrndx = descriptors[0][6]
    if 0 < shstrndx < shnum:
        shstr_off, shstr_size = descriptors[shstrndx][4], descriptors[shstrndx][5]
        shstr = raw[shstr_off:shstr_off + shstr_size]
    else:
        shstr = b""
    sections = 0
    symbols = 0
    relocations = 0
    for name_off, sh_type, _flags, _addr, offset, size, link, _info, \
            _addralign, entsize in descriptors:
        sections += 1
        if sh_type == SHT_SYMTAB:
            entry_size = entsize or 24
            if (entry_size and size % entry_size == 0 and link < shnum and
                    offset + size <= len(raw)):
                strtab_off, strtab_size = (descriptors[link][4],
                                           descriptors[link][5])
                if strtab_off + strtab_size > len(raw):
                    continue
                strtab = raw[strtab_off:strtab_off + strtab_size]
                for index in range(size // entry_size):
                    name_index, info, _other, shndx, _value, _sym_size = \
                        struct.unpack_from("<IBBHQQ", raw,
                                           offset + index * entry_size)
                    name = read_cstr(strtab, name_index, "symbol name") \
                        if strtab else ""
                    if (name and shndx != SHN_UNDEF and
                            (info >> 4) in (STB_GLOBAL, STB_WEAK)):
                        symbols += 1
        elif sh_type in (SHT_RELA, SHT_REL):
            entry_size = entsize or (24 if sh_type == SHT_RELA else 16)
            if entry_size:
                relocations += size // entry_size
    return {
        "format": "elf64-et-rel",
        "type": "rel",
        "machine": machine,
        "arch": arch,
        "sys": SYS_CU,
        "entry": 0,
        "image_base": 0,
        "sections": max(0, sections - 1),
        "segments": 0,
        "symbols": symbols,
        "imports": 0,
        "exports": 0,
        "relocations": relocations,
    }


def inspect(path: Path) -> dict:
    elf = ElfFile(path)
    return elf.inspect()
