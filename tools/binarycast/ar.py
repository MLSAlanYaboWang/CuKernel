"""System V / GNU / MSVC ``ar`` archive parsing and CuSL conversion.

CuSL is a static archive.  Its object members are copied byte-for-byte under
``object/``; each ELF64 ``ET_REL`` member is scanned for global symbols, and
the result also carries the CuPack ``object/object.tab`` and ``symbol.tab``
member views described by ``docs/formats/SPEC.md``.

COFF members from MSVC ``.lib`` archives are repackaged unchanged.  They are
*not* translated to ELF64, and binaryCast says so in a warning: a CuSL
consumer that requires ELF64 ``ET_REL`` members will reject them.
"""

from __future__ import annotations

import tempfile
from dataclasses import dataclass, field
from pathlib import Path

from .common import (
    ARCH_AARCH64,
    ARCH_ANY,
    ARCH_X86_64,
    BinaryCastError,
    ConversionImage,
    ConvertOptions,
    OBJ_HAS_CODE,
    OBJ_HAS_DATA,
    OBJ_HAS_RELOC,
    OBJ_HAS_TLS,
    OutObject,
    OutSymbol,
    SYS_CU,
    SYM_FUNC,
    SYM_GLOBAL,
    SYM_OBJECT,
    SYM_WEAK,
    arch_name,
    compute_build_id,
    culinker,
    is_power_of_two,
    require,
)

AR_MAGIC = b"!<arch>\n"

# ELF constants (kept local so this module does not depend on culinker internals).
ELF_MAGIC = b"\x7fELF"
ET_REL = 1
EM_X86_64 = 62
EM_AARCH64 = 183
SHT_RELA = 4
SHT_REL = 9
SHF_ALLOC = 0x2
SHF_EXECINSTR = 0x4
SHF_TLS = 0x400
SHN_UNDEF = 0
SHN_ABS = 0xFFF1
SHN_COMMON = 0xFFF2
STB_GLOBAL = 1
STB_WEAK = 2
STT_NOTYPE = 0
STT_OBJECT = 1
STT_FUNC = 2
STT_TLS = 6

COFF_MACHINES = {
    0x8664: ARCH_X86_64,
    0xAA64: ARCH_AARCH64,
}


@dataclass
class ArMember:
    index: int
    raw_name: str
    name: str
    data: bytes
    header_offset: int


def _long_name(table: bytes, offset: int) -> str:
    if offset < 0 or offset >= len(table):
        raise BinaryCastError(f"ar long-name offset {offset} is out of bounds")
    # GNU stores ``name/\n``; MSVC stores NUL-terminated ``name\0``.
    end = len(table)
    for terminator in (b"\x00", b"\n"):
        index = table.find(terminator, offset)
        if index >= 0:
            end = min(end, index)
    raw = table[offset:end]
    if raw.endswith(b"/"):
        raw = raw[:-1]
    return raw.decode("utf-8", "replace")


def _decode_name(raw: bytes) -> str:
    return raw.decode("utf-8", "replace").rstrip("\x00")


def parse_ar(raw: bytes, path_name: str = "archive") -> list[ArMember]:
    """Parse a ``!<arch>`` archive, skipping linker/symbol-index members."""
    if raw[:8] == b"!<thin>\n":
        raise BinaryCastError(
            f"{path_name}: thin archives are not supported; their members are "
            "stored outside the archive file")
    require(raw[:8] == AR_MAGIC, f"{path_name}: not an ar archive")
    members: list[ArMember] = []
    longnames = b""
    position = 8
    index = 0
    while position < len(raw):
        if position + 60 > len(raw):
            raise BinaryCastError(
                f"{path_name}: truncated ar member header at 0x{position:x}")
        header = raw[position:position + 60]
        if header[58:60] != b"`\n":
            raise BinaryCastError(
                f"{path_name}: malformed ar member header at 0x{position:x}")
        name_field = header[0:16]
        size_field = header[48:58]
        try:
            size = int(size_field.decode("ascii").strip() or "0", 10)
        except ValueError:
            raise BinaryCastError(
                f"{path_name}: malformed ar member size at 0x{position:x}")
        if size < 0:
            raise BinaryCastError(
                f"{path_name}: negative ar member size at 0x{position:x}")
        data_start = position + 60
        if data_start + size > len(raw):
            raise BinaryCastError(
                f"{path_name}: ar member at 0x{position:x} extends past end "
                "of file")
        data = raw[data_start:data_start + size]
        next_position = data_start + size
        if next_position & 1:
            next_position += 1

        stripped = name_field.rstrip(b" ")
        if stripped.startswith(b"//"):
            longnames = data
        elif stripped in (b"/", b"/SYM64/"):
            pass  # archive symbol index or MSVC linker member
        elif stripped.startswith(b"#1/"):
            try:
                name_length = int(stripped[3:].strip(), 10)
            except ValueError:
                raise BinaryCastError(
                    f"{path_name}: malformed BSD ar member name at "
                    f"0x{position:x}")
            if name_length > len(data):
                raise BinaryCastError(
                    f"{path_name}: BSD ar member name length exceeds member "
                    "size")
            name = _decode_name(data[:name_length])
            data = data[name_length:]
            members.append(ArMember(index, stripped.decode("latin-1"), name,
                                    data, position))
            index += 1
        elif stripped.startswith(b"/") and stripped not in (b"/",):
            reference = stripped[1:].strip()
            try:
                offset = int(reference, 10)
            except ValueError:
                # A linker member with an unfamiliar name; keep it as data
                # only when it has payload (MSVC import descriptors).
                if data:
                    members.append(ArMember(
                        index, stripped.decode("latin-1"),
                        stripped.decode("latin-1"), data, position))
                    index += 1
            else:
                if longnames:
                    name = _long_name(longnames, offset)
                    members.append(ArMember(
                        index, stripped.decode("latin-1"), name, data,
                        position))
                    index += 1
                elif data:
                    members.append(ArMember(
                        index, stripped.decode("latin-1"),
                        stripped.decode("latin-1"), data, position))
                    index += 1
        else:
            name = stripped.rstrip(b"/").decode("utf-8", "replace")
            members.append(ArMember(index, stripped.decode("latin-1"), name,
                                    data, position))
            index += 1
        position = next_position
    return members


def _sanitize_name(name: str, index: int, used: set[str]) -> str:
    base = name.replace("\\", "/").split("/")[-1]
    cleaned = "".join(char if (char.isalnum() or char in "._+-") else "_"
                      for char in base)
    if not cleaned or cleaned in (".", ".."):
        cleaned = f"member_{index}"
    if not cleaned.lower().endswith((".o", ".obj")):
        cleaned += ".o"
    candidate = cleaned
    counter = 2
    if cleaned.lower().endswith(".o"):
        stem = cleaned[:-2]
    elif cleaned.lower().endswith(".obj"):
        stem = cleaned[:-4]
    else:
        stem = cleaned
    while candidate in used:
        candidate = f"{stem}_{counter}.o"
        counter += 1
    used.add(candidate)
    return candidate


def _elf_machine(data: bytes) -> int | None:
    if len(data) >= 20 and data[:4] == ELF_MAGIC and data[4] == 2 and data[5] == 1:
        e_type = int.from_bytes(data[16:18], "little")
        if e_type == ET_REL:
            return int.from_bytes(data[18:20], "little")
    return None


def _coff_machine(data: bytes) -> int | None:
    if len(data) >= 20 and data[:4] not in (ELF_MAGIC, b"MZ", AR_MAGIC):
        machine = int.from_bytes(data[0:2], "little")
        if machine in COFF_MACHINES:
            return machine
    return None


def _object_details(data: bytes, temp_dir: Path, index: int) -> tuple[
        int | None, int, list[tuple[str, int, int, int, int]], list[str]]:
    """Return ``(machine, flags, symbols, warnings)`` for one member.

    ``symbols`` tuples are ``(name, value, size, kind, binding)`` where kind
    is 1=FUNC, 2=OBJECT, 3=TLS and binding is 2=GLOBAL, 3=WEAK.
    """
    machine = _elf_machine(data)
    if machine is None:
        coff = _coff_machine(data)
        return (coff, 0, [], [])
    warnings: list[str] = []
    path = temp_dir / f"member_{index}.o"
    path.write_bytes(data)
    try:
        obj = culinker.parse_elf(path, index)
    except Exception as exc:  # malformed/untrusted member
        warnings.append(f"member {index}: cannot parse ELF object: {exc}")
        return (machine, 0, [], warnings)
    flags = 0
    max_align = 8
    for section in obj.sections:
        if section.flags & SHF_EXECINSTR:
            flags |= OBJ_HAS_CODE
        if section.flags & SHF_ALLOC:
            flags |= OBJ_HAS_DATA
        if section.flags & SHF_TLS:
            flags |= OBJ_HAS_TLS
        if section.type in (SHT_RELA, SHT_REL):
            flags |= OBJ_HAS_RELOC
        if is_power_of_two(section.addralign):
            max_align = max(max_align, min(section.addralign, 0x1000))
    symbols: list[tuple[str, int, int, int, int]] = []
    for table in obj.symtabs.values():
        for symbol in table:
            if not symbol.name:
                continue
            if symbol.bind not in (STB_GLOBAL, STB_WEAK):
                continue
            if symbol.shndx in (SHN_UNDEF, SHN_ABS, SHN_COMMON):
                continue
            if symbol.typ == STT_FUNC:
                kind = 1
            elif symbol.typ == STT_TLS:
                kind = 3
            elif symbol.typ in (STT_OBJECT, STT_NOTYPE):
                kind = 2
            else:
                continue
            binding = 2 if symbol.bind == STB_GLOBAL else 3
            symbols.append((symbol.name, symbol.value, symbol.size, kind,
                            binding))
    return (machine, flags, symbols, warnings)


def convert(path: Path, options: ConvertOptions) -> ConversionImage:
    raw = path.read_bytes()
    options.path = Path(path)
    if options.kind is not None and options.kind != "cusl":
        raise BinaryCastError(
            f"{path.name}: an archive converts to a CuSL, not "
            f"{options.kind.upper()}")
    members = parse_ar(raw, path.name)
    require(members, f"{path.name}: archive contains no object members")

    # Deterministic member order, independent of archive ordering.
    members.sort(key=lambda item: item.name.encode("utf-8"))
    used_names: set[str] = set()
    object_names = [_sanitize_name(member.name, index, used_names)
                    for index, member in enumerate(members)]

    machines: set[int] = set()
    warnings: list[str] = []
    objects: list[OutObject] = []
    per_object_symbols: list[list[OutSymbol]] = []
    with tempfile.TemporaryDirectory(prefix="binarycast-ar-") as temporary:
        temp_dir = Path(temporary)
        for index, member in enumerate(members):
            machine, flags, entries, member_warnings = _object_details(
                member.data, temp_dir, index)
            warnings.extend(member_warnings)
            if machine is not None:
                machines.add(machine)
            symbols: list[OutSymbol] = []
            for name, value, size, kind, binding in entries:
                sym_flags = (SYM_GLOBAL if binding == 2 else SYM_WEAK)
                if kind == 1:
                    sym_flags |= SYM_FUNC
                else:
                    sym_flags |= SYM_OBJECT
                symbols.append(OutSymbol(name, sym_flags, index, value, size))
            symbols.sort(key=lambda item: (item.name.encode("utf-8"),
                                           item.value))
            per_object_symbols.append(symbols)
            objects.append(OutObject(
                name=f"object/{object_names[index]}",
                data=member.data,
                flags=flags,
                align=max(8, min(0x1000, 16 if flags & OBJ_HAS_CODE else 8)),
                symbol_start=0,
                symbol_count=len(symbols),
            ))

    elf_machines = {machine for machine in machines
                    if machine in (EM_X86_64, EM_AARCH64)}
    if len(elf_machines) > 1:
        raise BinaryCastError(
            f"{path.name}: archive mixes ELF machines "
            f"{sorted(elf_machines)}; one CuSL carries a single arch")
    coff_machines = {COFF_MACHINES[machine] for machine in machines
                     if machine in COFF_MACHINES}
    all_arches = set()
    if EM_X86_64 in elf_machines:
        all_arches.add(ARCH_X86_64)
    if EM_AARCH64 in elf_machines:
        all_arches.add(ARCH_AARCH64)
    all_arches |= coff_machines
    if len(all_arches) > 1:
        raise BinaryCastError(
            f"{path.name}: archive mixes architectures; one CuSL carries a "
            "single arch")

    if all_arches:
        arch = next(iter(all_arches))
    elif options.arch is not None:
        arch = options.arch
    else:
        arch = ARCH_ANY
        warnings.append(
            "no parseable ELF64/COFF members; the CuSL arch is 'any'")
    if options.arch is not None and all_arches and options.arch not in all_arches:
        raise BinaryCastError(
            f"{path.name}: archive is {arch_name(next(iter(all_arches)))}, "
            f"but --arch selects {arch_name(options.arch)}")

    symbols: list[OutSymbol] = []
    cursor = 0
    for obj, object_symbols in zip(objects, per_object_symbols):
        obj.symbol_start = cursor
        obj.symbol_count = len(object_symbols)
        symbols.extend(object_symbols)
        cursor += len(object_symbols)

    non_elf = [member for member in members
               if _elf_machine(member.data) is None]
    if non_elf:
        warnings.append(
            f"{len(non_elf)} archive member(s) are not ELF64 ET_REL objects; "
            "they are repackaged byte-for-byte and are not translated")

    image = ConversionImage(
        kind="cusl",
        arch=arch,
        sys=options.sys if options.sys is not None else SYS_CU,
        entry_segment=0xFFFFFFFF,
        entry_offset=0,
        symbols=symbols,
        objects=objects,
        warnings=warnings,
    )
    image.build_id = compute_build_id(image.segments, image.symbols,
                                      image.objects)
    return image


def inspect(path: Path) -> dict:
    raw = path.read_bytes()
    members = parse_ar(raw, path.name)
    machines: set[int] = set()
    symbols = 0
    with tempfile.TemporaryDirectory(prefix="binarycast-ar-inspect-") as temporary:
        temp_dir = Path(temporary)
        for index, member in enumerate(members):
            machine, _flags, entries, _warnings = _object_details(
                member.data, temp_dir, index)
            if machine is not None:
                machines.add(machine)
            symbols += len(entries)
    arches = {ARCH_X86_64 if machine == EM_X86_64 else ARCH_AARCH64
              for machine in machines if machine in (EM_X86_64, EM_AARCH64)}
    arches |= {COFF_MACHINES[machine] for machine in machines
               if machine in COFF_MACHINES}
    arch = next(iter(arches)) if len(arches) == 1 else ARCH_ANY
    return {
        "format": "ar",
        "type": "archive",
        "machine": next(iter(machines)) if len(machines) == 1 else 0,
        "arch": arch,
        "sys": SYS_CU,
        "entry": 0,
        "image_base": 0,
        "members": len(members),
        "objects": len(members),
        "symbols": symbols,
        "imports": 0,
        "exports": 0,
        "relocations": 0,
    }
