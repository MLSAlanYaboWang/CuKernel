#!/usr/bin/env python3
"""CuPack/CuKM/CuMB reference tool for CuKernel Beta v1.

The kernel loader and this writer share one fixed-layout module profile:

    CuKmHeader 256 B | TOC 64 B entries | string table | aligned members

`km` turns an ELF64 ET_EXEC linked at a fixed slot into a CuKM.  `bundle`
packs CuKMs into the CuMB image embedded in the kernel.  `verify` re-opens
the output and checks every structural rule the kernel enforces.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import struct
import sys
from pathlib import Path

KM_MAGIC = b"CUKM\0\0\0\0"
MB_MAGIC = b"CuMB"
KM_HEADER_SIZE = 256
KM_TOC_ENTRY_SIZE = 64
KM_KIND = 4
KM_FORMAT_MAJOR = 1
KM_FORMAT_MINOR = 0
KM_HEADER_FLAG_KERNEL = 0x0004
MB_HEADER_SIZE = 128
MB_ENTRY_SIZE = 128
SLOT_BASE = 0xFFFFFFFFD0000000
SLOT_SIZE = 8 * 1024 * 1024
SLOT_COUNT = 32
MAX_SEGMENTS = 16

SEG_READ = 1
SEG_WRITE = 2
SEG_EXEC = 4
SEG_BSS = 8

CAPABILITIES = {
    "log": 1 << 0,
    "console": 1 << 1,
    "memory": 1 << 2,
    "device": 1 << 3,
    "irq": 1 << 4,
    "mmio": 1 << 5,
    "driver": 1 << 25,
    "dma": 1 << 6,
    "disk": 1 << 7,
    "fs": 1 << 8,
    "net": 1 << 9,
    "thread": 1 << 10,
    "process": 1 << 11,
    "bridge": 1 << 12,
    "loader": 1 << 13,
    "snapshot": 1 << 14,
    "power": 1 << 15,
    "setting": 1 << 16,
    "drive": 1 << 17,
    "monitor": 1 << 18,
    "locker": 1 << 19,
    "test": 1 << 20,
    "module": 1 << 21,
    "time": 1 << 22,
    "phys": 1 << 23,
    "vmm": 1 << 24,
}


def align_up(value: int, alignment: int) -> int:
    return (value + alignment - 1) & ~(alignment - 1)


def sha256(data: bytes) -> bytes:
    return hashlib.sha256(data).digest()


def parse_capabilities(values: list[str]) -> int:
    mask = 0
    for value in values:
        if value in CAPABILITIES:
            mask |= CAPABILITIES[value]
        else:
            mask |= int(value, 0)
    return mask


class FormatError(Exception):
    pass


def require(condition: bool, message: str) -> None:
    if not condition:
        raise FormatError(message)


def read_elf_segments(path: Path, slot: int) -> tuple[int, list[dict]]:
    data = path.read_bytes()
    require(len(data) >= 64, "ELF is too small")
    require(data[:4] == b"\x7fELF", "not an ELF file")
    require(data[4] == 2, "ELF is not 64-bit")
    require(data[5] == 1, "ELF is not little-endian")
    e_entry = struct.unpack_from("<Q", data, 24)[0]
    e_phoff = struct.unpack_from("<Q", data, 32)[0]
    e_phentsize = struct.unpack_from("<H", data, 54)[0]
    e_phnum = struct.unpack_from("<H", data, 56)[0]
    require(e_phentsize == 56, f"unexpected ELF program-header size {e_phentsize}")
    require(e_phoff + e_phnum * e_phentsize <= len(data), "program headers out of bounds")

    slot_base = SLOT_BASE + slot * SLOT_SIZE
    slot_end = slot_base + SLOT_SIZE
    segments = []
    for index in range(e_phnum):
        offset = e_phoff + index * e_phentsize
        p_type, p_flags = struct.unpack_from("<II", data, offset)
        p_offset, p_vaddr, _p_paddr, p_filesz, p_memsz, p_align = struct.unpack_from(
            "<QQQQQQ", data, offset + 8
        )
        if p_type != 1 or p_memsz == 0:
            continue
        require(p_vaddr >= slot_base, f"segment {index} below slot base")
        require(p_vaddr + p_memsz <= slot_end, f"segment {index} leaves its slot")
        require(p_offset + p_filesz <= len(data), f"segment {index} file data out of bounds")
        require(p_filesz <= p_memsz, f"segment {index} filesz > memsz")
        write = bool(p_flags & 2)
        execute = bool(p_flags & 1)
        require(not (write and execute), f"segment {index} is W+X")
        flags = 0
        if p_flags & 4:
            flags |= SEG_READ
        if write:
            flags |= SEG_WRITE
        if execute:
            flags |= SEG_EXEC
        if p_filesz < p_memsz:
            flags |= SEG_BSS
        segments.append({
            "flags": flags,
            "vaddr": p_vaddr,
            "file_size": p_filesz,
            "mem_size": p_memsz,
            "align": p_align or 4096,
            "data": data[p_offset:p_offset + p_filesz],
        })
    require(segments, "ELF has no loadable segments")
    require(len(segments) <= MAX_SEGMENTS, "too many loadable segments")
    segments.sort(key=lambda item: item["vaddr"])
    for previous, current in zip(segments, segments[1:]):
        require(previous["vaddr"] + previous["mem_size"] <= current["vaddr"],
                "segments overlap")
    require(any(segment["flags"] & SEG_EXEC for segment in segments),
            "no executable segment")
    return e_entry, segments


def build_string_table(names: list[str]) -> tuple[bytes, dict[str, int]]:
    table = bytearray()
    offsets: dict[str, int] = {}
    for name in names:
        require(name and "\x00" not in name, "invalid member name")
        if name in offsets:
            continue
        offsets[name] = len(table)
        table += name.encode("utf-8") + b"\x00"
    return bytes(table), offsets


def pack_km_header(file_size: int, toc_count: int, string_offset: int,
                   string_size: int, data_offset: int, entry: int,
                   image_base: int, build_id: bytes) -> bytearray:
    header = bytearray(KM_HEADER_SIZE)
    header[0:8] = KM_MAGIC
    struct.pack_into("<HHHH", header, 8, KM_FORMAT_MAJOR, KM_FORMAT_MINOR,
                     KM_KIND, KM_HEADER_SIZE)
    struct.pack_into("<III", header, 16, KM_HEADER_FLAG_KERNEL, 1, 0)
    struct.pack_into("<I", header, 28, 0)
    struct.pack_into("<QQI", header, 32, file_size, KM_HEADER_SIZE, toc_count)
    struct.pack_into("<HH", header, 52, KM_TOC_ENTRY_SIZE, 0)
    struct.pack_into("<QQQ", header, 56, string_offset, string_size, data_offset)
    struct.pack_into("<QQ", header, 80, entry, image_base)
    header[96:112] = build_id[:16].ljust(16, b"\x00")
    struct.pack_into("<QQ", header, 144, 0, 0)
    header[112:144] = b"\x00" * 32
    header[112:144] = sha256(bytes(header))
    return header


def build_km(args: argparse.Namespace) -> int:
    slot = args.slot
    require(0 <= slot < SLOT_COUNT, "slot outside module window")
    entry, segments = read_elf_segments(args.elf, slot)
    slot_base = SLOT_BASE + slot * SLOT_SIZE
    require(entry != 0, "ELF entry point is zero")
    require(any(segment["vaddr"] <= entry < segment["vaddr"] + segment["mem_size"]
                and segment["flags"] & SEG_EXEC for segment in segments),
            "entry point is not in an executable segment")

    capabilities = parse_capabilities(args.capability)
    build_id = sha256(f"{args.name}:{args.module_version}:{slot}:{args.kernel_abi}".encode())[:16]

    member_names = ["module.tab", "capability.tab", "binary/binary.tab"]
    member_names += [f"binary/seg{index}.bin" for index in range(len(segments))]
    member_names += [args.name, args.module_version, args.entry]
    strings, string_offsets = build_string_table(member_names)

    module_tab = bytearray(80)
    struct.pack_into("<IHH", module_tab, 0, 0x444D5543, 1, 0)
    struct.pack_into("<IIIIIIIIII", module_tab, 8,
                     string_offsets[args.name], string_offsets[args.module_version],
                     0, 0, 0,
                     string_offsets[args.entry], 0, 0, 0, 0)
    struct.pack_into("<QQ", module_tab, 48, args.kernel_abi, 0)
    module_tab[64:80] = b"\x00" * 16

    capability_tab = bytearray(32)
    struct.pack_into("<IHH", capability_tab, 0, 0x50435543, 1, 0)
    struct.pack_into("<Q", capability_tab, 8, capabilities)
    capability_tab[16:32] = b"\x00" * 16

    binary_tab = bytearray(16 + len(segments) * 40)
    struct.pack_into("<IHHII", binary_tab, 0, 0x54425543, 1, len(segments), 40, 0)
    for index, segment in enumerate(segments):
        offset = 16 + index * 40
        struct.pack_into("<IIQQQQ", binary_tab, offset,
                         segment["flags"],
                         string_offsets[f"binary/seg{index}.bin"],
                         segment["vaddr"], segment["file_size"],
                         segment["mem_size"], segment["align"])

    members = {
        "module.tab": bytes(module_tab),
        "capability.tab": bytes(capability_tab),
        "binary/binary.tab": bytes(binary_tab),
    }
    for index, segment in enumerate(segments):
        members[f"binary/seg{index}.bin"] = segment["data"]

    toc_names = sorted(members)
    string_offset = KM_HEADER_SIZE + len(toc_names) * KM_TOC_ENTRY_SIZE
    data_offset = align_up(string_offset + len(strings), 8)
    cursor = data_offset
    toc_records = []
    payload = bytearray()
    for name in toc_names:
        cursor = align_up(cursor, 16)
        if cursor > data_offset + len(payload):
            payload += b"\x00" * (cursor - (data_offset + len(payload)))
        offset = cursor
        body = members[name]
        payload += body
        cursor += len(body)
        toc_records.append((name, offset, len(body)))

    file_size = data_offset + len(payload)
    header = pack_km_header(file_size, len(toc_names), string_offset,
                            len(strings), data_offset, entry, slot_base, build_id)
    output = bytearray(header)
    for name, offset, size in toc_records:
        record = bytearray(KM_TOC_ENTRY_SIZE)
        struct.pack_into("<IHH", record, 0, string_offsets[name], len(name), 0)
        struct.pack_into("<QQQ", record, 8, offset, size, size)
        struct.pack_into("<IIIII", record, 32, 0, 16, 0, 0, 0)
        output += record
    output += strings
    output += b"\x00" * (data_offset - len(output))
    output += payload
    require(len(output) == file_size, "internal size mismatch")
    args.output.write_bytes(output)
    print(f"[cutool] {args.name}: {len(segments)} segment(s), {file_size} bytes -> {args.output}")
    verify_km(bytes(output))
    return 0


def build_bundle(args: argparse.Namespace) -> int:
    manifest = json.loads(args.manifest.read_text(encoding="utf-8"))
    modules = manifest.get("modules", [])
    require(modules, "bundle manifest has no modules")
    require(len(modules) <= SLOT_COUNT, "too many modules for the slot window")
    headers = bytearray(MB_HEADER_SIZE)
    entries = bytearray(len(modules) * MB_ENTRY_SIZE)
    body = bytearray()
    cursor = MB_HEADER_SIZE + len(entries)
    used_slots = set()
    for index, module in enumerate(modules):
        name = module["name"]
        encoded = name.encode("utf-8")
        require(0 < len(encoded) < 48, f"module name too long: {name}")
        slot = int(module["slot"])
        require(0 <= slot < SLOT_COUNT, f"{name}: slot outside window")
        require(slot not in used_slots, f"{name}: duplicate slot {slot}")
        used_slots.add(slot)
        path = (args.manifest.parent / module["file"]).resolve()
        blob = path.read_bytes()
        verify_km(blob)
        cursor = align_up(cursor, 16)
        if len(body) < cursor - (MB_HEADER_SIZE + len(entries)):
            body += b"\x00" * (cursor - (MB_HEADER_SIZE + len(entries)) - len(body))
        offset = cursor
        body += blob
        cursor += len(blob)
        flags = 1 if module.get("required", True) else 2
        entry = bytearray(MB_ENTRY_SIZE)
        struct.pack_into("<48sIIQQ32s24s", entry, 0, encoded,
                         flags, slot, offset, len(blob), sha256(blob),
                         b"\x00" * 24)
        entries[index * MB_ENTRY_SIZE:(index + 1) * MB_ENTRY_SIZE] = entry

    total_size = MB_HEADER_SIZE + len(entries) + len(body)
    struct.pack_into("<4sHHIIIQQ92s", headers, 0, MB_MAGIC, 1, MB_HEADER_SIZE,
                     0, len(modules), MB_ENTRY_SIZE, MB_HEADER_SIZE, total_size,
                     b"\x00" * 92)
    output = headers + entries + body
    require(len(output) == total_size, "internal bundle size mismatch")
    args.output.write_bytes(output)
    print(f"[cutool] bundle: {len(modules)} module(s), {len(output)} bytes -> {args.output}")
    verify_bundle(bytes(output))
    return 0


def parse_km_header(blob: bytes) -> dict:
    require(len(blob) >= KM_HEADER_SIZE, "CuKM is smaller than its header")
    require(blob[0:8] == KM_MAGIC, "bad CuKM magic")
    (format_major, format_minor, kind, header_size) = struct.unpack_from("<HHHH", blob, 8)
    require(format_major == KM_FORMAT_MAJOR and format_minor == KM_FORMAT_MINOR,
            "unsupported CuKM format version")
    require(kind == KM_KIND, "not a CuKM")
    require(header_size == KM_HEADER_SIZE, "bad CuKM header size")
    (flags, abi_major, abi_minor, _reserved) = struct.unpack_from("<IIII", blob, 16)
    (file_size, toc_offset, toc_count) = struct.unpack_from("<QQI", blob, 32)
    (toc_entry_size, _toc_reserved) = struct.unpack_from("<HH", blob, 52)
    (string_offset, string_size, data_offset) = struct.unpack_from("<QQQ", blob, 56)
    entry, image_base = struct.unpack_from("<QQ", blob, 80)
    digest = blob[112:144]
    require(file_size == len(blob), "CuKM file_size does not match the file")
    require(toc_offset == KM_HEADER_SIZE, "CuKM TOC is not at offset 256")
    require(toc_entry_size == KM_TOC_ENTRY_SIZE, "bad CuKM TOC entry size")
    require(toc_offset + toc_count * toc_entry_size <= len(blob), "TOC out of bounds")
    require(string_offset >= toc_offset + toc_count * toc_entry_size,
            "string table overlaps TOC")
    require(string_offset + string_size <= len(blob), "string table out of bounds")
    require(data_offset >= string_offset + string_size, "data overlaps string table")
    require(data_offset <= len(blob), "data offset out of bounds")
    check = bytearray(blob[:KM_HEADER_SIZE])
    check[112:144] = b"\x00" * 32
    require(sha256(bytes(check)) == digest, "CuKM header digest mismatch")
    require(flags & KM_HEADER_FLAG_KERNEL, "CuKM lacks the KERNEL flag")
    return {
        "flags": flags,
        "abi_major": abi_major,
        "abi_minor": abi_minor,
        "toc_count": toc_count,
        "toc_offset": toc_offset,
        "toc_entry_size": toc_entry_size,
        "string_offset": string_offset,
        "string_size": string_size,
        "data_offset": data_offset,
        "entry": entry,
        "image_base": image_base,
    }


def read_km_toc(blob: bytes, header: dict) -> dict[str, dict]:
    entries = {}
    names = []
    for index in range(header["toc_count"]):
        offset = header["toc_offset"] + index * header["toc_entry_size"]
        (name_offset, name_length, _flags) = struct.unpack_from("<IHH", blob, offset)
        (member_offset, stored_size, logical_size) = struct.unpack_from("<QQQ", blob, offset + 8)
        compression, alignment = struct.unpack_from("<II", blob, offset + 32)
        require(compression == 0, "compressed members are not supported")
        require(alignment == 0 or (alignment & (alignment - 1)) == 0,
                "member alignment is not a power of two")
        require(name_offset + name_length <= header["string_size"],
                "member name out of bounds")
        raw = blob[header["string_offset"] + name_offset:
                   header["string_offset"] + name_offset + name_length]
        require(b"\x00" not in raw, "member name contains NUL")
        name = raw.decode("utf-8")
        require(name and name not in entries, f"duplicate member {name}")
        require(member_offset >= header["data_offset"], f"{name}: member before data area")
        require(member_offset + stored_size <= len(blob), f"{name}: member out of bounds")
        require(stored_size == logical_size, f"{name}: compression mismatch")
        entries[name] = {
            "offset": member_offset,
            "size": stored_size,
            "alignment": alignment or 8,
        }
        names.append(name)
    require(names == sorted(names), "CuKM TOC names are not sorted")
    return entries


def verify_km(blob: bytes) -> dict:
    header = parse_km_header(blob)
    toc = read_km_toc(blob, header)
    for required in ("module.tab", "capability.tab", "binary/binary.tab"):
        require(required in toc, f"missing required member {required}")
    module_tab = blob[toc["module.tab"]["offset"]:
                      toc["module.tab"]["offset"] + toc["module.tab"]["size"]]
    require(len(module_tab) >= 80, "module.tab is too small")
    magic, _version, _flags = struct.unpack_from("<IHH", module_tab, 0)
    require(magic == 0x444D5543, "module.tab magic mismatch")
    kernel_abi = struct.unpack_from("<Q", module_tab, 48)[0]
    require(kernel_abi == 1, f"unsupported kernel_abi {kernel_abi}")
    capability = blob[toc["capability.tab"]["offset"]:
                      toc["capability.tab"]["offset"] + toc["capability.tab"]["size"]]
    require(len(capability) >= 32, "capability.tab is too small")
    require(struct.unpack_from("<I", capability, 0)[0] == 0x50435543,
            "capability.tab magic mismatch")
    binary = blob[toc["binary/binary.tab"]["offset"]:
                  toc["binary/binary.tab"]["offset"] + toc["binary/binary.tab"]["size"]]
    require(len(binary) >= 16, "binary.tab is too small")
    (bt_magic, _bt_version, count, entry_size, _reserved) = struct.unpack_from("<IHHII", binary, 0)
    require(bt_magic == 0x54425543, "binary.tab magic mismatch")
    require(entry_size == 40, "binary.tab entry size mismatch")
    require(16 + count * entry_size <= len(binary), "binary.tab records out of bounds")
    ranges = []
    for index in range(count):
        offset = 16 + index * entry_size
        (flags, name_offset, vaddr, file_size, mem_size, align) = struct.unpack_from(
            "<IIQQQQ", binary, offset
        )
        require(flags & (SEG_READ | SEG_WRITE | SEG_EXEC), f"segment {index} has no permission")
        require(not (flags & SEG_WRITE and flags & SEG_EXEC), f"segment {index} is W+X")
        require(file_size <= mem_size, f"segment {index} filesz > memsz")
        require(vaddr >= header["image_base"] and
                vaddr + mem_size <= header["image_base"] + SLOT_SIZE,
                f"segment {index} outside its slot")
        require(name_offset < header["string_size"], f"segment {index} name out of bounds")
        member_name = blob[header["string_offset"] + name_offset:
                           header["string_offset"] + name_offset + 64].split(b"\x00", 1)[0].decode()
        require(member_name in toc, f"segment {index} member {member_name} is missing")
        member = toc[member_name]
        require(member["size"] == file_size,
                f"segment {index} member size mismatch")
        ranges.append((vaddr, vaddr + mem_size))
    ranges.sort()
    for previous, current in zip(ranges, ranges[1:]):
        require(previous[1] <= current[0], "CuKM segments overlap")
    require(any(header["image_base"] <= header["entry"] < header["image_base"] + SLOT_SIZE
                for _start, _end in ranges), "entry point outside the slot")
    return header


def verify_bundle(blob: bytes) -> dict:
    require(len(blob) >= MB_HEADER_SIZE, "CuMB is smaller than its header")
    magic, version, header_size, _flags, count, entry_size, toc_offset, total_size = \
        struct.unpack_from("<4sHHIIIQQ", blob, 0)
    require(magic == MB_MAGIC, "bad CuMB magic")
    require(version == 1 and header_size == MB_HEADER_SIZE, "unsupported CuMB version")
    require(entry_size == MB_ENTRY_SIZE and toc_offset == MB_HEADER_SIZE,
            "bad CuMB table layout")
    require(total_size == len(blob), "CuMB total_size does not match the file")
    require(toc_offset + count * entry_size <= len(blob), "CuMB table out of bounds")
    names = []
    slots = set()
    ranges = []
    for index in range(count):
        offset = toc_offset + index * entry_size
        raw_name, flags, slot, image_offset, image_size, digest, _reserved = \
            struct.unpack_from("<48sIIQQ32s24s", blob, offset)
        name = raw_name.split(b"\x00", 1)[0].decode("utf-8")
        require(name, "empty CuMB module name")
        require(name not in names, f"duplicate CuMB module name {name}")
        names.append(name)
        require(slot < SLOT_COUNT and slot not in slots, f"{name}: bad/duplicate slot")
        slots.add(slot)
        require(flags in (1, 2), f"{name}: bad entry flags")
        require(image_offset >= toc_offset + count * entry_size,
                f"{name}: image overlaps the table")
        require(image_offset + image_size <= len(blob), f"{name}: image out of bounds")
        image = blob[image_offset:image_offset + image_size]
        require(sha256(image) == digest, f"{name}: image hash mismatch")
        header = verify_km(image)
        require(header["image_base"] == SLOT_BASE + slot * SLOT_SIZE,
                f"{name}: CuKM image_base does not match its slot")
        ranges.append((image_offset, image_offset + image_size))
    ranges.sort()
    for previous, current in zip(ranges, ranges[1:]):
        require(previous[1] <= current[0], "CuMB images overlap")
    return {"count": count, "names": names}


def command_km(args: argparse.Namespace) -> int:
    return build_km(args)


def command_bundle(args: argparse.Namespace) -> int:
    return build_bundle(args)


def command_verify(args: argparse.Namespace) -> int:
    blob = args.file.read_bytes()
    if blob[:4] == MB_MAGIC:
        result = verify_bundle(blob)
        print(f"[cutool] CuMB OK: {result['count']} module(s): {', '.join(result['names'])}")
    elif blob[:8] == KM_MAGIC:
        header = verify_km(blob)
        print(f"[cutool] CuKM OK: slot base 0x{header['image_base']:x}, "
              f"entry 0x{header['entry']:x}, {header['toc_count']} member(s)")
    else:
        raise FormatError("unknown container magic")
    return 0


def command_info(args: argparse.Namespace) -> int:
    blob = args.file.read_bytes()
    if blob[:4] == MB_MAGIC:
        result = verify_bundle(blob)
        print(json.dumps(result, indent=2))
        return 0
    if blob[:8] == KM_MAGIC:
        header = parse_km_header(blob)
        toc = read_km_toc(blob, header)
        print(json.dumps({
            "kind": "CuKM",
            "image_base": f"0x{header['image_base']:x}",
            "entry": f"0x{header['entry']:x}",
            "members": {name: entry["size"] for name, entry in toc.items()},
        }, indent=2))
        return 0
    raise FormatError("unknown container magic")


def main() -> int:
    parser = argparse.ArgumentParser(description="CuKernel CuPack/CuKM/CuMB tool")
    sub = parser.add_subparsers(dest="command", required=True)

    km = sub.add_parser("km", help="pack an ELF64 ET_EXEC into a CuKM")
    km.add_argument("elf", type=Path)
    km.add_argument("-o", "--output", type=Path, required=True)
    km.add_argument("--name", required=True)
    km.add_argument("--module-version", default="0.1.0")
    km.add_argument("--slot", type=int, required=True)
    km.add_argument("--kernel-abi", type=int, default=1)
    km.add_argument("--entry", default="cu_module_load")
    km.add_argument("--capability", action="append", default=[])
    km.set_defaults(func=command_km)

    bundle = sub.add_parser("bundle", help="pack CuKMs into a CuMB")
    bundle.add_argument("--manifest", type=Path, required=True)
    bundle.add_argument("-o", "--output", type=Path, required=True)
    bundle.set_defaults(func=command_bundle)

    verify = sub.add_parser("verify", help="validate a CuKM or CuMB")
    verify.add_argument("file", type=Path)
    verify.set_defaults(func=command_verify)

    info = sub.add_parser("info", help="print a CuKM or CuMB summary")
    info.add_argument("file", type=Path)
    info.set_defaults(func=command_info)

    args = parser.parse_args()
    try:
        return args.func(args)
    except (FormatError, OSError, ValueError, KeyError) as error:
        print(f"cutool: {error}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
