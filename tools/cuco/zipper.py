"""CuZipper — zip/MXA pack, unpack, and auto-detection helpers.

Supported containers: ``.zip``, ``.mxa``, ``.cucm``, ``.cupk`` and
``.cuic``.  MXA-based containers are written raw (``compression="none"``)
with a deterministic creation time.  Extraction validates every path and
never writes outside the destination directory.
"""

from __future__ import annotations

import os
import pathlib
import zipfile
from typing import Any

from .cucm import build_cucm
from .cuic import ICON_SIZES, build_cuic, validate_png
from .cudv import build_cudv
from .cupk import ICON_SIZES as CUPK_ICON_SIZES
from .cupk import build_cupk
from .errors import CucoError, ZipError
from .mxautil import (
    MXA_MAGIC,
    build_mxa,
    create_mxa_from_directory,
    format_key_value_text,
    open_mxa,
    parse_key_value_text,
)

__all__ = [
    "zip_path",
    "unzip_path",
    "pack_directory",
    "unpack_archive",
    "FORMATS",
]

FORMATS = ("zip", "mxa", "cucm", "cupk", "cuic", "cudv")
_MXA_SUFFIXES = {".mxa", ".cucm", ".cupk", ".cuic", ".cudv"}
_FIXED_ZIP_TIME = (1980, 1, 1, 0, 0, 0)
_FILE_ATTRIBUTE = (0o100644 & 0xFFFF) << 16


def _normalise_format(format_name: str | None, destination: pathlib.Path) -> str:
    if format_name is None:
        suffix = destination.suffix.lower().lstrip(".")
        if suffix in FORMATS:
            return suffix
        raise CucoError(
            f"cannot infer archive format from {destination.name!r}; "
            f"expected one of {', '.join(FORMATS)}"
        )
    if not isinstance(format_name, str):
        raise CucoError(f"format must be text, got {type(format_name).__name__}")
    normalised = format_name.lower().lstrip(".")
    if normalised not in FORMATS:
        raise CucoError(
            f"unsupported archive format {format_name!r}; expected one of "
            f"{', '.join(FORMATS)}"
        )
    return normalised


def zip_path(src: str | os.PathLike[str], dst: str | os.PathLike[str]) -> pathlib.Path:
    """Create a deterministic zip archive of *src* (file or directory)."""
    source = pathlib.Path(src)
    destination = pathlib.Path(dst)
    if not source.exists():
        raise ZipError(f"zip source does not exist: {source}")
    destination.parent.mkdir(parents=True, exist_ok=True)
    if source.is_dir():
        files = sorted(
            (path for path in source.rglob("*") if path.is_file()),
            key=lambda path: path.relative_to(source).as_posix(),
        )
        entries = [
            (path.relative_to(source).as_posix(), path) for path in files
        ]
    elif source.is_file():
        entries = [(source.name, source)]
    else:
        raise ZipError(f"zip source is neither a file nor a directory: {source}")

    try:
        with zipfile.ZipFile(destination, "w", zipfile.ZIP_DEFLATED) as archive:
            for name, path in entries:
                info = zipfile.ZipInfo(name, date_time=_FIXED_ZIP_TIME)
                info.compress_type = zipfile.ZIP_DEFLATED
                info.create_system = 0
                info.external_attr = _FILE_ATTRIBUTE
                archive.writestr(info, path.read_bytes())
    except OSError as exc:
        raise ZipError(f"cannot write zip archive {destination}: {exc}") from exc
    return destination


def _safe_zip_member(name: str) -> str:
    if not isinstance(name, str):
        raise ZipError(f"zip member name must be text, got {type(name).__name__}")
    if name == "":
        raise ZipError("zip archive contains an empty member name")
    if "\\" in name:
        raise ZipError(f"zip member {name!r} contains a backslash")
    if name.startswith("/"):
        raise ZipError(f"zip member {name!r} is absolute")
    if len(name) >= 2 and name[1] == ":":
        raise ZipError(f"zip member {name!r} contains a drive letter")
    stripped = name[:-1] if name.endswith("/") else name
    if stripped == "":
        raise ZipError(f"zip member {name!r} is empty")
    for segment in stripped.split("/"):
        if segment in ("", ".", ".."):
            raise ZipError(
                f"zip member {name!r} contains an unsafe path segment {segment!r}"
            )
        if segment.endswith(" ") or segment.endswith("."):
            raise ZipError(
                f"zip member {name!r} has a segment with a trailing space or dot"
            )
    return stripped


def unzip_path(src: str | os.PathLike[str], dst: str | os.PathLike[str]) -> list[str]:
    """Extract a zip archive below *dst*, refusing traversal and symlinks."""
    source = pathlib.Path(src)
    destination = pathlib.Path(dst)
    if not source.is_file():
        raise ZipError(f"zip source does not exist: {source}")
    destination.mkdir(parents=True, exist_ok=True)
    root = destination.resolve()
    written: list[str] = []
    seen: set[str] = set()
    try:
        with zipfile.ZipFile(source, "r") as archive:
            for info in archive.infolist():
                name = _safe_zip_member(info.filename)
                mode = (info.external_attr >> 16) & 0o170000
                if mode == 0o120000:
                    raise ZipError(f"zip member {info.filename!r} is a symlink")
                target = (root / name).resolve()
                if target != root and root not in target.parents:
                    raise ZipError(
                        f"zip member {info.filename!r} escapes the destination"
                    )
                normalised = os.path.normcase(str(target))
                if normalised in seen:
                    raise ZipError(
                        f"zip member {info.filename!r} collides with another member"
                    )
                seen.add(normalised)
                if info.is_dir():
                    target.mkdir(parents=True, exist_ok=True)
                    continue
                target.parent.mkdir(parents=True, exist_ok=True)
                with archive.open(info, "r") as stream:
                    target.write_bytes(stream.read())
                written.append(name)
    except zipfile.BadZipFile as exc:
        raise ZipError(f"invalid zip archive {source}: {exc}") from exc
    except OSError as exc:
        raise ZipError(f"cannot extract zip archive {source}: {exc}") from exc
    return written


# ---------------------------------------------------------------------------
# Directory -> format-specific builders
# ---------------------------------------------------------------------------


def _read_text(path: pathlib.Path, field: str) -> str:
    if not path.is_file():
        raise CucoError(f"missing required file {path} for {field}")
    try:
        return path.read_bytes().decode("utf-8")
    except UnicodeDecodeError as exc:
        raise CucoError(f"{field} file {path} is not valid UTF-8: {exc}") from exc


def _collect(directory: pathlib.Path) -> dict[str, bytes]:
    if not directory.is_dir():
        return {}
    result: dict[str, bytes] = {}
    for path in sorted(directory.rglob("*")):
        if path.is_file():
            result[path.relative_to(directory).as_posix()] = path.read_bytes()
    return result


def _payload_for(directory: pathlib.Path, arch: str) -> tuple[str, bytes]:
    arch_dir = directory / arch
    if not arch_dir.is_dir():
        raise CucoError(f"CuCm directory is missing the {arch}/ directory")
    entries = sorted(arch_dir.iterdir())
    subdirectories = [path.name for path in entries if path.is_dir()]
    if subdirectories:
        raise CucoError(
            f"CuCm directory {arch}/ must not contain subdirectories: "
            + ", ".join(subdirectories)
        )
    unexpected = [
        path.name
        for path in entries
        if path.is_file() and path.suffix.lower() != ".bin"
    ]
    if unexpected:
        raise CucoError(
            f"CuCm directory {arch}/ contains unexpected file(s): "
            + ", ".join(unexpected)
        )
    candidates = [path for path in entries if path.is_file()]
    if len(candidates) != 1:
        raise CucoError(
            f"CuCm directory {arch}/ must contain exactly one .bin payload, "
            f"found {len(candidates)}"
        )
    return candidates[0].stem, candidates[0].read_bytes()


def _pack_cucm_directory(source: pathlib.Path) -> bytes:
    description = _read_text(source / "description", "CuCm description")
    x86_name, x86_payload = _payload_for(source, "x86_64")
    arm_name, arm_payload = _payload_for(source, "aarch64")
    if x86_name != arm_name:
        raise CucoError(
            f"CuCm payload names disagree: {x86_name!r} vs {arm_name!r}"
        )
    meta = None
    meta_path = source / "meta"
    if meta_path.is_file():
        meta = parse_key_value_text(_read_text(meta_path, "CuCm meta"), "CuCm meta")
    return build_cucm(
        x86_name,
        description,
        {"x86_64": x86_payload, "aarch64": arm_payload},
        meta,
    )


def _pack_cupk_directory(source: pathlib.Path) -> bytes:
    belonging = _read_text(source / "belonging", "CuPk belonging")
    arch = _read_text(source / "arch", "CuPk arch")
    version = _read_text(source / "version", "CuPk version")
    rely = _read_text(source / "rely", "CuPk rely")
    description_path = source / "description"
    description = (
        _read_text(description_path, "CuPk description")
        if description_path.is_file()
        else ""
    )
    prog = _collect(source / "prog")
    if not prog:
        raise CucoError("CuPk directory has no prog/ files")
    auto = _collect(source / "auto") or None
    icon: dict[int, bytes] = {}
    icon_dir = source / "icon"
    if icon_dir.is_dir():
        for path in sorted(icon_dir.iterdir()):
            if not path.is_file():
                continue
            if path.name not in {str(size) for size in CUPK_ICON_SIZES}:
                raise CucoError(
                    f"CuPk icon file {path.name!r} is not one of "
                    + ", ".join(map(str, CUPK_ICON_SIZES))
                )
            icon[int(path.name)] = path.read_bytes()
    meta = None
    meta_path = source / "meta"
    if meta_path.is_file():
        meta = parse_key_value_text(_read_text(meta_path, "CuPk meta"), "CuPk meta")
    return build_cupk(
        belonging,
        arch,
        version,
        rely,
        prog,
        auto,
        icon or None,
        description,
        meta,
    )


def _pack_cudv_directory(source: pathlib.Path) -> bytes:
    description = _read_text(source / "description", "CuDv description")
    driver_text = _read_text(source / "driver.tab", "CuDv driver.tab")
    x86 = [p for p in sorted((source / "x86_64").iterdir()) if p.is_file()]
    arm = [p for p in sorted((source / "aarch64").iterdir()) if p.is_file()]
    if len(x86) != 1 or len(arm) != 1:
        raise CucoError("CuDv needs exactly one driver file per arch")
    name = x86[0].stem
    if arm[0].stem != name:
        raise CucoError("CuDv driver names disagree")
    resources = {}
    resource_dir = source / "resource"
    if resource_dir.is_dir():
        for path in sorted(resource_dir.rglob("*")):
            if path.is_file():
                resources["resource/" + path.relative_to(resource_dir).as_posix()] = path.read_bytes()
    meta = None
    meta_path = source / "meta"
    if meta_path.is_file():
        meta = parse_key_value_text(_read_text(meta_path, "CuDv meta"), "CuDv meta")
    return build_cudv(
        name, description,
        {"x86_64": x86[0].read_bytes(), "aarch64": arm[0].read_bytes()},
        driver=driver_text, resources=resources, meta=meta)


def _pack_cuic_directory(source: pathlib.Path) -> bytes:
    pngs: dict[int, bytes] = {}
    for size in ICON_SIZES:
        path = source / f"{size}x{size}.png"
        if not path.is_file():
            raise CucoError(f"CuIc directory is missing {path.name}")
        pngs[size] = validate_png(path.read_bytes(), size, path.name)
    meta_path = source / "meta"
    if not meta_path.is_file():
        return build_cuic(pngs)
    meta = parse_key_value_text(_read_text(meta_path, "CuIc meta"), "CuIc meta")
    members = {f"{size}x{size}.png": pngs[size] for size in ICON_SIZES}
    members["meta"] = format_key_value_text(meta, "CuIc meta").encode("utf-8")
    return build_mxa(members)


def pack_directory(
    source: str | os.PathLike[str],
    destination: str | os.PathLike[str],
    format: str | None = None,
) -> pathlib.Path:
    """Pack *source* into *destination* using *format* (or the suffix)."""
    src = pathlib.Path(source)
    dst = pathlib.Path(destination)
    if not src.is_dir():
        raise CucoError(f"pack source is not a directory: {src}")
    chosen = _normalise_format(format, dst)
    dst.parent.mkdir(parents=True, exist_ok=True)
    if chosen == "zip":
        return zip_path(src, dst)
    if chosen == "mxa":
        create_mxa_from_directory(dst, src)
        return dst
    if chosen == "cucm":
        dst.write_bytes(_pack_cucm_directory(src))
        return dst
    if chosen == "cupk":
        dst.write_bytes(_pack_cupk_directory(src))
        return dst
    if chosen == "cuic":
        dst.write_bytes(_pack_cuic_directory(src))
        return dst
    if chosen == "cudv":
        dst.write_bytes(_pack_cudv_directory(src))
        return dst
    raise CucoError(f"unsupported archive format {chosen!r}")  # pragma: no cover


# ---------------------------------------------------------------------------
# Unpack / auto-detect
# ---------------------------------------------------------------------------


def _detect(source: pathlib.Path) -> str:
    try:
        with source.open("rb") as stream:
            head = stream.read(9)
    except OSError as exc:
        raise CucoError(f"cannot read archive {source}: {exc}") from exc
    if head[:4] in (b"PK\x03\x04", b"PK\x05\x06", b"PK\x07\x08"):
        return "zip"
    if head[: len(MXA_MAGIC)] == MXA_MAGIC:
        return "mxa"
    suffix = source.suffix.lower()
    if suffix == ".zip":
        return "zip"
    if suffix in _MXA_SUFFIXES:
        return "mxa"
    raise CucoError(
        f"cannot determine archive format of {source}; expected .zip, .mxa, "
        ".cucm, .cupk, .cuic or .cudv"
    )


def unpack_archive(
    source: str | os.PathLike[str],
    directory: str | os.PathLike[str],
) -> list[str]:
    """Extract any supported archive into *directory* (auto-detected)."""
    src = pathlib.Path(source)
    dst = pathlib.Path(directory)
    if not src.is_file():
        raise CucoError(f"archive does not exist: {src}")
    kind = _detect(src)
    if kind == "zip":
        return unzip_path(src, dst)
    dst.mkdir(parents=True, exist_ok=True)
    try:
        with open_mxa(src) as reader:
            reader.verify()
            written = reader.extract(dst)
    except CucoError:
        raise
    except Exception as exc:
        raise CucoError(f"cannot extract MXA archive {src}: {exc}") from exc
    return [os.path.relpath(path, dst).replace(os.sep, "/") for path in written]
