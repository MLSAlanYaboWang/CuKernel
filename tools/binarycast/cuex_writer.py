"""MXA-wrapped CuEx/CuDL/CuSL writer and validator.

The load-path container follows ``docs/formats/MXA-DRAFT.md``:

    root/magic      CuMagic, extended with arch/sys at bytes 44..47
    root/manifest   CuManifest header (96 bytes) + fixed tables
    root/strings    shared UTF-8 string table
    seg/<n>         loadable segments (CuEx/CuDL)
    object/<n>.o    relocatable objects (CuSL)

CuDL additionally carries ``import.tab``, ``export.tab``, ``symbol.tab``,
``soname.tab``, and an empty ``depend.tab`` member.  CuSL additionally carries
the CuPack ``object/object.tab`` and ``symbol.tab`` member views required by
``docs/formats/SPEC.md``.

The writer re-opens its own output with the MXA reader and runs the checks in
:func:`verify_file`.
"""

from __future__ import annotations

import struct
from collections import Counter
from pathlib import Path

from .common import (
    ABI_SYSV_C,
    ARCH_NAMES,
    BinaryCastError,
    CUEP_MAGIC,
    CUEX_FORMAT_VERSION,
    CUEX_HEADER_SIZE,
    CUIM_MAGIC,
    CUMF_MAGIC,
    CUOB_MAGIC,
    CUSY_MAGIC,
    ConversionImage,
    MAGIC_BY_KIND,
    MAGIC_FLAG_PIE,
    MAGIC_FLAG_SIGNED,
    MAGIC_FLAG_STRIPPED,
    MxaError,
    MxaReader,
    OutObject,
    OutSegment,
    OutSymbol,
    SEG_BSS,
    SEG_EXEC,
    SEG_READ,
    SEG_WRITE,
    SYS_NAMES,
    SYM_FUNC,
    SYM_GLOBAL,
    SYM_OBJECT,
    SYM_WEAK,
    TOOL_ID,
    USER_ADDRESS_LIMIT,
    build_archive,
    compute_build_id,
    culinker,
    is_power_of_two,
    kind_name,
    parse_int,
    read_cstr,
    require,
)

MANIFEST_HEADER_SIZE = 96
SEGMENT_RECORD_SIZE = 40
SL_OBJECT_RECORD_SIZE = 32
SYMBOL_RECORD_SIZE = 32
RELOC_RECORD_SIZE = 32
IMPORT_RECORD_SIZE = 16
EXPORT_RECORD_SIZE = 16

# CuReloc types (MXA-DRAFT.md section 2.5).
REL_ABS64 = 1
REL_ABS32 = 2
REL_PC32 = 3
REL_PLT32 = 4
REL_RELATIVE64 = 5
RELOC_NAMES = {
    REL_ABS64: "ABS64",
    REL_ABS32: "ABS32",
    REL_PC32: "PC32",
    REL_PLT32: "PLT32",
    REL_RELATIVE64: "RELATIVE64",
}

CUSN_MAGIC = 0x4E535543  # 'CUSN'
CUDD_MAGIC = 0x44445543  # 'CUDD'


# ---------------------------------------------------------------------------
# Record packing
# ---------------------------------------------------------------------------


def pack_magic(kind: int, manifest_size: int, string_size: int,
               entry_segment: int, entry_offset: int, arch: int, sys: int,
               flags: int = 0) -> bytes:
    """Pack the 64-byte CuMagic.

    Offsets match CuLinker's ``<8sHHHHIIIIQII`` layout through
    ``kernel_abi``; the formerly reserved u32 at byte 44 is split into
    ``arch`` (u16 at 44) and ``sys`` (u16 at 46).
    """
    body = struct.pack(
        "<8sHHHHIIIIQIHH",
        MAGIC_BY_KIND[kind],
        CUEX_FORMAT_VERSION,
        CUEX_HEADER_SIZE,
        kind,
        flags,
        ABI_SYSV_C,
        manifest_size,
        string_size,
        entry_segment,
        entry_offset,
        0,  # kernel_abi
        arch,
        sys,
    )
    if len(body) > CUEX_HEADER_SIZE:
        raise BinaryCastError("internal error: CuMagic exceeds 64 bytes")
    return body + b"\x00" * (CUEX_HEADER_SIZE - len(body))


def _pack_manifest(kind: int, strings, build_id: int, *,
                   segment_bytes: bytes, segment_count: int,
                   symbol_bytes: bytes, symbol_count: int,
                   reloc_bytes: bytes = b"", reloc_count: int = 0,
                   import_bytes: bytes = b"", import_count: int = 0,
                   export_bytes: bytes = b"", export_count: int = 0,
                   dep_bytes: bytes = b"", dep_count: int = 0,
                   cap_bytes: bytes = b"", cap_count: int = 0) -> bytes:
    segment_table = MANIFEST_HEADER_SIZE
    symbol_table = segment_table + len(segment_bytes)
    reloc_table = symbol_table + len(symbol_bytes)
    import_table = reloc_table + len(reloc_bytes)
    export_table = import_table + len(import_bytes)
    dep_table = export_table + len(export_bytes)
    cap_table = dep_table + len(dep_bytes)
    total_size = cap_table + len(cap_bytes)

    header = struct.pack(
        "<IHH" + "I" * 17 + "4xQII",
        CUMF_MAGIC,
        CUEX_FORMAT_VERSION,
        kind,
        total_size,
        0,  # flags
        len(strings.data),
        segment_count,
        segment_table,
        symbol_count,
        symbol_table,
        reloc_count,
        reloc_table,
        import_count,
        import_table,
        export_count,
        export_table,
        dep_count,
        dep_table,
        cap_count,
        cap_table,
        build_id & 0xFFFFFFFFFFFFFFFF,
        ABI_SYSV_C,
        0,
    )
    if len(header) != MANIFEST_HEADER_SIZE:
        raise BinaryCastError(
            f"internal error: CuManifest header is {len(header)} bytes, "
            f"expected {MANIFEST_HEADER_SIZE}")
    return (header + segment_bytes + symbol_bytes + reloc_bytes +
            import_bytes + export_bytes + dep_bytes + cap_bytes)


def _pack_segment_records(segments: list[OutSegment], strings) -> bytes:
    output = bytearray()
    for segment in segments:
        output += struct.pack(
            "<IIQQQII",
            strings.add(segment.name),
            segment.flags,
            segment.vaddr,
            segment.file_size,
            segment.mem_size,
            segment.align,
            0,
        )
    return bytes(output)


def _pack_sl_object_records(objects: list[OutObject], strings) -> bytes:
    output = bytearray()
    for obj in objects:
        output += struct.pack(
            "<IIQQII",
            strings.add(obj.name),
            obj.flags,
            len(obj.data),
            0,
            obj.align,
            0,
        )
    return bytes(output)


def _pack_symbol_records(symbols: list[OutSymbol], strings) -> bytes:
    output = bytearray()
    for symbol in symbols:
        output += struct.pack(
            "<IIIIQQ",
            strings.add(symbol.name),
            symbol.flags,
            symbol.segment,
            0,
            symbol.value,
            symbol.size,
        )
    return bytes(output)


def _pack_depend_records(dependencies: list[str], strings) -> bytes:
    output = bytearray()
    for soname in dependencies:
        output += struct.pack("<IIII", strings.add(soname), 0, 2, 0)
    return bytes(output)


def _pack_reloc_records(relocs, strings) -> bytes:
    output = bytearray()
    for reloc in relocs:
        output += struct.pack(
            "<IIIIQQ",
            reloc.rtype,
            reloc.symbol,
            reloc.segment,
            0,
            reloc.offset,
            reloc.addend,
        )
    return bytes(output)


def _pack_import_records(imports, strings) -> bytes:
    output = bytearray()
    for entry in imports:
        library = strings.add(entry.library) if entry.library else 0
        output += struct.pack("<IIII", strings.add(entry.name), library, 0, 0)
    return bytes(output)


def _pack_export_records(exports, strings) -> bytes:
    output = bytearray()
    for entry in exports:
        output += struct.pack("<IIII", strings.add(entry.name),
                              entry.symbol, 0, 0)
    return bytes(output)


# -- CuPack member views ----------------------------------------------------


def _pack_spec_symbol_table(symbols: list[OutSymbol], strings) -> bytes:
    header = struct.pack("<IHHIIII", CUSY_MAGIC, 1, 32, len(symbols), 0, 0, 0)
    records = bytearray()
    for symbol in symbols:
        kind = 1 if symbol.flags & SYM_FUNC else 2
        binding = 2 if symbol.flags & SYM_GLOBAL else 3
        records += struct.pack(
            "<IIQQHHI",
            strings.add(symbol.name),
            symbol.segment,
            symbol.value,
            symbol.size,
            kind,
            binding,
            0,
        )
    return header + bytes(records)


def _pack_spec_import_table(imports, strings) -> bytes:
    libraries: dict[str, int] = {}
    for entry in imports:
        if entry.library:
            libraries.setdefault(entry.library, len(libraries))
    library_names = list(libraries)
    library_offset = 32
    import_offset = culinker.align_up(32 + len(library_names) * 16, 8)
    header = struct.pack(
        "<IHHIIIIII",
        CUIM_MAGIC,
        1,
        32,
        len(imports),
        len(library_names),
        library_offset,
        0,
        0,
        0,
    )
    library_bytes = bytearray()
    for name in library_names:
        library_bytes += struct.pack("<IIQ", strings.add(name), 2, 0)
    import_bytes = bytearray()
    for entry in imports:
        index = libraries.get(entry.library, 0xFFFFFFFF) if entry.library else 0xFFFFFFFF
        import_bytes += struct.pack(
            "<IIHHIQQ",
            strings.add(entry.name),
            index,
            1,  # FUNCTION (PE imports carry no reliable type)
            2 if entry.weak else 1,
            0,
            0,
            0,
        )
    padding = b"\x00" * (import_offset - (32 + len(library_bytes)))
    return header + bytes(library_bytes) + padding + bytes(import_bytes)


def _pack_spec_export_table(exports, symbols: list[OutSymbol],
                            strings) -> bytes:
    header = struct.pack("<IHHIIII", CUEP_MAGIC, 1, 32, len(exports), 0, 0, 0)
    records = bytearray()
    for entry in exports:
        symbol = symbols[entry.symbol] if entry.symbol < len(symbols) else None
        section = symbol.segment if symbol is not None else entry.segment
        kind = 1 if (symbol is not None and symbol.flags & SYM_FUNC) else entry.kind
        binding = 2 if (symbol is not None and symbol.flags & SYM_WEAK) else 1
        records += struct.pack(
            "<IIQIHHII",
            strings.add(entry.name),
            entry.symbol,
            0,  # value: 0 means "use symbol.tab"
            section,
            kind,
            binding,
            0,
            0,
        )
    return header + bytes(records)


def _pack_spec_object_table(objects: list[OutObject], strings) -> bytes:
    header = struct.pack("<IHHIIII", CUOB_MAGIC, 1, 40, len(objects), 0, 0, 0)
    records = bytearray()
    for obj in objects:
        records += struct.pack(
            "<IIQQIIII",
            strings.add(obj.name),
            obj.flags,
            0,
            len(obj.data),
            obj.align,
            obj.symbol_start,
            obj.symbol_count,
            0,
        )
    return header + bytes(records)


def _pack_soname(name: str, strings) -> bytes:
    return struct.pack("<IIQII", CUSN_MAGIC, strings.add(name), 0, 0, 0)


def _pack_empty_depend_table() -> bytes:
    return struct.pack("<IHHIIII", CUDD_MAGIC, 1, 24, 0, 0, 0, 0)


# ---------------------------------------------------------------------------
# Validation before writing
# ---------------------------------------------------------------------------


def _validate_image(image: ConversionImage) -> None:
    require(image.kind in ("cuex", "cudl", "cusl"),
            f"unsupported output kind {image.kind!r}")
    require(image.arch in ARCH_NAMES, f"invalid arch value {image.arch}")
    require(image.sys in SYS_NAMES, f"invalid sys value {image.sys}")
    kind = {"cuex": 1, "cudl": 2, "cusl": 3}[image.kind]

    total_segments = 0
    if kind == 3:
        total_segments = len(image.objects)
        require(image.objects, "CuSL requires at least one object member")
        names: set[str] = set()
        for obj in image.objects:
            require(obj.name and obj.name not in names,
                    f"duplicate or empty CuSL object name {obj.name!r}")
            names.add(obj.name)
            require(len(obj.data) > 0, f"CuSL object {obj.name!r} is empty")
            require(obj.align >= 8 and is_power_of_two(obj.align),
                    f"CuSL object {obj.name!r} has invalid alignment")
            require(0 <= obj.symbol_start <= len(image.symbols) and
                    obj.symbol_start + obj.symbol_count <= len(image.symbols),
                    f"CuSL object {obj.name!r} symbol range is out of bounds")
    else:
        total_segments = len(image.segments)
        require(image.segments, f"{image.kind.upper()} requires a segment")
        ordered = sorted(image.segments, key=lambda item: item.vaddr)
        for left, right in zip(ordered, ordered[1:]):
            if left.vaddr + left.mem_size > right.vaddr:
                raise BinaryCastError(
                    f"output segments overlap at 0x{right.vaddr:x}")
        names = set()
        for segment in image.segments:
            require(segment.name and segment.name not in names,
                    f"duplicate or empty segment name {segment.name!r}")
            names.add(segment.name)
            require(is_power_of_two(segment.align) and segment.align >= 16,
                    f"segment {segment.name!r} has invalid alignment")
            require(segment.vaddr % segment.align == 0,
                    f"segment {segment.name!r} virtual address is not aligned")
            require(segment.file_size <= segment.mem_size,
                    f"segment {segment.name!r} file size exceeds memory size")
            require((segment.flags & SEG_WRITE) == 0 or
                    (segment.flags & SEG_EXEC) == 0,
                    f"segment {segment.name!r} is W+X")
            require(segment.flags & SEG_READ,
                    f"segment {segment.name!r} is not readable")
            require(segment.vaddr + segment.mem_size <= USER_ADDRESS_LIMIT,
                    f"segment {segment.name!r} exceeds the user canonical range")

    for symbol in image.symbols:
        require(symbol.flags & ~(SYM_GLOBAL | SYM_WEAK | SYM_FUNC | SYM_OBJECT) == 0,
                f"symbol {symbol.name!r} has unknown flags")
        if symbol.segment == 0xFFFFFFFF:
            continue
        require(symbol.segment < total_segments,
                f"symbol {symbol.name!r} has an invalid segment index")
        if kind == 3:
            size = len(image.objects[symbol.segment].data)
        else:
            size = image.segments[symbol.segment].mem_size
        require(symbol.value <= size and symbol.size <= size - symbol.value,
                f"symbol {symbol.name!r} lies outside its segment/object")

    if kind == 1:
        require(image.entry_segment != 0xFFFFFFFF,
                "CuEx requires an entry point")
    if kind == 3:
        require(image.entry_segment == 0xFFFFFFFF,
                "CuSL must not have an entry point")
    if image.entry_segment != 0xFFFFFFFF:
        require(image.entry_segment < total_segments,
                "entry segment index is out of bounds")
        if kind != 3:
            segment = image.segments[image.entry_segment]
            require(segment.flags & SEG_EXEC,
                    "entry segment is not executable")
            require(image.entry_offset < segment.mem_size,
                    "entry offset lies outside the entry segment")

    for export in image.exports:
        if export.symbol != 0xFFFFFFFF:
            require(export.symbol < len(image.symbols),
                    f"export {export.name!r} references a missing symbol")


# ---------------------------------------------------------------------------
# Build
# ---------------------------------------------------------------------------


def build_image(image: ConversionImage, created: str | None = None) -> bytes:
    _validate_image(image)
    kind = {"cuex": 1, "cudl": 2, "cusl": 3}[image.kind]
    if image.build_id == 0:
        image.build_id = compute_build_id(image.segments, image.symbols,
                                          image.objects)
    strings = culinker.StringTable()
    members: dict[str, bytes] = {}

    # Pack every table first: each call may append to the shared string
    # table, and the manifest/magic record the final string size.
    if kind == 3:
        for obj in image.objects:
            strings.add(obj.name)
            members[obj.name] = obj.data
        object_bytes = _pack_sl_object_records(image.objects, strings)
        symbol_bytes = _pack_symbol_records(image.symbols, strings)
        members["object/object.tab"] = _pack_spec_object_table(
            image.objects, strings)
        members["symbol.tab"] = _pack_spec_symbol_table(
            image.symbols, strings)
        manifest = _pack_manifest(
            kind, strings, image.build_id,
            segment_bytes=object_bytes, segment_count=len(image.objects),
            symbol_bytes=symbol_bytes, symbol_count=len(image.symbols))
        magic = pack_magic(kind, len(manifest), len(strings.data),
                           0xFFFFFFFF, 0, image.arch, image.sys)
    else:
        segment_bytes = _pack_segment_records(image.segments, strings)
        symbol_bytes = _pack_symbol_records(image.symbols, strings)
        reloc_bytes = _pack_reloc_records(image.relocs, strings)
        import_bytes = (_pack_import_records(image.imports, strings)
                        if image.imports else b"")
        export_bytes = (_pack_export_records(image.exports, strings)
                        if image.exports else b"")
        soname_bytes = b""
        depend_bytes = _pack_depend_records(image.dependencies, strings)
        if kind == 2:
            require(image.soname,
                    "CuDL requires a soname (none was supplied)")
            soname_bytes = _pack_soname(image.soname, strings)
            members["import.tab"] = _pack_spec_import_table(
                image.imports, strings)
            members["export.tab"] = _pack_spec_export_table(
                image.exports, image.symbols, strings)
            members["symbol.tab"] = _pack_spec_symbol_table(
                image.symbols, strings)
            members["soname.tab"] = soname_bytes
            members["depend.tab"] = _pack_empty_depend_table()
        for segment in image.segments:
            if segment.file_size:
                members[segment.name] = segment.data
        manifest = _pack_manifest(
            kind, strings, image.build_id,
            segment_bytes=segment_bytes, segment_count=len(image.segments),
            symbol_bytes=symbol_bytes, symbol_count=len(image.symbols),
            reloc_bytes=reloc_bytes, reloc_count=len(image.relocs),
            import_bytes=import_bytes, import_count=len(image.imports),
            export_bytes=export_bytes, export_count=len(image.exports),
            dep_bytes=depend_bytes, dep_count=len(image.dependencies))
        magic = pack_magic(kind, len(manifest), len(strings.data),
                           image.entry_segment, image.entry_offset,
                           image.arch, image.sys)

    members["root/magic"] = magic
    members["root/manifest"] = manifest
    members["root/strings"] = bytes(strings.data)

    if created is None:
        from .common import resolve_timestamp
        created = resolve_timestamp()
    return build_archive(
        members,
        compression="none",
        block_size=64 * 1024,
        created=created,
        tool=TOOL_ID,
        canonical=True,
    )


# ---------------------------------------------------------------------------
# Reader / verifier
# ---------------------------------------------------------------------------


def _parse_magic(blob: bytes) -> dict:
    require(len(blob) == CUEX_HEADER_SIZE,
            f"root/magic is {len(blob)} bytes, expected {CUEX_HEADER_SIZE}")
    (magic, version, header_size, kind, flags, abi, manifest_size,
     string_size, entry_segment, entry_offset, kernel_abi, arch,
     sys) = struct.unpack_from("<8sHHHHIIIIQIHH", blob, 0)
    require(magic in MAGIC_BY_KIND.values(),
            f"root/magic has an unknown magic value {magic!r}")
    require(MAGIC_BY_KIND.get(kind) == magic,
            "root/magic kind and magic bytes disagree")
    require(version == CUEX_FORMAT_VERSION,
            f"root/magic version is {version}, expected {CUEX_FORMAT_VERSION}")
    require(header_size == CUEX_HEADER_SIZE,
            f"root/magic header_size is {header_size}, expected 64")
    require(kind in (1, 2, 3, 4), f"root/magic kind {kind} is invalid")
    require((flags & ~(MAGIC_FLAG_SIGNED | MAGIC_FLAG_PIE |
                       MAGIC_FLAG_STRIPPED)) == 0,
            f"root/magic has unknown flags 0x{flags:x}")
    require(abi == ABI_SYSV_C, f"root/magic abi is {abi}, expected 1")
    if kind != 4:
        require(kernel_abi == 0, "root/magic kernel_abi must be zero")
    else:
        require(kernel_abi >= 1,
                "CuKM root/magic kernel_abi must be non-zero")
    require(arch in ARCH_NAMES, f"root/magic arch {arch} is invalid")
    require(sys in SYS_NAMES, f"root/magic sys {sys} is invalid")
    require(struct.unpack_from("<H", blob, 44)[0] == arch,
            "root/magic arch is not at byte 44")
    require(struct.unpack_from("<H", blob, 46)[0] == sys,
            "root/magic sys is not at byte 46")
    require(blob[48:64] == b"\x00" * 16,
            "root/magic bytes 48..63 are not zero; this image uses an "
            "incompatible arch/sys layout (binaryCast expects arch at byte "
            "44 and sys at byte 46)")
    return {
        "magic": magic,
        "version": version,
        "header_size": header_size,
        "kind": kind,
        "flags": flags,
        "abi": abi,
        "manifest_size": manifest_size,
        "string_size": string_size,
        "entry_segment": entry_segment,
        "entry_offset": entry_offset,
        "arch": arch,
        "sys": sys,
    }


def _table_slice(blob: bytes, table: int, count: int, entry_size: int,
                 what: str) -> bytes:
    require(table >= 0 and count >= 0,
            f"{what} table has a negative offset or count")
    require(table % 8 == 0, f"{what} table offset {table} is not 8-byte aligned")
    require(table <= len(blob) and count <= (len(blob) - table) // entry_size,
            f"{what} table is out of bounds")
    return blob[table:table + count * entry_size]


def _string_at(strings: bytes, offset: int, what: str) -> str:
    return read_cstr(strings, offset, what)


def _parse_manifest(blob: bytes, magic: dict, strings: bytes,
                    member_sizes: dict[str, int]) -> dict:
    require(len(blob) >= MANIFEST_HEADER_SIZE,
            "root/manifest is smaller than its fixed header")
    values = struct.unpack_from("<IHH" + "I" * 17 + "4xQII", blob, 0)
    (manifest_magic, version, kind, total_size, flags, string_size,
     segment_count, segment_table, symbol_count, symbol_table, reloc_count,
     reloc_table, import_count, import_table, export_count, export_table,
     dep_count, dep_table, cap_count, cap_table, build_id, abi,
     reserved) = values
    require(manifest_magic == CUMF_MAGIC, "root/manifest has a bad magic")
    require(version == CUEX_FORMAT_VERSION,
            f"root/manifest version is {version}, expected 1")
    require(kind == magic["kind"],
            "root/manifest kind disagrees with root/magic")
    require(total_size == len(blob),
            f"root/manifest total_size is {total_size}, file has {len(blob)}")
    require(flags == 0, "root/manifest flags must be zero")
    require(string_size == len(strings),
            "root/manifest string_size disagrees with root/strings")
    require(abi == ABI_SYSV_C, "root/manifest abi must be 1")
    require(reserved == 0, "root/manifest reserved field must be zero")
    require(magic["manifest_size"] == len(blob),
            "root/magic manifest_size disagrees with root/manifest")
    require(magic["string_size"] == len(strings),
            "root/magic string_size disagrees with root/strings")
    require(segment_count <= 0xFFFF,
            "root/manifest segment/object count is implausible")

    result = {
        "kind": kind,
        "build_id": build_id,
        "segments": [],
        "objects": [],
        "symbols": [],
        "relocs": [],
        "imports": [],
        "exports": [],
        "counts": {
            "segments": segment_count,
            "symbols": symbol_count,
            "relocs": reloc_count,
            "imports": import_count,
            "exports": export_count,
            "dependencies": dep_count,
            "capabilities": cap_count,
        },
    }

    if kind == 3:
        records = _table_slice(blob, segment_table, segment_count,
                               SL_OBJECT_RECORD_SIZE, "CuSL object")
        seen: set[str] = set()
        for index in range(segment_count):
            (name_off, obj_flags, file_size, reserved0, align,
             reserved1) = struct.unpack_from("<IIQQII", records,
                                             index * SL_OBJECT_RECORD_SIZE)
            name = _string_at(strings, name_off, f"object {index} name")
            require(name and name not in seen,
                    f"CuSL object {index} has an empty or duplicate name")
            seen.add(name)
            require(reserved0 == 0 and reserved1 == 0,
                    f"CuSL object {name!r} has non-zero reserved fields")
            require(is_power_of_two(align) and align >= 8,
                    f"CuSL object {name!r} has invalid alignment")
            if file_size:
                require(name in member_sizes,
                        f"CuSL object member {name!r} is missing")
                require(member_sizes[name] == file_size,
                        f"CuSL object member {name!r} size disagrees")
            result["objects"].append({
                "name": name, "flags": obj_flags, "size": file_size,
                "align": align,
            })
        object_sizes = {obj["name"]: obj["size"] for obj in result["objects"]}
    else:
        records = _table_slice(blob, segment_table, segment_count,
                               SEGMENT_RECORD_SIZE, "segment")
        seen = set()
        ordered = []
        for index in range(segment_count):
            (name_off, seg_flags, vaddr, file_size, mem_size, align,
             reserved) = struct.unpack_from("<IIQQQII", records,
                                            index * SEGMENT_RECORD_SIZE)
            name = _string_at(strings, name_off, f"segment {index} name")
            require(name and name not in seen,
                    f"segment {index} has an empty or duplicate name")
            seen.add(name)
            require(reserved == 0, f"segment {name!r} has a non-zero reserved field")
            require(is_power_of_two(align) and align >= 16,
                    f"segment {name!r} has invalid alignment")
            require(vaddr % align == 0,
                    f"segment {name!r} is not aligned")
            require(file_size <= mem_size,
                    f"segment {name!r} has file_size > mem_size")
            require((seg_flags & ~(SEG_READ | SEG_WRITE | SEG_EXEC | SEG_BSS)) == 0,
                    f"segment {name!r} has unknown flags")
            require(seg_flags & SEG_READ, f"segment {name!r} is not readable")
            require((seg_flags & SEG_WRITE) == 0 or
                    (seg_flags & SEG_EXEC) == 0,
                    f"segment {name!r} is W+X")
            require(vaddr + mem_size <= USER_ADDRESS_LIMIT,
                    f"segment {name!r} exceeds the user canonical range")
            if file_size:
                require(name in member_sizes,
                        f"segment member {name!r} is missing")
                require(member_sizes[name] == file_size,
                        f"segment member {name!r} size disagrees")
            ordered.append((vaddr, vaddr + mem_size, name))
            result["segments"].append({
                "name": name, "flags": seg_flags, "vaddr": vaddr,
                "file_size": file_size, "mem_size": mem_size, "align": align,
            })
        ordered.sort()
        for left, right in zip(ordered, ordered[1:]):
            require(left[1] <= right[0],
                    f"segments {left[2]!r} and {right[2]!r} overlap")
        object_sizes = {}

    symbol_records = _table_slice(blob, symbol_table, symbol_count,
                                  SYMBOL_RECORD_SIZE, "symbol")
    for index in range(symbol_count):
        name_off, sym_flags, segment, reserved, value, size = struct.unpack_from(
            "<IIIIQQ", symbol_records, index * SYMBOL_RECORD_SIZE)
        name = _string_at(strings, name_off, f"symbol {index} name")
        require(reserved == 0, f"symbol {index} has a non-zero reserved field")
        require(sym_flags & ~(SYM_GLOBAL | SYM_WEAK | SYM_FUNC | SYM_OBJECT) == 0,
                f"symbol {name!r} has unknown flags")
        if segment != 0xFFFFFFFF:
            require(segment < segment_count,
                    f"symbol {name!r} has an invalid segment index")
            if kind == 3:
                limit = object_sizes.get(result["objects"][segment]["name"], 0)
            else:
                limit = result["segments"][segment]["mem_size"]
            require(value <= limit and size <= limit - value,
                    f"symbol {name!r} lies outside its segment/object")
        result["symbols"].append({
            "name": name, "flags": sym_flags, "segment": segment,
            "value": value, "size": size,
        })

    reloc_records = _table_slice(blob, reloc_table, reloc_count,
                                 RELOC_RECORD_SIZE, "reloc")
    for index in range(reloc_count):
        rtype, symbol, segment, reserved, offset, addend = struct.unpack_from(
            "<IIIIQQ", reloc_records, index * RELOC_RECORD_SIZE)
        require(rtype in RELOC_NAMES,
                f"relocation {index} has unknown type {rtype}")
        require(reserved == 0,
                f"relocation {index} has a non-zero reserved field")
        require(segment < segment_count,
                f"relocation {index} has an invalid segment index")
        width = 8 if rtype in (REL_ABS64, REL_RELATIVE64) else 4
        limit = result["segments"][segment]["mem_size"]
        require(offset + width <= limit,
                f"relocation {index} target is out of bounds")
        require(symbol == 0xFFFFFFFF or symbol < symbol_count,
                f"relocation {index} has an invalid symbol index")
        result["relocs"].append({
            "type": rtype, "symbol": symbol, "segment": segment,
            "offset": offset, "addend": addend,
        })

    import_records = _table_slice(blob, import_table, import_count,
                                  IMPORT_RECORD_SIZE, "import")
    for index in range(import_count):
        name_off, library_off, imp_flags, reserved = struct.unpack_from(
            "<IIII", import_records, index * IMPORT_RECORD_SIZE)
        name = _string_at(strings, name_off, f"import {index} name")
        if library_off:
            _string_at(strings, library_off, f"import {index} library")
        require(reserved == 0,
                f"import {name!r} has a non-zero reserved field")
        result["imports"].append({"name": name, "flags": imp_flags,
                                  "library_offset": library_off})

    export_records = _table_slice(blob, export_table, export_count,
                                  EXPORT_RECORD_SIZE, "export")
    for index in range(export_count):
        name_off, symbol, exp_flags, reserved = struct.unpack_from(
            "<IIII", export_records, index * EXPORT_RECORD_SIZE)
        name = _string_at(strings, name_off, f"export {index} name")
        require(symbol == 0xFFFFFFFF or symbol < symbol_count,
                f"export {name!r} has an invalid symbol index")
        require(reserved == 0,
                f"export {name!r} has a non-zero reserved field")
        result["exports"].append({"name": name, "symbol": symbol,
                                  "flags": exp_flags})

    require(_table_slice(blob, dep_table, dep_count, 16, "dependency") is not None,
            "dependency table is out of bounds")
    require(_table_slice(blob, cap_table, cap_count, 16, "capability") is not None,
            "capability table is out of bounds")

    return result


def _verify_spec_symbol_view(symbol_blob: bytes, sym_count: int,
                             manifest_symbols: list[dict], strings: bytes,
                             owner: str) -> None:
    """Cross-check a CuPack symbol.tab member against root/manifest.

    The CuPack member view and the MXA manifest table are two descriptions of
    the same symbols; their order is not required to match, so the check uses
    a multiset of (name, section, value, size).
    """
    expected = Counter(
        (symbol["name"], symbol["segment"], symbol["value"], symbol["size"])
        for symbol in manifest_symbols)
    for index in range(sym_count):
        (name_off, section, value, size, kind,
         binding, flags) = struct.unpack_from(
            "<IIQQHHI", symbol_blob, 24 + index * 32)
        name = _string_at(strings, name_off, f"{owner} symbol.tab entry {index}")
        require(kind in (1, 2, 3, 4),
                f"{owner} symbol.tab entry {name!r} has an invalid kind")
        require(binding in (1, 2, 3),
                f"{owner} symbol.tab entry {name!r} has an invalid binding")
        require(flags == 0,
                f"{owner} symbol.tab entry {name!r} has unknown flags")
        key = (name, section, value, size)
        require(expected[key] > 0,
                f"{owner} symbol.tab entry {name!r} has no matching symbol in "
                "root/manifest")
        expected[key] -= 1
    require(not any(expected.values()),
            f"{owner} symbol.tab is missing symbols present in root/manifest")


def _verify_spec_tables(archive, parsed: dict, strings: bytes,
                        member_sizes: dict[str, int]) -> None:
    kind = parsed["kind"]
    if kind == 2:
        for name in ("import.tab", "export.tab", "symbol.tab", "soname.tab"):
            require(name in member_sizes, f"CuDL is missing the {name} member")
        import_blob = archive.read_member("import.tab", verify=False)
        export_blob = archive.read_member("export.tab", verify=False)
        symbol_blob = archive.read_member("symbol.tab", verify=False)
        soname_blob = archive.read_member("soname.tab", verify=False)
        require(len(import_blob) >= 32 and len(export_blob) >= 24 and
                len(symbol_blob) >= 24 and len(soname_blob) == 24,
                "CuDL auxiliary table is truncated")
        imp_magic, imp_version, imp_entry, imp_count, lib_count, lib_off, \
            _flags, _r0, _r1 = struct.unpack_from("<IHHIIIIII", import_blob, 0)
        require(imp_magic == CUIM_MAGIC and imp_version == 1 and
                imp_entry == 32, "CuDL import.tab header is invalid")
        require(len(import_blob) >= lib_off + lib_count * 16,
                "CuDL import.tab library array is out of bounds")
        import_offset = culinker.align_up(lib_off + lib_count * 16, 8)
        require(import_offset + imp_count * 32 <= len(import_blob),
                "CuDL import.tab records are out of bounds")
        exp_magic, exp_version, exp_entry, exp_count, *_ = struct.unpack_from(
            "<IHHIIII", export_blob, 0)
        require(exp_magic == CUEP_MAGIC and exp_version == 1 and
                exp_entry == 32, "CuDL export.tab header is invalid")
        require(24 + exp_count * 32 <= len(export_blob),
                "CuDL export.tab records are out of bounds")
        sym_magic, sym_version, sym_entry, sym_count, *_ = struct.unpack_from(
            "<IHHIIII", symbol_blob, 0)
        require(sym_magic == CUSY_MAGIC and sym_version == 1 and
                sym_entry == 32, "CuDL symbol.tab header is invalid")
        require(24 + sym_count * 32 <= len(symbol_blob),
                "CuDL symbol.tab records are out of bounds")
        require(imp_count == len(parsed["imports"]),
                "CuDL import.tab count disagrees with root/manifest")
        require(exp_count == len(parsed["exports"]),
                "CuDL export.tab count disagrees with root/manifest")
        require(sym_count == len(parsed["symbols"]),
                "CuDL symbol.tab count disagrees with root/manifest")
        for index in range(lib_count):
            name_off, _lib_flags, _min_abi = struct.unpack_from(
                "<IIQ", import_blob, lib_off + index * 16)
            _string_at(strings, name_off, f"import.tab library {index}")
        for index in range(imp_count):
            (name_off, library, import_kind, binding, _imp_flags,
             _slot, _addend) = struct.unpack_from(
                "<IIHHIQQ", import_blob, import_offset + index * 32)
            name = _string_at(strings, name_off, f"import.tab entry {index}")
            require(library == 0xFFFFFFFF or library < lib_count,
                    f"import.tab entry {name!r} has an invalid library index")
            require(import_kind in (1, 2, 3) and binding in (1, 2),
                    f"import.tab entry {name!r} has invalid kind/binding")
        for index in range(exp_count):
            (name_off, symbol, _value, section, export_kind, binding,
             _exp_flags, reserved) = struct.unpack_from(
                "<IIQIHHII", export_blob, 24 + index * 32)
            name = _string_at(strings, name_off, f"export.tab entry {index}")
            require(symbol == 0xFFFFFFFF or symbol < sym_count,
                    f"export.tab entry {name!r} has an invalid symbol index")
            require(section == 0xFFFFFFFF or
                    section < len(parsed["segments"]),
                    f"export.tab entry {name!r} has an invalid section")
            require(export_kind in (1, 2, 3) and binding in (1, 2),
                    f"export.tab entry {name!r} has invalid kind/binding")
            require(reserved == 0,
                    f"export.tab entry {name!r} has a non-zero reserved field")
        _verify_spec_symbol_view(symbol_blob, sym_count, parsed["symbols"],
                                 strings, "CuDL")
        soname_magic, name_off, _version, _sflags, _sreserved = \
            struct.unpack_from("<IIQII", soname_blob, 0)
        require(soname_magic == CUSN_MAGIC, "CuDL soname.tab header is invalid")
        _string_at(strings, name_off, "soname")
        require("depend.tab" in member_sizes,
                "CuDL is missing the depend.tab member")
    elif kind == 3:
        require("object/object.tab" in member_sizes,
                "CuSL is missing object/object.tab")
        require("symbol.tab" in member_sizes, "CuSL is missing symbol.tab")
        object_blob = archive.read_member("object/object.tab", verify=False)
        symbol_blob = archive.read_member("symbol.tab", verify=False)
        require(len(object_blob) >= 24 and len(symbol_blob) >= 24,
                "CuSL object.tab/symbol.tab is truncated")
        obj_magic, obj_version, obj_entry, obj_count, *_ = struct.unpack_from(
            "<IHHIIII", object_blob, 0)
        require(obj_magic == CUOB_MAGIC and obj_version == 1 and
                obj_entry == 40, "CuSL object.tab header is invalid")
        require(24 + obj_count * 40 <= len(object_blob),
                "CuSL object.tab records are out of bounds")
        sym_magic, sym_version, sym_entry, sym_count, *_ = struct.unpack_from(
            "<IHHIIII", symbol_blob, 0)
        require(sym_magic == CUSY_MAGIC and sym_version == 1 and
                sym_entry == 32, "CuSL symbol.tab header is invalid")
        require(24 + sym_count * 32 <= len(symbol_blob),
                "CuSL symbol.tab records are out of bounds")
        require(obj_count == len(parsed["objects"]),
                "CuSL object.tab count disagrees with root/manifest")
        require(sym_count == len(parsed["symbols"]),
                "CuSL symbol.tab count disagrees with root/manifest")
        manifest_objects = {obj["name"]: obj for obj in parsed["objects"]}
        seen_object_names: set[str] = set()
        for index in range(obj_count):
            name_off, flags, offset, size, align, symbol_start, symbol_count, \
                reserved = struct.unpack_from(
                    "<IIQQIIII", object_blob, 24 + index * 40)
            name = _string_at(strings, name_off, f"object.tab entry {index}")
            require(name in member_sizes,
                    f"object.tab references missing member {name!r}")
            require(size == member_sizes[name],
                    f"object.tab size for {name!r} disagrees with the member")
            require(offset == 0 and reserved == 0,
                    f"object.tab entry {name!r} has non-zero reserved fields")
            require(is_power_of_two(align) and align >= 8,
                    f"object.tab entry {name!r} has invalid alignment")
            require(symbol_start <= sym_count and
                    symbol_start + symbol_count <= sym_count,
                    f"object.tab entry {name!r} symbol range is out of bounds")
            require(name not in seen_object_names,
                    f"object.tab has a duplicate entry for {name!r}")
            seen_object_names.add(name)
            manifest_obj = manifest_objects.get(name)
            require(manifest_obj is not None and
                    flags == manifest_obj["flags"] and
                    align == manifest_obj["align"],
                    f"object.tab entry {name!r} disagrees with root/manifest")
        _verify_spec_symbol_view(symbol_blob, sym_count, parsed["symbols"],
                                 strings, "CuSL")


def verify_file(path: Path) -> dict:
    """Re-open an MXA-wrapped Cu file and validate it completely."""
    try:
        with MxaReader(path) as archive:
            archive.verify()
            member_sizes = {member.path: member.size
                            for member in archive.members}
            for required in ("root/magic", "root/manifest", "root/strings"):
                require(required in member_sizes,
                        f"missing required member {required}")
            magic = archive.read_member("root/magic", verify=False)
            manifest = archive.read_member("root/manifest", verify=False)
            strings = archive.read_member("root/strings", verify=False)
            parsed_magic = _parse_magic(magic)
            parsed = _parse_manifest(manifest, parsed_magic, strings,
                                     member_sizes)
            if parsed["kind"] == 1:
                require(parsed["segments"], "CuEx has no segments")
                require(parsed_magic["entry_segment"] != 0xFFFFFFFF,
                        "CuEx has no entry segment")
                segment_index = parsed_magic["entry_segment"]
                require(segment_index < len(parsed["segments"]),
                        "CuEx entry segment is out of bounds")
                entry_segment = parsed["segments"][segment_index]
                require(entry_segment["flags"] & SEG_EXEC,
                        "CuEx entry segment is not executable")
                require(parsed_magic["entry_offset"] < entry_segment["mem_size"],
                        "CuEx entry offset lies outside the entry segment")
            elif parsed["kind"] == 2:
                require(parsed_magic["entry_segment"] == 0xFFFFFFFF or
                        parsed_magic["entry_segment"] < len(parsed["segments"]),
                        "CuDL entry segment is out of bounds")
                _verify_spec_tables(archive, parsed, strings, member_sizes)
            elif parsed["kind"] == 3:
                require(parsed_magic["entry_segment"] == 0xFFFFFFFF,
                        "CuSL must not have an entry segment")
                require(parsed["objects"], "CuSL has no objects")
                _verify_spec_tables(archive, parsed, strings, member_sizes)
            entry = 0
            if (parsed_magic["entry_segment"] != 0xFFFFFFFF and
                    parsed_magic["entry_segment"] < len(parsed["segments"])):
                entry = (parsed["segments"][parsed_magic["entry_segment"]]["vaddr"] +
                         parsed_magic["entry_offset"])
            return {
                "kind": parsed["kind"],
                "kind_name": kind_name(parsed["kind"]),
                "arch": parsed_magic["arch"],
                "sys": parsed_magic["sys"],
                "entry": entry,
                "entry_segment": parsed_magic["entry_segment"],
                "entry_offset": parsed_magic["entry_offset"],
                "segments": len(parsed["segments"]),
                "objects": len(parsed["objects"]),
                "symbols": len(parsed["symbols"]),
                "imports": len(parsed["imports"]),
                "exports": len(parsed["exports"]),
                "relocs": len(parsed["relocs"]),
                "members": len(member_sizes),
                "manifest": "ok",
            }
    except MxaError as exc:
        raise BinaryCastError(f"{path}: MXA verification failed: {exc}")


def inspect_mxa(path: Path) -> dict:
    """Parse an MXA-wrapped Cu container without hash verification."""
    try:
        with MxaReader(path) as archive:
            member_sizes = {member.path: member.size
                            for member in archive.members}
            for required in ("root/magic", "root/manifest", "root/strings"):
                require(required in member_sizes,
                        f"missing required member {required}")
            magic = archive.read_member("root/magic", verify=False)
            manifest = archive.read_member("root/manifest", verify=False)
            strings = archive.read_member("root/strings", verify=False)
            parsed_magic = _parse_magic(magic)
            parsed = _parse_manifest(manifest, parsed_magic, strings,
                                     member_sizes)
            entry = 0
            if (parsed_magic["entry_segment"] != 0xFFFFFFFF and
                    parsed_magic["entry_segment"] < len(parsed["segments"])):
                entry = (parsed["segments"][parsed_magic["entry_segment"]]["vaddr"] +
                         parsed_magic["entry_offset"])
            return {
                "format": "mxa",
                "kind": parsed["kind"],
                "kind_name": kind_name(parsed["kind"]),
                "arch": parsed_magic["arch"],
                "sys": parsed_magic["sys"],
                "entry": entry,
                "entry_segment": parsed_magic["entry_segment"],
                "entry_offset": parsed_magic["entry_offset"],
                "segments": len(parsed["segments"]),
                "objects": len(parsed["objects"]),
                "symbols": len(parsed["symbols"]),
                "imports": len(parsed["imports"]),
                "exports": len(parsed["exports"]),
                "relocs": len(parsed["relocs"]),
                "members": len(member_sizes),
            }
    except MxaError as exc:
        raise BinaryCastError(f"{path}: cannot read MXA container: {exc}")


# ---------------------------------------------------------------------------
# Passthrough / rewrap
# ---------------------------------------------------------------------------


def rewrap_mxa(path: Path, target_kind: str, arch: int | None,
               sys: int | None, entry: str | None,
               created: str | None = None) -> tuple[bytes, dict]:
    """Copy an existing MXA CuEx/CuDL/CuSL, optionally updating magic fields."""
    target_number = {"cuex": 1, "cudl": 2, "cusl": 3}[target_kind]
    verify_file(path)
    require(arch is None or arch in ARCH_NAMES, f"invalid arch value {arch}")
    require(sys is None or sys in SYS_NAMES, f"invalid sys value {sys}")
    try:
        with MxaReader(path) as archive:
            members = {member.path: archive.read_member(member.path)
                       for member in archive.members}
    except MxaError as exc:
        raise BinaryCastError(f"{path}: MXA verification failed: {exc}")
    for required in ("root/magic", "root/manifest", "root/strings"):
        require(required in members, f"{path}: missing member {required}")
    parsed_magic = _parse_magic(members["root/magic"])
    require(parsed_magic["kind"] == target_number,
            f"{path}: container is {kind_name(parsed_magic['kind']).upper()}, "
            f"not {target_kind.upper()}; incompatible passthrough")
    strings = members["root/strings"]
    parsed = _parse_manifest(members["root/manifest"], parsed_magic, strings,
                             {name: len(data) for name, data in members.items()})

    new_arch = parsed_magic["arch"] if arch is None else arch
    new_sys = parsed_magic["sys"] if sys is None else sys
    entry_segment = parsed_magic["entry_segment"]
    entry_offset = parsed_magic["entry_offset"]
    if entry is not None:
        require(target_number != 3, "CuSL has no entry point")
        by_name = {symbol["name"]: symbol for symbol in parsed["symbols"]}
        found = None
        if entry in by_name:
            symbol = by_name[entry]
            if symbol["segment"] != 0xFFFFFFFF:
                found = (symbol["segment"], symbol["value"])
        else:
            value = parse_int(entry, "--entry")
            for segment_index, segment in enumerate(parsed["segments"]):
                if segment["vaddr"] <= value < segment["vaddr"] + segment["mem_size"]:
                    found = (segment_index, value - segment["vaddr"])
                    break
        require(found is not None, f"{path}: --entry {entry!r} does not resolve")
        entry_segment, entry_offset = found
        require(parsed["segments"][entry_segment]["flags"] & SEG_EXEC,
                f"{path}: entry segment is not executable")

    members["root/magic"] = pack_magic(
        target_number, len(members["root/manifest"]), len(strings),
        entry_segment, entry_offset, new_arch, new_sys,
        parsed_magic["flags"])
    if created is None:
        from .common import resolve_timestamp
        created = resolve_timestamp()
    blob = build_archive(
        members,
        compression="none",
        block_size=64 * 1024,
        created=created,
        tool=TOOL_ID,
        canonical=True,
    )
    return blob, {
        "kind": target_number,
        "arch": new_arch,
        "sys": new_sys,
        "entry_segment": entry_segment,
        "entry_offset": entry_offset,
        "members": len(members),
    }
