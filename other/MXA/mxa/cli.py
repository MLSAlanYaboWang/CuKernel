"""Command-line interface for the MXA reference implementation."""

from __future__ import annotations

import argparse
import json
import os
import re
import sys
from typing import Any

from . import __version__
from . import format as fmt
from .errors import MxaError
from .reader import MxaReader
from .writer import (
    DEFAULT_BLOCK_SIZE,
    TOOL_ID,
    create_from_directory,
)

_SIZE_PATTERN = re.compile(r"^\s*(\d+)\s*([A-Za-z]*)\s*$")
_SIZE_SUFFIXES = {
    "": 1,
    "b": 1,
    "k": 1024,
    "kb": 1024,
    "kib": 1024,
    "m": 1024 * 1024,
    "mb": 1024 * 1024,
    "mib": 1024 * 1024,
    "g": 1024 * 1024 * 1024,
    "gb": 1024 * 1024 * 1024,
    "gib": 1024 * 1024 * 1024,
}


def _parse_size(text: str) -> int:
    match = _SIZE_PATTERN.match(text)
    if not match:
        raise argparse.ArgumentTypeError(f"invalid size {text!r}")
    unit = match.group(2).lower()
    if unit not in _SIZE_SUFFIXES:
        raise argparse.ArgumentTypeError(f"unknown size unit {match.group(2)!r}")
    value = int(match.group(1)) * _SIZE_SUFFIXES[unit]
    if value <= 0:
        raise argparse.ArgumentTypeError("size must be positive")
    return value


def _format_size(value: int) -> str:
    if value < 1024:
        return f"{value} B"
    for unit, scale in (("KiB", 1024), ("MiB", 1024**2), ("GiB", 1024**3)):
        if value < scale * 1024 or unit == "GiB":
            return f"{value / scale:.1f} {unit}"
    return f"{value} B"


def _default_created(explicit: str | None) -> str | None:
    if explicit is not None:
        return explicit
    epoch = os.environ.get("SOURCE_DATE_EPOCH")
    if epoch:
        try:
            return fmt.iso_from_timestamp(int(epoch))
        except ValueError:
            pass
    return None  # build_archive uses the current UTC time


def _open_archive(path: str) -> MxaReader:
    return MxaReader(path)


# ---------------------------------------------------------------------------
# Commands
# ---------------------------------------------------------------------------


def cmd_create(args: argparse.Namespace) -> int:
    create_from_directory(
        args.output,
        args.source,
        prefix=args.prefix,
        compression=args.compression,
        level=args.level,
        block_size=args.block_size,
        created=_default_created(args.created),
        tool=args.tool,
        canonical=not args.no_canonical,
        mtime=args.mtime,
        mode=args.mode,
        follow_symlinks=args.follow_symlinks,
    )
    size = os.path.getsize(args.output)
    print(f"created {args.output} ({_format_size(size)})")
    return 0


def cmd_info(args: argparse.Namespace) -> int:
    with _open_archive(args.archive) as reader:
        info = reader.probe(full=args.full)
    if args.json:
        # custom metadata is opaque CBOR and may not map onto JSON natively;
        # fall back to str() rather than failing the probe.
        json.dump(info, sys.stdout, indent=2, default=str)
        sys.stdout.write("\n")
        return 0

    header = info["header"]
    print(f"Archive:    {info['path']} ({_format_size(info['file_size'])})")
    print(f"Version:    {info['version']}")
    features = ", ".join(info["feature_flags_names"]) or "none"
    print(f"Features:   {features}")
    print(
        f"Algorithms: hash={header['hash_algo']} "
        f"compression={header['comp_algo']} "
        f"encryption={header['enc_algo'] or 'none'}"
    )
    print(f"Created:    {header['created']}")
    print(f"Tool:       {header['tool']}")
    print(f"Members:    {info['member_count']}  Blocks: {info['block_count']}")
    print(f"Data at:    {header['data_offset']}  Index at: {header['index_offset']}")
    if info["payload_magic"] is not None:
        magic = info["payload_magic"]
        print(
            f"Payload:    root/magic {magic['size']} bytes "
            f"{magic['hex']}  {magic['preview']!r}"
        )
    elif info["payload_magic_error"]:
        print(f"Payload:    unavailable ({info['payload_magic_error']})")
    if args.full:
        footer = info["footer"]
        print(f"Manifest:   {footer['manifest_sha256']}")
        print(f"Signature:  {footer['signature_offset'] or 'none'}")
    if args.list_members:
        print("Members:")
        for member in info["members"]:
            print(
                f"  {member['path']}  {_format_size(member['size'])}  "
                f"sha256:{member['hash']}"
            )
    return 0


def _member_json(member: fmt.Member) -> dict[str, Any]:
    return {
        "path": member.path,
        "size": member.size,
        "hash": member.hash,
        "blocks": list(member.blocks),
        "mime": member.mime,
        "mtime": member.mtime,
        "mode": member.mode,
    }


def cmd_list(args: argparse.Namespace) -> int:
    with _open_archive(args.archive) as reader:
        members = list(reader.members)
    if args.json:
        json.dump(
            [
                _member_json(member) if args.long else member.path
                for member in members
            ],
            sys.stdout,
            indent=2,
        )
        sys.stdout.write("\n")
        return 0
    for member in members:
        if args.long:
            extras = []
            if member.mode is not None:
                extras.append(f"mode={member.mode:o}")
            if member.mtime is not None:
                extras.append(f"mtime={member.mtime}")
            if member.mime is not None:
                extras.append(f"mime={member.mime}")
            suffix = ("  " + " ".join(extras)) if extras else ""
            print(
                f"{member.size:>10}  {member.hash}  "
                f"{len(member.blocks):>3} block(s)  {member.path}{suffix}"
            )
        else:
            print(member.path)
    return 0


def cmd_extract(args: argparse.Namespace) -> int:
    with _open_archive(args.archive) as reader:
        written = reader.extract(
            args.destination,
            args.members or None,
            verify=not args.no_verify,
            preserve_mode=args.preserve_mode,
            preserve_mtime=args.preserve_mtime,
        )
    if not args.quiet:
        print(f"extracted {len(written)} member(s) to {args.destination}")
    return 0


def cmd_verify(args: argparse.Namespace) -> int:
    with _open_archive(args.archive) as reader:
        result = reader.verify(verify_manifest=not args.no_manifest)
    if not args.quiet:
        print(
            f"OK: {result['members']} member(s), {result['blocks']} block(s), "
            f"manifest {result['manifest']}"
        )
        if result["signature_offset"]:
            print(
                f"note: container advertises a signature at offset "
                f"{result['signature_offset']} (not verified by this tool)"
            )
    return 0


def cmd_cat(args: argparse.Namespace) -> int:
    with _open_archive(args.archive) as reader:
        data = reader.read_member(args.member, verify=not args.no_verify)
    sys.stdout.buffer.write(data)
    sys.stdout.buffer.flush()
    return 0


# ---------------------------------------------------------------------------
# Argument parsing
# ---------------------------------------------------------------------------


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        prog="mxa",
        description="Reference implementation of the MXA v1.0 archive format",
    )
    parser.add_argument(
        "--version", action="version", version=f"mxa {__version__}"
    )
    subparsers = parser.add_subparsers(dest="command", required=True)

    create = subparsers.add_parser(
        "create", help="pack a directory into an MXA archive"
    )
    create.add_argument("output", help="archive file to create")
    create.add_argument("source", help="directory whose files become members")
    create.add_argument(
        "--prefix",
        default="",
        help="prefix prepended to every member path (e.g. 'payload')",
    )
    create.add_argument(
        "--compression",
        default="zstd",
        choices=["none", "zstd", "deflate", "lzma"],
        help="default compression algorithm (default: zstd)",
    )
    create.add_argument(
        "--level", type=int, default=None, help="compression level"
    )
    create.add_argument(
        "--block-size",
        type=_parse_size,
        default=DEFAULT_BLOCK_SIZE,
        help="uncompressed block target size, e.g. 64KiB (default: 64KiB)",
    )
    create.add_argument(
        "--created",
        default=None,
        help="ISO 8601 UTC creation time (default: SOURCE_DATE_EPOCH or now)",
    )
    create.add_argument("--tool", default=TOOL_ID, help="producer identifier")
    create.add_argument(
        "--no-canonical",
        action="store_true",
        help="do not enforce canonical CBOR (disables the CANONICAL_CBOR flag)",
    )
    create.add_argument(
        "--mtime",
        choices=["none", "source"],
        default="none",
        help="store member mtimes from the filesystem (default: omit)",
    )
    create.add_argument(
        "--mode",
        choices=["none", "source"],
        default="none",
        help="store POSIX mode bits from the filesystem (default: omit)",
    )
    create.add_argument(
        "--follow-symlinks",
        action="store_true",
        help="follow symbolic links while walking the source tree",
    )
    create.set_defaults(func=cmd_create)

    info = subparsers.add_parser(
        "info", help="probe an archive without full verification"
    )
    info.add_argument("archive")
    info.add_argument("--json", action="store_true", help="emit JSON")
    info.add_argument(
        "--full",
        action="store_true",
        help="also read the Footer (still does not hash the data region)",
    )
    info.add_argument(
        "-l", "--list-members", action="store_true", help="list members"
    )
    info.set_defaults(func=cmd_info)

    listing = subparsers.add_parser("list", help="list archive members")
    listing.add_argument("archive")
    listing.add_argument("--json", action="store_true", help="emit JSON")
    listing.add_argument(
        "-l", "--long", action="store_true", help="include hash, blocks, metadata"
    )
    listing.set_defaults(func=cmd_list)

    extract = subparsers.add_parser("extract", help="extract members")
    extract.add_argument("archive")
    extract.add_argument("destination")
    extract.add_argument(
        "members", nargs="*", help="member paths (default: all members)"
    )
    extract.add_argument(
        "--no-verify", action="store_true", help="skip block/member hash checks"
    )
    extract.add_argument(
        "--preserve-mode", action="store_true", help="apply stored POSIX modes"
    )
    extract.add_argument(
        "--preserve-mtime", action="store_true", help="apply stored mtimes"
    )
    extract.add_argument("-q", "--quiet", action="store_true")
    extract.set_defaults(func=cmd_extract)

    verify = subparsers.add_parser(
        "verify", help="verify hashes and the trailer manifest"
    )
    verify.add_argument("archive")
    verify.add_argument(
        "--no-manifest",
        action="store_true",
        help="skip recomputing manifest_sha256 (block/member hashes still checked)",
    )
    verify.add_argument("-q", "--quiet", action="store_true")
    verify.set_defaults(func=cmd_verify)

    cat = subparsers.add_parser("cat", help="write one member to stdout")
    cat.add_argument("archive")
    cat.add_argument("member")
    cat.add_argument(
        "--no-verify", action="store_true", help="skip hash checks"
    )
    cat.set_defaults(func=cmd_cat)

    return parser


def main(argv: list[str] | None = None) -> int:
    parser = build_parser()
    args = parser.parse_args(argv)
    try:
        return int(args.func(args))
    except MxaError as exc:
        print(f"mxa: {exc}", file=sys.stderr)
        return 1
    except OSError as exc:
        print(f"mxa: {exc}", file=sys.stderr)
        return 1
    except KeyboardInterrupt:
        return 130


if __name__ == "__main__":  # pragma: no cover
    raise SystemExit(main())
