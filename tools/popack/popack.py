#!/usr/bin/env python3
"""PoEx/PoDL package writer and validator.

A PoEx is an executable package: an entry CuEx/PoEx plus optional nested
PoEx/PoDL members.  A PoDL is a library package with no entry.  Members are
raw MXA CuEx images or nested Po containers; each member carries SHA-256.

PoDL v1 packages CuEx library images linked at fixed user virtual bases.  The
kernel maps every member into the same user address space; the entry image is
pre-linked against those bases.  Dynamic symbol/relocation binding (CuDL) is a
later loader milestone.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import struct
import sys
from pathlib import Path

HEADER_SIZE = 128
MEMBER_SIZE = 128
MAX_MEMBERS = 16
KIND_POEX = 1
KIND_PODL = 2
MEMBER_CUEX = 1
MEMBER_PODL = 4
MEMBER_POEX = 3
MXA_MAGIC = b"MXA\0\0\0\0\0"


class FormatError(Exception):
    pass


def align_up(value: int, alignment: int) -> int:
    return (value + alignment - 1) & ~(alignment - 1)


def sha256(data: bytes) -> bytes:
    return hashlib.sha256(data).digest()


def require(condition: bool, message: str) -> None:
    if not condition:
        raise FormatError(message)


def member_kind(blob: bytes) -> int:
    if blob[:8] == MXA_MAGIC:
        return MEMBER_CUEX
    if blob[:4] == b"PoEx":
        return MEMBER_POEX
    if blob[:4] == b"PoDL":
        return MEMBER_PODL
    raise FormatError("member is not an MXA CuEx or nested Po container")


def verify_po(blob: bytes) -> dict:
    require(len(blob) >= HEADER_SIZE, "Po container is smaller than its header")
    magic, version, kind, header_size, count, flags, entry = struct.unpack_from(
        "<4sHHHHII", blob, 0
    )
    total_size, table_offset = struct.unpack_from("<QQ", blob, 20)
    require(magic in (b"PoEx", b"PoDL"), "bad Po magic")
    require(version == 1 and header_size == HEADER_SIZE, "unsupported Po version")
    require(kind in (KIND_POEX, KIND_PODL), "bad Po kind")
    require((magic == b"PoEx") == (kind == KIND_POEX), "Po kind/magic mismatch")
    require(total_size == len(blob), "Po total_size mismatch")
    require(table_offset == HEADER_SIZE, "bad Po member table offset")
    require(0 < count <= MAX_MEMBERS, "bad Po member count")
    table_end = HEADER_SIZE + count * MEMBER_SIZE
    require(table_end <= len(blob), "Po member table out of bounds")
    if kind == KIND_POEX:
        require(entry < count, "PoEx entry index out of range")
    else:
        require(entry == 0xFFFFFFFF, "PoDL must not have an entry")
    names = []
    ranges = []
    for index in range(count):
        offset = table_offset + index * MEMBER_SIZE
        raw_name, mkind, mflags, _reserved, moffset, msize, image_base, digest, _r = \
            struct.unpack_from("<48sHHIQQQ32s16s", blob, offset)
        name = raw_name.split(b"\x00", 1)[0].decode("utf-8")
        require(name and name not in names, "empty or duplicate Po member name")
        names.append(name)
        require(mkind in (MEMBER_CUEX, MEMBER_PODL, MEMBER_POEX), "bad member kind")
        require(mflags <= 1, "bad member flags")
        require(moffset >= table_end and moffset % 16 == 0, "bad member offset")
        require(msize != 0 and moffset + msize <= len(blob), "member out of bounds")
        data = blob[moffset:moffset + msize]
        require(sha256(data) == digest, f"{name}: member hash mismatch")
        detected = member_kind(data)
        require(detected == mkind, f"{name}: member kind/magic mismatch")
        ranges.append((moffset, moffset + msize))
    ranges.sort()
    for previous, current in zip(ranges, ranges[1:]):
        require(previous[1] <= current[0], "Po members overlap")
    if kind == KIND_POEX:
        entry_kind = struct.unpack_from("<H", blob, table_offset + entry * MEMBER_SIZE + 48)[0]
        require(entry_kind in (MEMBER_CUEX, MEMBER_POEX),
                "PoEx entry must be CuEx or PoEx")
    return {"kind": "PoEx" if kind == KIND_POEX else "PoDL",
            "members": names, "entry": names[entry] if kind == KIND_POEX else None}


def command_pack(args: argparse.Namespace) -> int:
    kind = KIND_POEX if args.kind == "poex" else KIND_PODL
    magic = b"PoEx" if kind == KIND_POEX else b"PoDL"
    members = []
    for text in args.member:
        require("=" in text, f"bad member specification: {text}")
        name, path_text = text.split("=", 1)
        path = Path(path_text).resolve()
        data = path.read_bytes()
        detected = member_kind(data)
        if kind == KIND_PODL and detected == MEMBER_POEX:
            raise FormatError("a PoDL cannot contain a PoEx member")
        members.append({"name": name, "path": path, "data": data,
                        "kind": detected, "image_base": 0})
    require(members, "at least one member is required")
    require(len(members) <= MAX_MEMBERS, "too many members")

    if kind == KIND_POEX:
        require(args.entry is not None, "PoEx requires --entry NAME")
        entry_index = next((i for i, m in enumerate(members)
                            if m["name"] == args.entry), None)
        require(entry_index is not None, f"entry member not found: {args.entry}")
        require(members[entry_index]["kind"] in (MEMBER_CUEX, MEMBER_POEX),
                "entry member must be CuEx or PoEx")
    else:
        require(args.entry is None, "PoDL must not have an entry")
        entry_index = 0xFFFFFFFF

    cursor = align_up(HEADER_SIZE + len(members) * MEMBER_SIZE, 16)
    body = bytearray()
    records = bytearray()
    for member in members:
        cursor = align_up(cursor, 16)
        if len(body) < cursor - (HEADER_SIZE + len(members) * MEMBER_SIZE):
            body += b"\x00" * (cursor - (HEADER_SIZE + len(members) * MEMBER_SIZE) - len(body))
        offset = cursor
        body += member["data"]
        cursor += len(member["data"])
        record = bytearray(MEMBER_SIZE)
        encoded = member["name"].encode("utf-8")
        require(0 < len(encoded) < 48, f"member name too long: {member['name']}")
        struct.pack_into("<48sHHIQQQ32s16s", record, 0, encoded,
                         member["kind"], 1, 0, offset, len(member["data"]),
                         member["image_base"], sha256(member["data"]),
                         b"\x00" * 16)
        records += record

    total_size = HEADER_SIZE + len(records) + len(body)
    header = bytearray(HEADER_SIZE)
    struct.pack_into("<4sHHHHIIQQ92s", header, 0, magic, 1, kind,
                     HEADER_SIZE, len(members), 0, entry_index, total_size,
                     HEADER_SIZE, b"\x00" * 92)
    output = header + records + body
    require(len(output) == total_size, "internal Po size mismatch")
    args.output.write_bytes(output)
    print(f"[popack] {args.kind}: {len(members)} member(s), {total_size} bytes -> {args.output}")
    verify_po(bytes(output))
    return 0


def command_verify(args: argparse.Namespace) -> int:
    result = verify_po(args.file.read_bytes())
    print(json.dumps(result, indent=2))
    return 0


def command_info(args: argparse.Namespace) -> int:
    return command_verify(args)


def main() -> int:
    parser = argparse.ArgumentParser(description="PoEx/PoDL package tool")
    sub = parser.add_subparsers(dest="command", required=True)
    pack = sub.add_parser("pack", help="pack CuEx/Po members")
    pack.add_argument("--kind", choices=("poex", "podl"), required=True)
    pack.add_argument("--entry", default=None, help="entry member name (PoEx)")
    pack.add_argument("--member", action="append", default=[],
                      help="NAME=PATH (repeatable)")
    pack.add_argument("-o", "--output", type=Path, required=True)
    pack.set_defaults(func=command_pack)
    verify = sub.add_parser("verify", help="validate a Po container")
    verify.add_argument("file", type=Path)
    verify.set_defaults(func=command_verify)
    info = sub.add_parser("info", help="print a Po container summary")
    info.add_argument("file", type=Path)
    info.set_defaults(func=command_info)
    args = parser.parse_args()
    try:
        return args.func(args)
    except (FormatError, OSError, ValueError) as error:
        print(f"popack: {error}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
