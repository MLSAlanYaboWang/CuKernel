"""Helpers around the in-repository MXA reference implementation.

``cuco`` never requires MXA to be installed as a package: the sibling
``tools/mxa`` directory is added to ``sys.path`` based on this file's
location.  Member paths always use forward slashes, and all archives written
by cuco are raw (``compression="none"``), 64 KiB blocks, and deterministic so
that repeated builds are byte-identical.
"""

from __future__ import annotations

import contextlib
import os
import pathlib
import re
import sys
import tempfile
import time
from collections.abc import Iterator, Mapping
from typing import Any

from .errors import CucoError

# ---------------------------------------------------------------------------
# Locate and import the sibling MXA package.
# ---------------------------------------------------------------------------

_PACKAGE_DIR = pathlib.Path(__file__).resolve().parent
_REPO_ROOT = _PACKAGE_DIR.parents[1]
_MXA_DIR = _REPO_ROOT / "tools" / "mxa"


def _import_mxa() -> tuple[Any, Any, type[BaseException]]:
    if _MXA_DIR.is_dir():
        location = str(_MXA_DIR)
        if location not in sys.path:
            sys.path.insert(0, location)
    try:
        import mxa as _mxa  # type: ignore[import-not-found]
        from mxa.errors import MxaError as _MxaError
    except Exception as exc:  # pragma: no cover - repository layout error
        raise CucoError(
            f"cannot import the MXA reference implementation from {_MXA_DIR}: {exc}"
        ) from exc
    return _mxa, _mxa, _MxaError


_MXA, _MXA_MODULE, MxaError = _import_mxa()

MxaReader = _MXA.MxaReader
_build_archive = _MXA.build_archive
_create_from_directory = _MXA.create_from_directory

#: MXA container magic (40-byte fixed header starts with it).
MXA_MAGIC = b"MXA\0\0\0\0\0"

#: Default deterministic creation time used when SOURCE_DATE_EPOCH is absent.
DEFAULT_CREATED = "1980-01-01T00:00:00Z"

#: Compression profile mandated by the CuKernel toolchain for these formats.
COMPRESSION = "none"
BLOCK_SIZE = 64 * 1024

__all__ = [
    "MXA_MAGIC",
    "MxaError",
    "MxaReader",
    "DEFAULT_CREATED",
    "deterministic_created",
    "build_mxa",
    "create_mxa_from_directory",
    "open_mxa",
    "read_mxa_members",
    "verify_mxa",
    "is_mxa",
    "parse_key_value_text",
    "format_key_value_text",
    "validate_text",
    "validate_member_relative_path",
    "host_arch",
    "host_sys",
]


def deterministic_created() -> str:
    """Return an ISO-8601 UTC timestamp from SOURCE_DATE_EPOCH or a fixed epoch."""
    epoch = os.environ.get("SOURCE_DATE_EPOCH")
    if epoch is not None and epoch != "":
        try:
            seconds = int(epoch)
        except ValueError as exc:
            raise CucoError(
                f"SOURCE_DATE_EPOCH must be an integer number of seconds, got {epoch!r}"
            ) from exc
        if seconds < 0:
            raise CucoError(
                f"SOURCE_DATE_EPOCH must not be negative, got {seconds}"
            )
        return time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime(seconds))
    return DEFAULT_CREATED


def build_mxa(members: Mapping[str, bytes]) -> bytes:
    """Build a canonical, uncompressed MXA container in memory.

    Validates that every member is a ``str`` path and a ``bytes`` payload.
    Returns the archive bytes.
    """
    if not isinstance(members, Mapping):
        raise CucoError(f"MXA members must be a mapping, got {type(members).__name__}")
    if not members:
        raise CucoError("an MXA container must contain at least one member")
    normalised: dict[str, bytes] = {}
    for path, payload in members.items():
        if not isinstance(path, str):
            raise CucoError(f"MXA member path must be text, got {type(path).__name__}")
        if not isinstance(payload, (bytes, bytearray, memoryview)):
            raise CucoError(f"MXA member {path!r} payload must be bytes")
        normalised[path] = bytes(payload)
    try:
        return _build_archive(
            normalised,
            compression=COMPRESSION,
            block_size=BLOCK_SIZE,
            created=deterministic_created(),
        )
    except MxaError as exc:
        raise CucoError(f"failed to build MXA container: {exc}") from exc


def create_mxa_from_directory(output: str | os.PathLike[str], source: str | os.PathLike[str]) -> None:
    """Write a deterministic, uncompressed MXA archive of a directory tree."""
    try:
        _create_from_directory(
            os.fspath(output),
            os.fspath(source),
            compression=COMPRESSION,
            block_size=BLOCK_SIZE,
            created=deterministic_created(),
        )
    except MxaError as exc:
        raise CucoError(f"failed to pack directory into MXA: {exc}") from exc


@contextlib.contextmanager
def open_mxa(source: Any) -> Iterator[Any]:
    """Open *source* (path or bytes) as an :class:`MxaReader`.

    MXA's reader only accepts a path, so an in-memory blob is materialised in
    a private temporary file.  The temporary file is always removed.
    """
    if isinstance(source, (bytes, bytearray, memoryview)):
        data = bytes(source)
        descriptor, temporary = tempfile.mkstemp(prefix="cuco-", suffix=".mxa")
        try:
            with os.fdopen(descriptor, "wb") as stream:
                stream.write(data)
            reader = MxaReader(temporary)
            try:
                yield reader
            finally:
                reader.close()
        finally:
            try:
                os.unlink(temporary)
            except OSError:
                pass
        return

    if isinstance(source, (str, os.PathLike)):
        path = os.fspath(source)
        if not os.path.isfile(path):
            raise CucoError(f"MXA container does not exist: {path}")
        try:
            reader = MxaReader(path)
        except MxaError as exc:
            raise CucoError(f"cannot open MXA container {path!r}: {exc}") from exc
        try:
            yield reader
        finally:
            reader.close()
        return

    raise CucoError(
        "MXA source must be a path, bytes, bytearray, or memoryview, "
        f"got {type(source).__name__}"
    )


def read_mxa_members(source: Any, *, verify: bool = True) -> dict[str, bytes]:
    """Read and return every member of an MXA container as ``path -> bytes``."""
    try:
        with open_mxa(source) as reader:
            if verify:
                reader.verify()
            return {member.path: reader.read_member(member.path) for member in reader.members}
    except MxaError as exc:
        raise CucoError(f"invalid MXA container: {exc}") from exc


def verify_mxa(source: Any) -> dict[str, Any]:
    """Fully verify an MXA container and return MXA's summary dictionary."""
    try:
        with open_mxa(source) as reader:
            return reader.verify()
    except MxaError as exc:
        raise CucoError(f"MXA verification failed: {exc}") from exc


def is_mxa(blob: bytes) -> bool:
    """True when *blob* starts with the MXA container magic."""
    return (
        isinstance(blob, (bytes, bytearray, memoryview))
        and bytes(blob[: len(MXA_MAGIC)]) == MXA_MAGIC
    )


# ---------------------------------------------------------------------------
# Text and path validation shared by the format modules.
# ---------------------------------------------------------------------------

_LINE_BREAK = re.compile(r"[\r\n]")


def validate_text(
    value: Any,
    field: str,
    *,
    allow_empty: bool = False,
    max_bytes: int | None = None,
    one_line: bool = False,
    nul_free: bool = True,
) -> str:
    """Validate and return *value* as UTF-8 text.

    ``field`` is used in error messages.  Raises :class:`CucoError` for a
    non-string, an encoding failure, an embedded NUL, an empty value when
    not allowed, a disallowed line break, or an oversized value.
    """
    if not isinstance(value, str):
        raise CucoError(f"{field} must be text, got {type(value).__name__}")
    try:
        encoded = value.encode("utf-8")
    except UnicodeEncodeError as exc:
        raise CucoError(f"{field} is not valid UTF-8: {exc}") from exc
    if nul_free and b"\x00" in encoded:
        raise CucoError(f"{field} must not contain a NUL byte")
    if not allow_empty and len(encoded) == 0:
        raise CucoError(f"{field} must not be empty")
    if max_bytes is not None and len(encoded) > max_bytes:
        raise CucoError(f"{field} is {len(encoded)} bytes; the limit is {max_bytes}")
    if one_line and _LINE_BREAK.search(value):
        raise CucoError(f"{field} must be a single line")
    return value


def validate_member_relative_path(path: Any, field: str) -> str:
    """Validate a forward-slash relative archive member path."""
    if not isinstance(path, str):
        raise CucoError(f"{field} must be text, got {type(path).__name__}")
    if path == "":
        raise CucoError(f"{field} must not be empty")
    if "\\" in path:
        raise CucoError(f"{field} {path!r} must not contain a backslash")
    if path.startswith("/"):
        raise CucoError(f"{field} {path!r} must be relative")
    if "\x00" in path:
        raise CucoError(f"{field} {path!r} must not contain a NUL byte")
    for segment in path.split("/"):
        if segment == "":
            raise CucoError(f"{field} {path!r} contains an empty path segment")
        if segment in (".", ".."):
            raise CucoError(f"{field} {path!r} contains a {segment!r} segment")
        if ":" in segment:
            raise CucoError(f"{field} {path!r} contains a drive or stream separator")
        if segment.endswith(" ") or segment.endswith("."):
            raise CucoError(
                f"{field} {path!r} has a segment with a trailing space or dot"
            )
    try:
        encoded = path.encode("utf-8")
    except UnicodeEncodeError as exc:
        raise CucoError(f"{field} {path!r} is not valid UTF-8: {exc}") from exc
    if len(encoded) > 4096:
        raise CucoError(f"{field} {path!r} exceeds 4096 UTF-8 bytes")
    return path


def parse_key_value_text(text: str, field: str = "meta") -> dict[str, str]:
    """Parse ``key=value`` text, rejecting malformed or duplicate keys."""
    validate_text(text, field, allow_empty=True)
    result: dict[str, str] = {}
    for lineno, raw in enumerate(text.splitlines(), 1):
        line = raw.strip()
        if not line or line.startswith("#"):
            continue
        if "=" not in line:
            raise CucoError(f"{field} line {lineno} is not key=value: {raw!r}")
        key, value = line.split("=", 1)
        key = key.strip()
        if not key:
            raise CucoError(f"{field} line {lineno} has an empty key")
        if "\x00" in key or "\x00" in value:
            raise CucoError(f"{field} line {lineno} contains a NUL byte")
        if key in result:
            raise CucoError(f"{field} contains duplicate key {key!r}")
        result[key] = value
    return result


def format_key_value_text(values: Mapping[str, str], field: str = "meta") -> str:
    """Render a mapping as deterministic, sorted ``key=value`` lines."""
    if not isinstance(values, Mapping):
        raise CucoError(f"{field} must be a mapping, got {type(values).__name__}")
    lines: list[str] = []
    for key in sorted(values):
        if not isinstance(key, str):
            raise CucoError(f"{field} keys must be text")
        validate_text(key, f"{field} key", one_line=True)
        value = values[key]
        if not isinstance(value, str):
            raise CucoError(f"{field} value for {key!r} must be text")
        validate_text(value, f"{field} value for {key!r}", allow_empty=True, one_line=True)
        if "=" in key:
            raise CucoError(f"{field} key {key!r} must not contain '='")
        lines.append(f"{key}={value}")
    return "\n".join(lines)


def host_arch() -> str:
    """Return the CuKernel architecture name for the host."""
    import platform

    machine = platform.machine().lower()
    if machine in ("aarch64", "arm64"):
        return "aarch64"
    return "x86_64"


def host_sys() -> str:
    """Return the CuKernel ``SYS`` value for the host."""
    return "nt" if os.name == "nt" else "posix"
