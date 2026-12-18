#!/usr/bin/env python3
"""binaryCast command-line interface.

Usage::

    python tools/binarycast/binarycast.py INPUT [-o OUTPUT]
        [--kind cuex|cudl|cusl] [--arch x86_64|aarch64]
        [--sys cu|posix|nt] [--image-base ADDR] [--entry SYMBOL_OR_OFFSET]
        [--inspect] [--verify]

Conversion is static.  PE imports are recorded and each IAT slot gets an
ABS64 relocation so the kernel loader can bind it against a loaded CuDL; no
host runtime is embedded and no host code is executed.
"""

from __future__ import annotations

import argparse
import os
import sys
import tempfile
from pathlib import Path

if __package__ in (None, ""):  # direct script execution
    sys.path.insert(0, str(Path(__file__).resolve().parent.parent))
    __package__ = "binarycast"

from . import ar, cuex_writer, detect, elf, pe  # noqa: E402
from .common import (  # noqa: E402
    ARCH_ANY,
    ARCH_NAMES,
    ARCH_VALUES,
    BinaryCastError,
    ConversionImage,
    ConvertOptions,
    CU_USER_MAX_END,
    CU_USER_MIN_BASE,
    MxaError,
    OutSegment,
    PAGE_SIZE,
    SEG_EXEC,
    SEG_READ,
    SYS_CU,
    SYS_NAMES,
    SYS_VALUES,
    USER_ADDRESS_LIMIT,
    arch_name,
    kind_name,
    parse_int,
    resolve_timestamp,
    sys_name,
)

DEFAULT_RAW_BASE = CU_USER_MIN_BASE
TOOL_VERSION = "1.1.0"


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        prog="binarycast",
        description="Convert host binaries (.exe/.dll/.lib/.elf/.so/.a/.o) "
                    "into CuKernel CuEx/CuDL/CuSL containers.")
    parser.add_argument("input", metavar="INPUT", help="input file")
    parser.add_argument("-o", "--output", metavar="OUTPUT",
                        help="output file (default: INPUT with the Cu suffix)")
    parser.add_argument("--kind", choices=("cuex", "cudl", "cusl"),
                        help="force the output kind")
    parser.add_argument("--arch", choices=("x86_64", "aarch64"),
                        help="override the CuMagic arch field")
    parser.add_argument("--sys", choices=("cu", "posix", "nt"),
                        help="CuMagic system ABI (default: ELF/ar cu, PE nt)")
    parser.add_argument("--image-base", metavar="ADDR",
                        help="load base for ET_DYN/PE/raw input (0x... or decimal)")
    parser.add_argument("--entry", metavar="SYMBOL_OR_OFFSET",
                        help="entry symbol name, address, or image-base offset")
    parser.add_argument("--inspect", action="store_true",
                        help="print format/arch/sys/entry/counts; do not convert")
    parser.add_argument("--verify", action="store_true",
                        help="verify the output (or an existing Cu container)")
    parser.add_argument("--quiet", action="store_true",
                        help="suppress the success line")
    parser.add_argument("--version", action="version",
                        version=f"binaryCast {TOOL_VERSION}")
    return parser


# ---------------------------------------------------------------------------
# Helpers
# ---------------------------------------------------------------------------


def _default_output(path: Path, kind: str) -> Path:
    suffix = {"cuex": ".cuex", "cudl": ".cudl", "cusl": ".cusl"}[kind]
    return path.with_suffix(suffix)


def _display_arch(value: int) -> str:
    name = arch_name(value)
    return f"{name} ({value})" if value in ARCH_NAMES else name


def _display_sys(value: int) -> str:
    name = sys_name(value)
    return f"{name} ({value})" if value in SYS_NAMES else name


def print_summary(summary: dict) -> None:
    order = [
        "format", "container", "kind", "machine", "type", "arch", "sys",
        "entry", "entry_index", "entry_segment", "entry_offset",
        "image_base", "sections", "segments", "objects", "symbols",
        "imports", "exports", "relocs", "relocations", "members",
        "toc_count", "needed", "soname", "tls", "manifest", "verify",
        "note", "member_names", "payload_members", "import_libraries",
    ]
    printed: set[str] = set()
    for key in order:
        if key in summary and key not in printed:
            printed.add(key)
            _print_field(key, summary[key])
    for key in summary:
        if key in printed or key == "kind_name":
            continue
        _print_field(key, summary[key])


def _print_field(key: str, value) -> None:
    if key == "arch" and isinstance(value, int):
        value = _display_arch(value)
    elif key == "sys" and isinstance(value, int):
        value = _display_sys(value)
    elif key == "kind" and isinstance(value, int):
        value = kind_name(value)
    elif key in ("entry", "image_base") and isinstance(value, int):
        value = f"0x{value:x}"
    elif isinstance(value, list):
        value = ", ".join(str(item) for item in value) if value else "none"
    elif isinstance(value, bool):
        value = "yes" if value else "no"
    elif value is None:
        value = "none"
    print(f"{key}: {value}")


def _guard_output(source: Path, output: Path) -> None:
    if output.resolve() == source.resolve():
        raise BinaryCastError(
            f"{source}: refusing to overwrite the input; pass a distinct -o "
            "path")


def _write_verified(blob: bytes, output: Path,
                    verify: bool) -> dict | None:
    output.parent.mkdir(parents=True, exist_ok=True)
    descriptor, temporary = tempfile.mkstemp(
        prefix=".binarycast-", suffix=".tmp", dir=str(output.parent))
    temp_path = Path(temporary)
    try:
        with os.fdopen(descriptor, "wb") as stream:
            stream.write(blob)
            stream.flush()
            os.fsync(stream.fileno())
        summary = cuex_writer.verify_file(temp_path) if verify else None
        os.replace(temp_path, output)
        return summary
    except BaseException:
        try:
            temp_path.unlink()
        except OSError:
            pass
        raise


def _print_warnings(image: ConversionImage) -> None:
    for warning in image.warnings:
        print(f"binarycast: warning: {warning}", file=sys.stderr)


def _print_written(output: Path, summary: dict, image: ConversionImage,
                   quiet: bool) -> None:
    if image.warnings:
        _print_warnings(image)
    if quiet:
        return
    if image.kind == "cusl":
        detail = f"{len(image.objects)} objects, {len(image.symbols)} symbols"
    else:
        detail = f"{len(image.segments)} segments, {len(image.symbols)} symbols"
    print(
        f"binarycast: wrote {output} "
        f"({image.kind.upper()}, arch={arch_name(image.arch)}, "
        f"sys={sys_name(image.sys)}, {detail})")


def _print_verified(summary: dict) -> None:
    print(
        "binarycast: verify: ok "
        f"({summary.get('kind_name', summary.get('kind'))}, "
        f"arch={summary.get('arch')}, sys={summary.get('sys')}, "
        f"{summary.get('segments', 0)} segments, "
        f"{summary.get('objects', 0)} objects, "
        f"{summary.get('symbols', 0)} symbols, "
        f"{summary.get('members', 0)} members)")


# ---------------------------------------------------------------------------
# Host conversions
# ---------------------------------------------------------------------------


def _convert_raw(path: Path, options: ConvertOptions) -> ConversionImage:
    if options.kind is not None and options.kind != "cuex":
        raise BinaryCastError(
            f"{path.name}: a raw binary can only become a CuEx, not "
            f"{options.kind.upper()}")
    if options.entry is None:
        raise BinaryCastError(
            f"{path.name}: a raw binary has no entry point; pass --entry "
            "OFFSET (the byte offset inside the image)")
    data = path.read_bytes()
    if not data:
        raise BinaryCastError(f"{path.name}: raw binary is empty")
    base = options.image_base if options.image_base is not None else DEFAULT_RAW_BASE
    if base <= 0 or base % PAGE_SIZE != 0:
        raise BinaryCastError(
            f"{path.name}: --image-base must be a non-zero page-aligned address")
    if base + len(data) > USER_ADDRESS_LIMIT:
        raise BinaryCastError(
            f"{path.name}: raw image at 0x{base:x} exceeds the user canonical "
            "address range")
    value = parse_int(options.entry, "--entry")
    if base <= value < base + len(data):
        entry_offset = value - base
    elif value < len(data):
        entry_offset = value
    else:
        raise BinaryCastError(
            f"{path.name}: --entry {options.entry!r} is neither an address "
            "inside the image nor an in-image offset")
    align = PAGE_SIZE if base % PAGE_SIZE == 0 else 16
    image = ConversionImage(
        kind="cuex",
        arch=options.arch if options.arch is not None else ARCH_ANY,
        sys=options.sys if options.sys is not None else SYS_CU,
        entry_segment=0,
        entry_offset=entry_offset,
        segments=[OutSegment(
            name="seg/0", flags=SEG_READ | SEG_EXEC, vaddr=base,
            data=data, mem_size=len(data), align=align)],
        warnings=[
            "raw binaries are mapped as a single read+execute segment; no "
            "symbols or relocations are available",
            "the raw image is entered at the requested offset; binaryCast "
            "does not know the host ABI or calling convention",
        ],
    )
    if base < CU_USER_MIN_BASE or base + len(data) > CU_USER_MAX_END:
        image.add_warning(
            "the Beta 1.1 user loader only maps segments in "
            f"[0x{CU_USER_MIN_BASE:x}, 0x{CU_USER_MAX_END:x}); this image "
            "will be rejected until it is placed in that window")
    from .common import compute_build_id
    image.build_id = compute_build_id(image.segments, image.symbols)
    return image


def _convert_host(detection: detect.Detection, path: Path,
                  kind: str | None, arch: int | None, sys_value: int | None,
                  image_base: int | None,
                  entry: str | None) -> ConversionImage:
    options = ConvertOptions(kind=kind, arch=arch, sys=sys_value,
                             image_base=image_base, entry=entry, path=path)
    if detection.container == "elf":
        if detection.format != "elf64":
            raise BinaryCastError(
                f"{path.name}: not a little-endian ELF64 file "
                f"({detection.detail})")
        return elf.convert(path, options)
    if detection.container == "pe":
        if detection.format == "pe32":
            raise BinaryCastError(
                f"{path.name}: PE32 (32-bit) images are not supported; "
                "binaryCast converts PE32+ images only")
        if detection.format != "pe32+":
            raise BinaryCastError(
                f"{path.name}: malformed PE file ({detection.detail})")
        return pe.convert(path, options)
    if detection.container == "ar":
        return ar.convert(path, options)
    if detection.container == "raw":
        return _convert_raw(path, options)
    raise BinaryCastError(
        f"{path.name}: {detection.format} input is not a convertible host "
        "binary")


# ---------------------------------------------------------------------------
# Existing Cu containers
# ---------------------------------------------------------------------------


def _mxa_kind_from_bytes(blob: bytes) -> str | None:
    if blob[:8] != detect.MXA_MAGIC:
        return None
    descriptor, temporary = tempfile.mkstemp(prefix="binarycast-mxa-",
                                             suffix=".mxa")
    temp_path = Path(temporary)
    try:
        with os.fdopen(descriptor, "wb") as stream:
            stream.write(blob)
        with detect.MxaReader(temp_path) as archive:
            names = {member.path for member in archive.members}
            if "root/magic" not in names:
                return None
            magic = archive.read_member("root/magic", verify=False)
        return kind_name(int.from_bytes(magic[12:14], "little"))
    finally:
        try:
            temp_path.unlink()
        except OSError:
            pass


def _extract_po(path: Path, target_kind: str) -> bytes:
    raw = path.read_bytes()
    header = detect.PO_HEADER.unpack_from(raw, 0)
    members = detect._po_members(raw, header)
    kind = header[2]
    if kind == detect.PO_KIND_POEX:
        if len(members) > 1:
            print(
                f"binarycast: warning: {path.name} contains {len(members)} "
                "Po members; only the entry payload is extracted (nested "
                "libraries are not carried over)", file=sys.stderr)
        order = [members[header[6]]]
    else:
        order = [member for member in members]
    candidates: list[bytes] = []
    for member in order:
        data = raw[member["offset"]:member["offset"] + member["size"]]
        inner_kind = _mxa_kind_from_bytes(data)
        if inner_kind == target_kind:
            candidates.append(data)
        elif data[:4] in detect.PO_MAGICS:
            try:
                candidates.append(_extract_po_from_blob(data, target_kind, 1))
            except BinaryCastError:
                continue
    if len(candidates) != 1:
        raise BinaryCastError(
            f"{path.name}: cannot reduce this Po container to exactly one "
            f"{target_kind.upper()} payload (found {len(candidates)})")
    return candidates[0]


def _extract_po_from_blob(blob: bytes, target_kind: str,
                          depth: int = 0) -> bytes:
    if depth > 8:
        raise BinaryCastError("Po containers are nested too deeply")
    header = detect.PO_HEADER.unpack_from(blob, 0)
    members = detect._po_members(blob, header)
    if header[2] == detect.PO_KIND_POEX:
        order = [members[header[6]]]
    else:
        order = members
    candidates: list[bytes] = []
    for member in order:
        data = blob[member["offset"]:member["offset"] + member["size"]]
        inner_kind = _mxa_kind_from_bytes(data)
        if inner_kind == target_kind:
            candidates.append(data)
        elif data[:4] in detect.PO_MAGICS:
            try:
                candidates.append(
                    _extract_po_from_blob(data, target_kind, depth + 1))
            except BinaryCastError:
                continue
    if len(candidates) != 1:
        raise BinaryCastError(
            f"nested Po container does not hold exactly one "
            f"{target_kind.upper()} payload (found {len(candidates)})")
    return candidates[0]


def _rewrap_blob(blob: bytes, target_kind: str, arch: int | None,
                 sys_value: int | None, entry: str | None) -> tuple[bytes, dict]:
    descriptor, temporary = tempfile.mkstemp(prefix="binarycast-payload-",
                                             suffix=".mxa")
    temp_path = Path(temporary)
    try:
        with os.fdopen(descriptor, "wb") as stream:
            stream.write(blob)
        return cuex_writer.rewrap_mxa(temp_path, target_kind, arch, sys_value,
                                      entry, resolve_timestamp())
    finally:
        try:
            temp_path.unlink()
        except OSError:
            pass


def _extract_mxa_member(path: Path, member_name: str, target_kind: str,
                        arch: int | None, sys_value: int | None,
                        entry: str | None) -> tuple[bytes, dict]:
    try:
        with detect.MxaReader(path) as archive:
            data = archive.read_member(member_name, verify=True)
    except MxaError as exc:
        raise BinaryCastError(f"{path}: cannot read {member_name}: {exc}")
    inner = _mxa_kind_from_bytes(data)
    if inner == target_kind:
        return _rewrap_blob(data, target_kind, arch, sys_value, entry)
    if data[:4] in detect.PO_MAGICS:
        extracted = _extract_po_from_blob(data, target_kind)
        return _rewrap_blob(extracted, target_kind, arch, sys_value, entry)
    raise BinaryCastError(
        f"{path}: member {member_name!r} is not a {target_kind.upper()} or Po "
        "payload")


def _convert_container(detection: detect.Detection, target_kind: str,
                       arch: int | None, sys_value: int | None,
                       entry: str | None) -> tuple[bytes, dict]:
    path = detection.path
    if detection.container == "mxa":
        if detection.kind in ("cuex", "cudl", "cusl"):
            if detection.kind != target_kind:
                raise BinaryCastError(
                    f"{path.name}: container is {detection.kind.upper()}, "
                    f"not {target_kind.upper()}; incompatible passthrough")
            return cuex_writer.rewrap_mxa(path, target_kind, arch, sys_value,
                                          entry, resolve_timestamp())
        if detection.kind == "cukm":
            raise BinaryCastError(
                f"{path.name}: CuKm is a kernel module; it cannot be "
                f"rewrapped as {target_kind.upper()}")
        if detection.kind == "cucm":
            if target_kind != "cuex":
                raise BinaryCastError(
                    f"{path.name}: a CuCm command payload is a CuEx; "
                    f"it cannot become {target_kind.upper()}")
            selected = arch if arch is not None else ARCH_VALUES["x86_64"]
            arch_dir = "x86_64" if selected == 1 else "aarch64"
            try:
                with detect.MxaReader(path) as archive:
                    names = [member.path for member in archive.members]
            except MxaError as exc:
                raise BinaryCastError(f"{path}: {exc}")
            candidates = [name for name in names
                          if name.startswith(arch_dir + "/") and
                          name.endswith(".bin")]
            if len(candidates) != 1:
                raise BinaryCastError(
                    f"{path.name}: CuCm has {len(candidates)} "
                    f"{arch_dir} payloads; expected exactly one")
            return _extract_mxa_member(path, candidates[0], target_kind, arch,
                                       sys_value, entry)
        if detection.kind == "cupk":
            try:
                with detect.MxaReader(path) as archive:
                    names = [member.path for member in archive.members]
            except MxaError as exc:
                raise BinaryCastError(f"{path}: {exc}")
            matches = []
            for name in names:
                if not name.startswith("prog/"):
                    continue
                try:
                    with detect.MxaReader(path) as archive:
                        data = archive.read_member(name, verify=False)
                except MxaError:
                    continue
                if _mxa_kind_from_bytes(data) == target_kind:
                    matches.append(name)
            if len(matches) != 1:
                raise BinaryCastError(
                    f"{path.name}: CuPk contains {len(matches)} "
                    f"{target_kind.upper()} payloads; specify a single-member "
                    "package")
            return _extract_mxa_member(path, matches[0], target_kind, arch,
                                       sys_value, entry)
        if detection.kind == "cuic":
            raise BinaryCastError(
                f"{path.name}: CuIc is an icon archive with no executable "
                "payload")
        raise BinaryCastError(
            f"{path.name}: MXA container has no Cu payload to convert")
    if detection.container == "po":
        if detection.kind == "podl" and target_kind == "cuex":
            raise BinaryCastError(
                f"{path.name}: a PoDL is a library package; extract a CuEx "
                "from a PoEx instead")
        blob = _extract_po(path, target_kind)
        return _rewrap_blob(blob, target_kind, arch, sys_value, entry)
    if detection.container == "cupack":
        raise BinaryCastError(
            f"{path.name}: legacy raw CuPack containers are inspect/verify "
            "only; binaryCast does not rewrap them into MXA")
    raise BinaryCastError(
        f"{path.name}: {detection.format} input is not a Cu container")


# ---------------------------------------------------------------------------
# Main
# ---------------------------------------------------------------------------


def run(args: argparse.Namespace) -> int:
    path = Path(args.input)
    detection = detect.detect(path)
    arch = ARCH_VALUES[args.arch] if args.arch else None
    sys_value = SYS_VALUES[args.sys] if args.sys else None
    image_base = parse_int(args.image_base, "--image-base") \
        if args.image_base else None

    if args.inspect:
        summary = detect.inspect(detection)
        print_summary(summary)
        if args.verify:
            if detection.container in ("mxa", "po", "cupack"):
                verified = detect.verify(detection)
                _print_verified(verified)
            else:
                print("binarycast: verify: skipped (host input; --inspect "
                      "does not convert)", file=sys.stderr)
        return 0

    if detection.container in ("mxa", "po", "cupack"):
        wants_conversion = args.output is not None or args.kind is not None
        if not wants_conversion:
            summary = detect.inspect(detection)
            print_summary(summary)
            if args.verify:
                verified = detect.verify(detection)
                _print_verified(verified)
            return 0
        target_kind = args.kind
        if target_kind is None:
            if detection.kind in ("cuex", "cudl", "cusl"):
                target_kind = detection.kind
            elif detection.kind == "poex":
                target_kind = "cuex"
            elif detection.kind == "podl":
                target_kind = "cudl"
            elif detection.kind == "posl":
                target_kind = "cusl"
            elif detection.kind == "cucm":
                target_kind = "cuex"
            else:
                raise BinaryCastError(
                    f"{path.name}: cannot infer the target kind; pass --kind "
                    "cuex|cudl|cusl")
        blob, info = _convert_container(detection, target_kind, arch,
                                        sys_value, args.entry)
        output = Path(args.output or _default_output(path, target_kind))
        _guard_output(path, output)
        verified = _write_verified(blob, output, args.verify)
        if not args.quiet:
            print(
                f"binarycast: wrote {output} "
                f"({target_kind.upper()}, arch={arch_name(info['arch'])}, "
                f"sys={sys_name(info['sys'])})")
        if verified is not None:
            _print_verified(verified)
        return 0

    image = _convert_host(detection, path, args.kind, arch, sys_value,
                          image_base, args.entry)
    blob = cuex_writer.build_image(image, resolve_timestamp())
    output = Path(args.output or _default_output(path, image.kind))
    _guard_output(path, output)
    verified = _write_verified(blob, output, args.verify)
    _print_written(output, {}, image, args.quiet)
    if verified is not None:
        _print_verified(verified)
    return 0


def main(argv: list[str] | None = None) -> int:
    parser = build_parser()
    args = parser.parse_args(argv)
    try:
        return run(args)
    except BinaryCastError as exc:
        print(f"binarycast: error: {exc}", file=sys.stderr)
        return 1
    except MxaError as exc:
        print(f"binarycast: MXA error: {exc}", file=sys.stderr)
        return 1
    except OSError as exc:
        print(f"binarycast: I/O error: {exc}", file=sys.stderr)
        return 1
    except ValueError as exc:
        print(f"binarycast: error: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
