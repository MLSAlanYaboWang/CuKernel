"""PE32+ executable/DLL parsing and static CuEx/CuDL conversion.

Only PE32+ images for x86-64 (machine 0x8664) and ARM64 (0xAA64) are
converted.  PE32 (32-bit) images, managed .NET images, TLS, forwarded
exports, and non-``DIR64`` base relocations are rejected.

Imports are recorded in the output metadata and every IAT slot is described
by an ABS64 relocation against an undefined symbol, so the Beta 1.2 loader
binds converted PE images against loaded CuDL exports.  The IAT bytes are
still copied unchanged on disk.
"""

from __future__ import annotations

import struct
from dataclasses import dataclass
from pathlib import Path

from .common import (
    ARCH_AARCH64,
    ARCH_X86_64,
    BinaryCastError,
    ConversionImage,
    ConvertOptions,
    OutExport,
    OutImport,
    OutReloc,
    OutSegment,
    OutSymbol,
    CU_USER_MAX_END,
    CU_USER_MIN_BASE,
    PAGE_SIZE,
    SEG_BSS,
    SEG_EXEC,
    SEG_READ,
    SEG_WRITE,
    SYS_NT,
    SYM_FUNC,
    SYM_GLOBAL,
    SYM_OBJECT,
    USER_ADDRESS_LIMIT,
    align_up,
    arch_name,
    compute_build_id,
    find_segment_for_address,
    is_power_of_two,
    parse_int,
    read_cstr,
    require,
)

PE_SIGNATURE = b"PE\x00\x00"
DOS_SIGNATURE = b"MZ"

MACHINE_X86_64 = 0x8664
MACHINE_ARM64 = 0xAA64

PE32_MAGIC = 0x10B
PE32PLUS_MAGIC = 0x20B

IMAGE_FILE_DLL = 0x2000
IMAGE_FILE_EXECUTABLE_IMAGE = 0x0002

IMAGE_SCN_CNT_CODE = 0x00000020
IMAGE_SCN_MEM_WRITE = 0x80000000
IMAGE_SCN_MEM_EXECUTE = 0x20000000
IMAGE_SCN_MEM_READ = 0x40000000

IMAGE_DIRECTORY_ENTRY_EXPORT = 0
IMAGE_DIRECTORY_ENTRY_IMPORT = 1
IMAGE_DIRECTORY_ENTRY_BASERELOC = 5
IMAGE_DIRECTORY_ENTRY_TLS = 9
IMAGE_DIRECTORY_ENTRY_LOAD_CONFIG = 10
IMAGE_DIRECTORY_ENTRY_BOUND_IMPORT = 11
IMAGE_DIRECTORY_ENTRY_DELAY_IMPORT = 13
IMAGE_DIRECTORY_ENTRY_COM_DESCRIPTOR = 14

IMAGE_REL_BASED_ABSOLUTE = 0
IMAGE_REL_BASED_DIR64 = 10

# CuReloc type used to bind an IAT slot to an undefined import symbol.
REL_ABS64 = 1

RELO_NAMES = {
    0: "ABSOLUTE",
    1: "HIGH",
    2: "LOW",
    3: "HIGHLOW",
    4: "HIGHADJ",
    5: "MIPS_JMPADDR/ARM_MOV32",
    7: "ARM_MOV32",
    9: "MIPS_JMPADDR16",
    10: "DIR64",
    11: "HIGH3ADJ",
}


@dataclass
class PeSection:
    index: int
    name: str
    virtual_size: int
    virtual_address: int
    raw_size: int
    raw_ptr: int
    characteristics: int

    @property
    def span(self) -> int:
        return max(self.virtual_size, self.raw_size)


@dataclass
class PeExport:
    name: str
    rva: int
    ordinal: int
    forwarded: bool = False


class PeFile:
    """A validated PE32+ image."""

    def __init__(self, path: Path, *, validate: bool = True):
        self.path = Path(path)
        self.raw = self.path.read_bytes()
        self.sections: list[PeSection] = []
        self._parse_headers()
        self._parse_sections()
        if validate:
            self._validate_directories()

    # -- headers --------------------------------------------------------

    def _parse_headers(self) -> None:
        raw = self.raw
        require(len(raw) >= 0x40, f"{self.path.name}: file is smaller than a DOS header")
        require(raw[:2] == DOS_SIGNATURE, f"{self.path.name}: not a PE file (no MZ)")
        e_lfanew = struct.unpack_from("<I", raw, 0x3C)[0]
        require(e_lfanew + 24 <= len(raw),
                f"{self.path.name}: e_lfanew 0x{e_lfanew:x} is out of bounds")
        require(raw[e_lfanew:e_lfanew + 4] == PE_SIGNATURE,
                f"{self.path.name}: missing PE signature")
        coff = e_lfanew + 4
        (self.machine, self.section_count, self.timestamp,
         self.symbol_table, self.symbol_count, self.optional_size,
         self.characteristics) = struct.unpack_from("<HHIIIHH", raw, coff)
        require(self.machine in (MACHINE_X86_64, MACHINE_ARM64),
                f"{self.path.name}: unsupported PE machine 0x{self.machine:04x}; "
                "only x86-64 (0x8664) and ARM64 (0xaa64) are supported")
        self.arch = ARCH_X86_64 if self.machine == MACHINE_X86_64 else ARCH_AARCH64
        self.is_dll = bool(self.characteristics & IMAGE_FILE_DLL)

        self.opt = coff + 20
        require(self.optional_size >= 112 and self.opt + self.optional_size <= len(raw),
                f"{self.path.name}: optional header is truncated")
        magic = struct.unpack_from("<H", raw, self.opt)[0]
        if magic == PE32_MAGIC:
            raise BinaryCastError(
                f"{self.path.name}: PE32 (32-bit) images are not supported; "
                "binaryCast converts PE32+ only")
        require(magic == PE32PLUS_MAGIC,
                f"{self.path.name}: unsupported optional-header magic "
                f"0x{magic:04x}")
        self.entry_rva = struct.unpack_from("<I", raw, self.opt + 16)[0]
        self.image_base = struct.unpack_from("<Q", raw, self.opt + 24)[0]
        self.section_alignment = struct.unpack_from("<I", raw, self.opt + 32)[0]
        self.file_alignment = struct.unpack_from("<I", raw, self.opt + 36)[0]
        self.size_of_image = struct.unpack_from("<I", raw, self.opt + 56)[0]
        self.size_of_headers = struct.unpack_from("<I", raw, self.opt + 60)[0]
        self.subsystem = struct.unpack_from("<H", raw, self.opt + 68)[0]
        self.dll_characteristics = struct.unpack_from("<H", raw, self.opt + 70)[0]
        self.directory_count = struct.unpack_from("<I", raw, self.opt + 108)[0]
        self.directories: list[tuple[int, int]] = []
        directory_base = self.opt + 112
        available = min(self.directory_count, 16)
        for index in range(available):
            require(directory_base + index * 8 + 8 <= self.opt + self.optional_size,
                    f"{self.path.name}: data directory {index} is truncated")
            rva, size = struct.unpack_from("<II", raw, directory_base + index * 8)
            self.directories.append((rva, size))
        while len(self.directories) < 16:
            self.directories.append((0, 0))

        require(self.section_alignment > 0,
                f"{self.path.name}: SectionAlignment is zero")
        if self.image_base == 0:
            raise BinaryCastError(f"{self.path.name}: PE ImageBase is zero")
        if self.image_base + self.size_of_image > USER_ADDRESS_LIMIT:
            raise BinaryCastError(
                f"{self.path.name}: image at 0x{self.image_base:x} lies outside "
                "the user canonical address range")

    def _parse_sections(self) -> None:
        raw = self.raw
        table = self.opt + self.optional_size
        require(table + self.section_count * 40 <= len(raw),
                f"{self.path.name}: section table is out of bounds")
        require(self.section_count > 0, f"{self.path.name}: PE has no sections")
        for index in range(self.section_count):
            offset = table + index * 40
            raw_name, virtual_size, virtual_address, raw_size, raw_ptr, _rel, \
                _line, _nrel, _nline, characteristics = struct.unpack_from(
                    "<8sIIIIIIHHI", raw, offset)
            name = raw_name.split(b"\x00", 1)[0].decode("ascii", "replace")
            if raw_size:
                require(raw_ptr != 0,
                        f"{self.path.name}: section {name!r} has raw size "
                        f"{raw_size} but no raw pointer")
                require(raw_ptr + raw_size <= len(raw),
                        f"{self.path.name}: section {name!r} raw data extends "
                        "past end of file")
            self.sections.append(PeSection(
                index=index, name=name or f"section{index}",
                virtual_size=virtual_size, virtual_address=virtual_address,
                raw_size=raw_size, raw_ptr=raw_ptr,
                characteristics=characteristics))

        ordered = sorted(self.sections,
                         key=lambda item: item.virtual_address)
        for left, right in zip(ordered, ordered[1:]):
            if left.virtual_address + left.span > right.virtual_address:
                raise BinaryCastError(
                    f"{self.path.name}: sections {left.name!r} and "
                    f"{right.name!r} overlap in virtual address space")

    def _validate_directories(self) -> None:
        if self._directory(IMAGE_DIRECTORY_ENTRY_TLS)[0]:
            raise BinaryCastError(
                f"{self.path.name}: PE TLS directory is present; "
                "thread-local storage is not supported")
        if self._directory(IMAGE_DIRECTORY_ENTRY_COM_DESCRIPTOR)[0]:
            raise BinaryCastError(
                f"{self.path.name}: managed .NET (CLR) images are not supported")

    # -- helpers --------------------------------------------------------

    def _directory(self, index: int) -> tuple[int, int]:
        if index < len(self.directories):
            return self.directories[index]
        return 0, 0

    def rva_to_offset(self, rva: int, width: int = 1) -> int | None:
        if rva < self.size_of_headers and rva + width <= len(self.raw):
            return rva
        for section in self.sections:
            if section.virtual_address <= rva < section.virtual_address + section.span:
                delta = rva - section.virtual_address
                if delta + width <= section.raw_size:
                    return section.raw_ptr + delta
                return None
        return None

    def _read_rva(self, rva: int, width: int) -> bytes | None:
        offset = self.rva_to_offset(rva, width)
        if offset is None:
            return None
        return self.raw[offset:offset + width]

    def _read_string_rva(self, rva: int) -> str:
        offset = self.rva_to_offset(rva)
        if offset is None:
            raise BinaryCastError(
                f"{self.path.name}: string RVA 0x{rva:x} is out of bounds")
        end = self.raw.find(b"\x00", offset)
        if end < 0:
            raise BinaryCastError(
                f"{self.path.name}: string RVA 0x{rva:x} is not NUL-terminated")
        try:
            return self.raw[offset:end].decode("utf-8")
        except UnicodeDecodeError:
            return self.raw[offset:end].decode("latin-1")

    def _read_thunks(self, rva: int) -> list[tuple[str, bool, int]]:
        """Return ``[(name-or-ordinal, is_ordinal, slot_rva)]``."""
        result: list[tuple[str, bool, int]] = []
        offset = self.rva_to_offset(rva)
        if offset is None:
            return result
        for index in range(65536):
            if offset + 8 * (index + 1) > len(self.raw):
                break
            value = struct.unpack_from("<Q", self.raw, offset + index * 8)[0]
            if value == 0:
                break
            slot_rva = rva + index * 8
            if value & 0x8000000000000000:
                result.append((f"#{value & 0xFFFF}", True, slot_rva))
            else:
                hint_name_rva = value & 0x7FFFFFFF
                string = self._read_string_rva(hint_name_rva + 2)
                result.append((string, False, slot_rva))
        return result

    # -- directories ----------------------------------------------------

    def module_name(self) -> str | None:
        """Return the export directory's module name, when present."""
        rva, _size = self._directory(IMAGE_DIRECTORY_ENTRY_EXPORT)
        if rva == 0:
            return None
        offset = self.rva_to_offset(rva, 40)
        if offset is None:
            return None
        name_rva = struct.unpack_from("<I", self.raw, offset + 12)[0]
        if name_rva == 0:
            return None
        try:
            return self._read_string_rva(name_rva)
        except BinaryCastError:
            return None

    def exports(self) -> list[PeExport]:
        rva, size = self._directory(IMAGE_DIRECTORY_ENTRY_EXPORT)
        if rva == 0:
            return []
        offset = self.rva_to_offset(rva, 40)
        if offset is None:
            raise BinaryCastError(
                f"{self.path.name}: export directory is out of bounds")
        (characteristics, _timestamp, _major, _minor, name_rva, base,
         function_count, name_count, functions_rva, names_rva,
         ordinals_rva) = struct.unpack_from("<IIHHIIIIIII", self.raw, offset)
        if name_count == 0 and function_count == 0:
            return []
        functions = self._read_rva(functions_rva, function_count * 4)
        names = self._read_rva(names_rva, name_count * 4)
        ordinals = self._read_rva(ordinals_rva, name_count * 2)
        if functions is None or names is None or ordinals is None:
            raise BinaryCastError(
                f"{self.path.name}: export tables are out of bounds")
        result: list[PeExport] = []
        for index in range(name_count):
            name_ptr = struct.unpack_from("<I", names, index * 4)[0]
            ordinal_index = struct.unpack_from("<H", ordinals, index * 2)[0]
            if ordinal_index >= function_count:
                raise BinaryCastError(
                    f"{self.path.name}: export ordinal index {ordinal_index} "
                    "is out of bounds")
            function_rva = struct.unpack_from(
                "<I", functions, ordinal_index * 4)[0]
            name = self._read_string_rva(name_ptr)
            forwarded = rva <= function_rva < rva + size
            result.append(PeExport(name=name, rva=function_rva,
                                   ordinal=base + ordinal_index,
                                   forwarded=forwarded))
        return result

    def imports(self, directory_index: int = IMAGE_DIRECTORY_ENTRY_IMPORT
                ) -> list[tuple[str, str, bool, int]]:
        """Return ``(dll, symbol, is_ordinal, slot_rva)`` tuples."""
        rva, size = self._directory(directory_index)
        if rva == 0:
            return []
        if directory_index == IMAGE_DIRECTORY_ENTRY_DELAY_IMPORT:
            return self._delay_imports(rva, size)
        offset = self.rva_to_offset(rva)
        if offset is None:
            raise BinaryCastError(
                f"{self.path.name}: import directory is out of bounds")
        result: list[tuple[str, str, bool, int]] = []
        for index in range(65536):
            if offset + 20 * (index + 1) > len(self.raw):
                break
            (original_first_thunk, _timestamp, _forwarder, name_rva,
             first_thunk) = struct.unpack_from("<IIIII", self.raw,
                                               offset + index * 20)
            if original_first_thunk == 0 and name_rva == 0 and first_thunk == 0:
                break
            if name_rva == 0:
                continue
            dll = self._read_string_rva(name_rva)
            thunk_rva = original_first_thunk or first_thunk
            for symbol, is_ordinal, slot_rva in self._read_thunks(thunk_rva):
                result.append((dll, symbol, is_ordinal, slot_rva))
        return result

    def _delay_imports(self, rva: int, size: int
                       ) -> list[tuple[str, str, bool, int]]:
        offset = self.rva_to_offset(rva)
        if offset is None:
            raise BinaryCastError(
                f"{self.path.name}: delay-import directory is out of bounds")
        result: list[tuple[str, str, bool, int]] = []
        for index in range(65536):
            if offset + 32 * (index + 1) > len(self.raw):
                break
            (attributes, name_ptr, _handle, _iat, int_ptr, _bound, _unload,
             _timestamp) = struct.unpack_from("<IIIIIIII", self.raw,
                                              offset + index * 32)
            if name_ptr == 0:
                break
            rva_based = bool(attributes & 1)
            name_rva = name_ptr if rva_based else name_ptr - self.image_base
            dll = self._read_string_rva(name_rva)
            thunk_rva = int_ptr if rva_based else int_ptr - self.image_base
            for symbol, is_ordinal, slot_rva in self._read_thunks(thunk_rva):
                if not rva_based:
                    slot_rva += self.image_base
                result.append((dll, symbol, is_ordinal, slot_rva))
        return result

    def base_relocations(self) -> list[tuple[int, int, int]]:
        """Return ``(page_rva, type, offset_in_page)`` entries."""
        rva, size = self._directory(IMAGE_DIRECTORY_ENTRY_BASERELOC)
        if rva == 0:
            return []
        offset = self.rva_to_offset(rva, size)
        if offset is None:
            raise BinaryCastError(
                f"{self.path.name}: base-relocation directory is out of bounds")
        end = offset + size
        result: list[tuple[int, int, int]] = []
        cursor = offset
        while cursor + 8 <= end:
            page_rva, block_size = struct.unpack_from("<II", self.raw, cursor)
            if block_size == 0:
                break
            if block_size < 8 or cursor + block_size > end:
                raise BinaryCastError(
                    f"{self.path.name}: malformed base-relocation block at "
                    f"0x{cursor:x}")
            entry_count = (block_size - 8) // 2
            for index in range(entry_count):
                entry = struct.unpack_from(
                    "<H", self.raw, cursor + 8 + index * 2)[0]
                rtype = entry >> 12
                page_offset = entry & 0x0FFF
                result.append((page_rva, rtype, page_offset))
            cursor += block_size
        return result

    def inspect(self) -> dict:
        exports = self.exports()
        imports = self.imports()
        delay = self.imports(IMAGE_DIRECTORY_ENTRY_DELAY_IMPORT)
        relocs = self.base_relocations()
        loaded = [section for section in self.sections
                  if section.characteristics & (IMAGE_SCN_MEM_READ |
                                                IMAGE_SCN_MEM_WRITE |
                                                IMAGE_SCN_MEM_EXECUTE)]
        return {
            "format": "pe32+",
            "kind": "cudl" if self.is_dll else "cuex",
            "machine": self.machine,
            "arch": self.arch,
            "sys": SYS_NT,
            "entry": self.image_base + self.entry_rva if self.entry_rva else 0,
            "image_base": self.image_base,
            "sections": len(self.sections),
            "segments": len(loaded),
            "imports": len(imports) + len(delay),
            "exports": len(exports),
            "relocations": sum(1 for _page, kind, _off in relocs
                               if kind != IMAGE_REL_BASED_ABSOLUTE),
            "import_libraries": sorted({dll for dll, _s, _o, _a
                                        in imports + delay}),
        }


# ---------------------------------------------------------------------------
# Conversion
# ---------------------------------------------------------------------------


def _segment_align(pe: PeFile, vaddr: int) -> int:
    align = pe.section_alignment
    if not is_power_of_two(align):
        align = 16
    align = min(max(align, 16), PAGE_SIZE)
    if vaddr % align != 0:
        if vaddr % 16 == 0:
            align = 16
        else:
            raise BinaryCastError(
                f"{pe.path.name}: section virtual address 0x{vaddr:x} is not "
                "16-byte aligned")
    return align


def convert(path: Path, options: ConvertOptions) -> ConversionImage:
    pe = PeFile(path)
    options.path = Path(path)
    kind = "cudl" if pe.is_dll else "cuex"
    if options.kind is not None and options.kind != kind:
        raise BinaryCastError(
            f"{path.name}: a PE {'DLL' if pe.is_dll else 'executable'} "
            f"converts to a {kind.upper()}, not {options.kind.upper()}")
    if options.arch is not None and options.arch != pe.arch:
        raise BinaryCastError(
            f"{path.name}: input is {arch_name(pe.arch)} but --arch selects "
            f"{arch_name(options.arch)}")

    output_base = options.image_base if options.image_base is not None else pe.image_base
    require(output_base > 0, f"{path.name}: image base must be non-zero")
    require(output_base % PAGE_SIZE == 0,
            f"{path.name}: image base 0x{output_base:x} is not page-aligned")
    require(pe.image_base % PAGE_SIZE == 0,
            f"{path.name}: PE ImageBase 0x{pe.image_base:x} is not page-aligned")
    delta = output_base - pe.image_base
    if output_base + pe.size_of_image > USER_ADDRESS_LIMIT:
        raise BinaryCastError(
            f"{path.name}: image at 0x{output_base:x} exceeds the user "
            "canonical address range")

    # Validate and collect base relocations before mutating any bytes.
    relocations = pe.base_relocations()
    for page_rva, rtype, offset in relocations:
        if rtype == IMAGE_REL_BASED_ABSOLUTE:
            continue
        if rtype != IMAGE_REL_BASED_DIR64:
            raise BinaryCastError(
                f"{path.name}: unsupported PE base relocation "
                f"{RELO_NAMES.get(rtype, hex(rtype))} at RVA "
                f"0x{page_rva + offset:x}; only DIR64 and ABSOLUTE are "
                "implemented")
    if delta != 0 and not relocations:
        raise BinaryCastError(
            f"{path.name}: the image has no base-relocation directory, so it "
            f"cannot be rebased from 0x{pe.image_base:x} to "
            f"0x{output_base:x}; omit --image-base to keep the preferred base")
    if delta != 0 and pe._directory(IMAGE_DIRECTORY_ENTRY_BOUND_IMPORT)[0]:
        raise BinaryCastError(
            f"{path.name}: the PE carries bound imports; rebasing would leave "
            "stale absolute addresses in the IAT, which binaryCast does not "
            "rewrite. Omit --image-base")
    if delta != 0 and pe._directory(IMAGE_DIRECTORY_ENTRY_DELAY_IMPORT)[0]:
        raise BinaryCastError(
            f"{path.name}: the PE carries delay-load imports; their descriptor "
            "addresses are not rewritten by binaryCast, so the image cannot "
            "be rebased. Omit --image-base")

    segments: list[OutSegment] = []
    section_segment: dict[int, int] = {}
    for section in pe.sections:
        flags = 0
        if section.characteristics & IMAGE_SCN_MEM_READ:
            flags |= SEG_READ
        if section.characteristics & IMAGE_SCN_MEM_WRITE:
            flags |= SEG_WRITE
        if section.characteristics & IMAGE_SCN_MEM_EXECUTE:
            flags |= SEG_EXEC
        if flags == 0:
            flags = SEG_READ
        if (flags & SEG_WRITE) and (flags & SEG_EXEC):
            raise BinaryCastError(
                f"{path.name}: PE section {section.name!r} is both writable "
                "and executable (W+X); the Cu formats forbid this")
        vaddr = output_base + section.virtual_address
        if vaddr % PAGE_SIZE != 0:
            raise BinaryCastError(
                f"{path.name}: PE section {section.name!r} starts at "
                f"0x{vaddr:x}, which is not page-aligned; the CuEx/CuDL "
                "loader maps page-granular segments")
        if vaddr + section.span > USER_ADDRESS_LIMIT:
            raise BinaryCastError(
                f"{path.name}: section {section.name!r} lies outside the user "
                "canonical address range")
        file_size = section.raw_size
        if file_size == 0:
            mem_size = section.virtual_size
        else:
            mem_size = max(section.virtual_size, file_size)
        if mem_size == 0:
            continue
        if file_size and file_size > mem_size:
            raise BinaryCastError(
                f"{path.name}: section {section.name!r} raw size exceeds its "
                "memory size")
        data = (pe.raw[section.raw_ptr:section.raw_ptr + file_size]
                if file_size else b"")
        align = _segment_align(pe, vaddr)
        if file_size == 0:
            flags |= SEG_BSS
        section_segment[section.index] = len(segments)
        segments.append(OutSegment(
            name=f"seg/{len(segments)}", flags=flags, vaddr=vaddr,
            data=data, mem_size=mem_size, align=align))

    require(segments, f"{path.name}: no loadable PE sections")
    ordered = sorted(segments, key=lambda item: item.vaddr)
    for left, right in zip(ordered, ordered[1:]):
        if align_up(left.vaddr + left.mem_size, PAGE_SIZE) > right.vaddr:
            raise BinaryCastError(
                f"{path.name}: PE sections at 0x{left.vaddr:x} and "
                f"0x{right.vaddr:x} share a page; the page-granular "
                "CuEx/CuDL loader cannot map them with distinct permissions")

    if delta != 0:
        buffers = [bytearray(segment.data) for segment in segments]
        for page_rva, rtype, offset in relocations:
            if rtype == IMAGE_REL_BASED_ABSOLUTE:
                continue
            target_rva = page_rva + offset
            section = next(
                (item for item in pe.sections
                 if item.virtual_address <= target_rva
                 < item.virtual_address + item.span), None)
            if section is None:
                raise BinaryCastError(
                    f"{path.name}: base relocation RVA 0x{target_rva:x} is "
                    "outside every section")
            segment_index = section_segment.get(section.index)
            if segment_index is None:
                raise BinaryCastError(
                    f"{path.name}: base relocation RVA 0x{target_rva:x} "
                    "targets a section that was not mapped")
            within = target_rva - section.virtual_address
            buffer = buffers[segment_index]
            if within + 8 > len(buffer):
                raise BinaryCastError(
                    f"{path.name}: base relocation RVA 0x{target_rva:x} "
                    "targets zero-fill (BSS) bytes; this cannot be applied "
                    "statically")
            value = struct.unpack_from("<Q", buffer, within)[0]
            struct.pack_into("<Q", buffer, within,
                             (value + delta) & 0xFFFFFFFFFFFFFFFF)
        for segment, buffer in zip(segments, buffers):
            segment.data = bytes(buffer)

    # Entry point.
    entry_segment = 0xFFFFFFFF
    entry_offset = 0
    if pe.entry_rva:
        entry_va = output_base + pe.entry_rva
        found = find_segment_for_address(segments, entry_va)
        if found is None:
            raise BinaryCastError(
                f"{path.name}: entry RVA 0x{pe.entry_rva:x} is not inside a "
                "loadable section")
        entry_segment, entry_offset = found
        segment = segments[entry_segment]
        if entry_offset >= segment.mem_size:
            raise BinaryCastError(
                f"{path.name}: entry RVA lies at or beyond the end of its "
                "section")
        if not (segment.flags & SEG_EXEC):
            raise BinaryCastError(
                f"{path.name}: entry RVA 0x{pe.entry_rva:x} is not in an "
                "executable section")
    elif kind == "cuex":
        raise BinaryCastError(
            f"{path.name}: PE executable has no entry point")

    # Exports become symbols so both CuEx and CuDL metadata can reference them.
    symbols: list[OutSymbol] = []
    symbol_index: dict[str, int] = {}
    exports: list[OutExport] = []
    forwarded = 0
    ordinal_only = 0
    seen_exports: set[str] = set()
    for export in pe.exports():
        if export.forwarded:
            forwarded += 1
            continue
        if not export.name:
            ordinal_only += 1
            continue
        if export.name in seen_exports:
            continue
        target = output_base + export.rva
        found = find_segment_for_address(segments, target)
        if found is None:
            raise BinaryCastError(
                f"{path.name}: export {export.name!r} RVA 0x{export.rva:x} is "
                "outside every loadable section")
        segment_index, offset = found
        segment = segments[segment_index]
        if offset >= segment.mem_size:
            raise BinaryCastError(
                f"{path.name}: export {export.name!r} lies at the end of its "
                "section")
        flags = SYM_GLOBAL
        flags |= SYM_FUNC if (segment.flags & SEG_EXEC) else SYM_OBJECT
        index = len(symbols)
        symbols.append(OutSymbol(export.name, flags, segment_index, offset, 0))
        symbol_index[export.name] = index
        seen_exports.add(export.name)
        exports.append(OutExport(
            name=export.name, symbol=index,
            kind=1 if (segment.flags & SEG_EXEC) else 2,
            weak=False, segment=segment_index, value=offset))
    if forwarded:
        raise BinaryCastError(
            f"{path.name}: {forwarded} forwarded PE export(s) depend on "
            "another DLL and cannot be represented statically")
    if ordinal_only:
        # Ordinal-only exports are skipped; they have no portable name.
        pass

    symbols.sort(key=lambda item: (item.name.encode("utf-8"), item.segment,
                                   item.value))
    symbol_index = {}
    for index, symbol in enumerate(symbols):
        symbol_index.setdefault(symbol.name, index)
    for export in exports:
        if export.symbol >= len(symbols) or \
                symbols[export.symbol].name != export.name:
            export.symbol = symbol_index[export.name]
        symbol = symbols[export.symbol]
        export.segment = symbol.segment
        export.value = symbol.value
        export.kind = 1 if (segments[symbol.segment].flags & SEG_EXEC) else 2

    # ``--entry`` may name an export or an address/RVA.
    if options.entry:
        if options.entry in symbol_index:
            symbol = symbols[symbol_index[options.entry]]
            found = (symbol.segment, symbol.value)
        else:
            value = parse_int(options.entry, "--entry")
            candidates = [value, output_base + value]
            found = None
            for candidate in candidates:
                found = find_segment_for_address(segments, candidate)
                if found is not None:
                    break
            if found is None:
                raise BinaryCastError(
                    f"{path.name}: --entry {options.entry!r} does not name an "
                    "export or fall inside a loadable section")
        entry_segment, entry_offset = found
        segment = segments[entry_segment]
        if entry_offset >= segment.mem_size or \
                not (segment.flags & SEG_EXEC):
            raise BinaryCastError(
                f"{path.name}: --entry {options.entry!r} is not in an "
                "executable section")

    image = ConversionImage(
        kind=kind,
        arch=options.arch if options.arch is not None else pe.arch,
        sys=options.sys if options.sys is not None else SYS_NT,
        entry_segment=entry_segment,
        entry_offset=entry_offset,
        segments=segments,
        symbols=symbols,
        exports=exports,
        soname=(pe.module_name() or Path(path).name) if kind == "cudl" else None,
    )
    for segment in segments:
        if (segment.vaddr < CU_USER_MIN_BASE or
                segment.vaddr + segment.mem_size > CU_USER_MAX_END):
            image.add_warning(
                "the Beta 1.1 user loader only maps segments in "
                f"[0x{CU_USER_MIN_BASE:x}, 0x{CU_USER_MAX_END:x}); this image "
                "will be rejected until it is rebased with --image-base")
            break

    imports = pe.imports()
    delay_imports = pe.imports(IMAGE_DIRECTORY_ENTRY_DELAY_IMPORT)

    def bind_import(dll: str, symbol: str, ordinal: bool, slot_rva: int) -> None:
        image.imports.append(OutImport(symbol, dll))
        index = symbol_index.get(symbol)
        if index is None:
            index = len(symbols)
            symbols.append(OutSymbol(symbol, SYM_GLOBAL, 0xFFFFFFFF, 0, 0))
            symbol_index[symbol] = index
        target = output_base + slot_rva
        found = find_segment_for_address(segments, target, 8)
        if found is None:
            image.add_warning(
                f"import {symbol!r} IAT slot 0x{target:x} is outside every "
                "mapped segment; the import is recorded but cannot be bound")
            return
        segment_index, offset = found
        image.relocs.append(OutReloc(
            rtype=REL_ABS64, segment=segment_index, offset=offset,
            addend=0, symbol=index))

    for dll, symbol, ordinal, slot_rva in imports:
        if ordinal:
            image.add_warning(
                f"ordinal import {symbol!r} from {dll!r} has no portable "
                "symbol name; it is recorded but not bound")
            image.imports.append(OutImport(symbol, dll))
            continue
        bind_import(dll, symbol, ordinal, slot_rva)
    for dll, symbol, ordinal, slot_rva in delay_imports:
        if ordinal:
            image.imports.append(OutImport(symbol, dll))
            continue
        bind_import(dll, symbol, ordinal, slot_rva)
    image.imports.sort(key=lambda item: (item.name.encode("utf-8"),
                                         (item.library or "").encode("utf-8")))
    image.dependencies = sorted({
        dll for dll, _symbol, _ordinal, _slot in imports + delay_imports
    })
    if imports:
        image.add_warning(
            f"{len(imports)} PE import(s) are bound through IAT relocations")
    if delay_imports:
        image.add_warning(
            f"{len(delay_imports)} delay-loaded import(s) are bound through "
            "IAT relocations")
    if kind == "cuex" and (imports or delay_imports):
        image.add_warning(
            "imports are bound through IAT relocations; the target system "
            "must provide the referenced CuDL libraries")
    if kind == "cuex" and exports:
        image.add_warning(
            "the Beta 1.1 CuEx loader rejects non-zero export counts; exports "
            "are recorded for tooling only")
    if forwarded:
        image.add_warning(f"{forwarded} forwarded export(s) were rejected")
    if ordinal_only:
        image.add_warning(
            f"{ordinal_only} ordinal-only export(s) were skipped because "
            "they have no portable name")
    if pe._directory(IMAGE_DIRECTORY_ENTRY_BOUND_IMPORT)[0]:
        image.add_warning(
            "the input carries bound-import metadata; it is not rewritten")
    if pe._directory(IMAGE_DIRECTORY_ENTRY_LOAD_CONFIG)[0]:
        image.add_warning(
            "the input has a load-config directory (security cookie/SEH); "
            "binaryCast does not initialise it")

    image.symbols = symbols
    image.build_id = compute_build_id(image.segments, image.symbols)
    return image


def inspect(path: Path) -> dict:
    pe = PeFile(path, validate=False)
    return pe.inspect()
