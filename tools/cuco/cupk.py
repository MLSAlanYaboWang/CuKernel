"""CuPk v1 — software package (``.cupk``).

A CuPk is an MXA container::

    belonging            required
    arch                 required: x86_64 | aarch64 | all
    version              required: MAJOR.MINOR.PATCH
    rely                 required, may be empty
    description          optional
    prog/<file>          required, at least one
    auto/<file>.cush     optional
    icon/{32,64,128}     optional PNG icons
    meta                 optional key=value text

The module also implements dependency resolution and the host-side install
tree documented in ``docs/formats/CUPK.md``.
"""

from __future__ import annotations

import os
import pathlib
import re
import shutil
from typing import Any

from .cuic import validate_png
from .errors import CucoError, CupkError
from .mxautil import (
    build_mxa,
    format_key_value_text,
    open_mxa,
    parse_key_value_text,
    validate_member_relative_path,
    validate_text,
)

__all__ = [
    "ARCH_VALUES",
    "PROG_EXTENSIONS",
    "build_cupk",
    "parse_cupk",
    "version_satisfies",
    "resolve_dependencies",
    "install_package",
    "remove_package",
    "scan_installed",
]

ARCH_VALUES = ("x86_64", "aarch64", "all")
PROG_EXTENSIONS = (
    ".cuex",
    ".cudl",
    ".cusl",
    ".poex",
    ".podl",
    ".posl",
    ".cudv",
    ".cuss",
    ".cucm",
)
ICON_SIZES = (32, 64, 128)
_DEPTH_LIMIT = 16
_NAME_RE = re.compile(r"[A-Za-z0-9][A-Za-z0-9._-]*\Z")
_VERSION_RE = re.compile(
    r"(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\Z"
)
_REQUIREMENT_VERSION_RE = re.compile(
    r"(0|[1-9][0-9]*)(?:\.(0|[1-9][0-9]*))?(?:\.(0|[1-9][0-9]*))?\Z"
)
_DEPENDENCY_RE = re.compile(
    r"([A-Za-z0-9][A-Za-z0-9._-]*)"
    r"(?:\s*(>=|<=|==|=|>|<)\s*([0-9][^\s]*))?\Z"
)
_RELATIONS = {">=", "<=", "=", ">", "<"}


# ---------------------------------------------------------------------------
# Field validation
# ---------------------------------------------------------------------------


def _validate_package_name(name: Any, field: str = "package name") -> str:
    if not isinstance(name, str):
        raise CucoError(f"{field} must be text, got {type(name).__name__}")
    if not _NAME_RE.fullmatch(name):
        raise CucoError(
            f"invalid {field} {name!r}: expected letters, digits, '.', '_' or '-', "
            "starting with a letter or digit"
        )
    return name


def _validate_belonging(belonging: Any) -> str:
    text = validate_text(belonging, "CuPk belonging", max_bytes=255)
    path = validate_member_relative_path(text, "CuPk belonging")
    if "/" in path:
        raise CucoError(
            f"CuPk belonging {text!r} must be a single path component"
        )
    return _validate_package_name(text, "CuPk belonging")


def _validate_arch(arch: Any) -> str:
    if not isinstance(arch, str) or arch not in ARCH_VALUES:
        raise CucoError(
            f"CuPk arch must be one of {', '.join(ARCH_VALUES)}, got {arch!r}"
        )
    return arch


def _parse_exact_version(version: Any, field: str = "CuPk version") -> tuple[int, int, int]:
    if not isinstance(version, str):
        raise CucoError(f"{field} must be text, got {type(version).__name__}")
    match = _VERSION_RE.fullmatch(version)
    if not match:
        raise CucoError(
            f"{field} {version!r} is not MAJOR.MINOR.PATCH with numeric components"
        )
    return tuple(int(part) for part in match.groups())  # type: ignore[return-value]


def _parse_requirement_version(version: Any, field: str = "dependency version") -> tuple[int, int, int]:
    if not isinstance(version, str):
        raise CucoError(f"{field} must be text, got {type(version).__name__}")
    match = _REQUIREMENT_VERSION_RE.fullmatch(version)
    if not match:
        raise CucoError(
            f"{field} {version!r} is not a numeric MAJOR[.MINOR[.PATCH]] version"
        )
    parts = [int(part) if part is not None else 0 for part in match.groups()]
    return (parts[0], parts[1], parts[2])  # type: ignore[return-value]


def _parse_dependency_line(line: str, where: str) -> dict[str, str | None]:
    if not isinstance(line, str):
        raise CucoError(f"{where} must be text")
    if "\x00" in line or "\n" in line or "\r" in line:
        raise CucoError(f"{where} must be a single NUL-free line")
    match = _DEPENDENCY_RE.fullmatch(line.strip())
    if not match:
        raise CucoError(f"{where} is not a valid dependency: {line!r}")
    name, relation, version = match.groups()
    _validate_package_name(name, f"{where} name")
    if relation is None:
        return {"name": name, "relation": ">=", "version": None}
    if relation == "==":
        relation = "="
    if relation not in _RELATIONS:
        raise CucoError(f"{where} has unsupported relation {relation!r}")
    assert version is not None
    _parse_requirement_version(version, f"{where} version")
    return {"name": name, "relation": relation, "version": version}


def _parse_rely(rely: Any, field: str = "CuPk rely") -> list[dict[str, str | None]]:
    if isinstance(rely, str):
        lines = rely.splitlines()
    elif isinstance(rely, (list, tuple)):
        lines = list(rely)
        for index, line in enumerate(lines):
            if not isinstance(line, str):
                raise CucoError(f"{field} entry {index} must be text")
    else:
        raise CucoError(
            f"{field} must be text or a list of dependency lines, got "
            f"{type(rely).__name__}"
        )
    dependencies: list[dict[str, str | None]] = []
    seen: set[str] = set()
    lineno = 0
    for line in lines:
        lineno += 1
        if not isinstance(line, str):
            raise CucoError(f"{field} line {lineno} must be text")
        if line.strip() == "":
            continue
        dependency = _parse_dependency_line(line, f"{field} line {lineno}")
        name = dependency["name"]
        assert isinstance(name, str)
        if name in seen:
            raise CucoError(f"{field} lists dependency {name!r} more than once")
        seen.add(name)
        dependencies.append(dependency)
    return dependencies


def _format_rely(dependencies: list[dict[str, str | None]]) -> str:
    lines: list[str] = []
    for dependency in dependencies:
        name = dependency["name"]
        version = dependency["version"]
        if version is None:
            lines.append(str(name))
        else:
            lines.append(f"{name} {dependency['relation']} {version}")
    return "\n".join(lines)


def _normalise_prog(prog: Any) -> dict[str, bytes]:
    if not isinstance(prog, dict):
        raise CucoError(
            f"prog must be a dict of file name -> bytes, got {type(prog).__name__}"
        )
    result: dict[str, bytes] = {}
    for key, value in prog.items():
        path = validate_member_relative_path(key, "CuPk prog member")
        extension = "." + path.rsplit(".", 1)[-1].lower() if "." in path.rsplit("/", 1)[-1] else ""
        if extension not in PROG_EXTENSIONS:
            raise CucoError(
                f"CuPk prog member {path!r} has unsupported extension "
                f"(expected {', '.join(PROG_EXTENSIONS)})"
            )
        if not isinstance(value, (bytes, bytearray, memoryview)):
            raise CucoError(f"CuPk prog member {path!r} must be bytes")
        payload = bytes(value)
        if not payload:
            raise CucoError(f"CuPk prog member {path!r} must not be empty")
        result[path] = payload
    if not result:
        raise CucoError("CuPk requires at least one prog/ member")
    return result


def _normalise_auto(auto: Any) -> dict[str, bytes]:
    if auto is None:
        return {}
    if not isinstance(auto, dict):
        raise CucoError(
            f"auto must be a dict of file name -> bytes, got {type(auto).__name__}"
        )
    result: dict[str, bytes] = {}
    for key, value in auto.items():
        path = validate_member_relative_path(key, "CuPk auto member")
        if not path.lower().endswith(".cush"):
            raise CucoError(f"CuPk auto member {path!r} must end with '.cush'")
        if not isinstance(value, (bytes, bytearray, memoryview)):
            raise CucoError(f"CuPk auto member {path!r} must be bytes")
        result[path] = bytes(value)
    return result


def _normalise_icons(icon: Any) -> dict[int, bytes]:
    if icon is None:
        return {}
    if not isinstance(icon, dict):
        raise CucoError(
            f"icon must be a dict of size -> PNG bytes, got {type(icon).__name__}"
        )
    result: dict[int, bytes] = {}
    for key, value in icon.items():
        if isinstance(key, bool) or not isinstance(key, (int, str)):
            raise CucoError(f"CuPk icon size {key!r} must be an int or digit string")
        try:
            size = int(key)
        except (TypeError, ValueError) as exc:
            raise CucoError(f"CuPk icon size {key!r} is not an integer") from exc
        if size not in ICON_SIZES:
            raise CucoError(
                f"CuPk icon size {size} is not supported; expected 32, 64 or 128"
            )
        if size in result:
            raise CucoError(f"CuPk icon size {size} was supplied more than once")
        if not isinstance(value, (bytes, bytearray, memoryview)):
            raise CucoError(f"CuPk icon {size} must be PNG bytes")
        result[size] = validate_png(bytes(value), size, f"CuPk icon {size}")
    return result


def _normalise_meta(meta: Any) -> str | None:
    if meta is None:
        return None
    if isinstance(meta, str):
        return format_key_value_text(parse_key_value_text(meta, "CuPk meta"), "CuPk meta")
    if isinstance(meta, dict):
        return format_key_value_text(meta, "CuPk meta")
    raise CucoError(
        f"CuPk meta must be a dict or key=value text, got {type(meta).__name__}"
    )


def _split_member(path: str, prefix: str, field: str) -> str:
    relative = path[len(prefix) :]
    if relative == "":
        raise CupkError(f"{field} member {path!r} has an empty name")
    return relative


# ---------------------------------------------------------------------------
# Build / parse
# ---------------------------------------------------------------------------


def build_cupk(
    belonging,
    arch,
    version,
    rely: str | list,
    prog: dict[str, bytes],
    auto: dict[str, bytes] | None,
    icon: dict[str, bytes] | None,
    description: str = "",
    meta: dict | None = None,
) -> bytes:
    """Build a canonical CuPk container and return its bytes."""
    belonging = _validate_belonging(belonging)
    arch = _validate_arch(arch)
    _parse_exact_version(version, "CuPk version")
    dependencies = _parse_rely(rely)
    description = validate_text(
        description,
        "CuPk description",
        allow_empty=True,
        max_bytes=4096,
    )
    normalised_prog = _normalise_prog(prog)
    normalised_auto = _normalise_auto(auto)
    normalised_icons = _normalise_icons(icon)
    meta_text = _normalise_meta(meta)

    members: dict[str, bytes] = {
        "belonging": belonging.encode("utf-8"),
        "arch": arch.encode("utf-8"),
        "version": version.encode("utf-8"),
        "rely": _format_rely(dependencies).encode("utf-8"),
    }
    if description:
        members["description"] = description.encode("utf-8")
    for path, payload in normalised_prog.items():
        members[f"prog/{path}"] = payload
    for path, payload in normalised_auto.items():
        members[f"auto/{path}"] = payload
    for size in ICON_SIZES:
        if size in normalised_icons:
            members[f"icon/{size}"] = normalised_icons[size]
    if meta_text is not None:
        members["meta"] = meta_text.encode("utf-8")
    return build_mxa(members)


def _decode_member(reader: Any, path: str, field: str) -> str:
    payload = reader.read_member(path)
    try:
        return payload.decode("utf-8")
    except UnicodeDecodeError as exc:
        raise CupkError(f"{field} member {path!r} is not valid UTF-8: {exc}") from exc


def parse_cupk(blob_or_path: Any) -> dict:
    """Parse and validate a CuPk.

    Returns all format fields plus ``members`` (flat ``path -> bytes``),
    ``prog``, ``auto``, ``icon``, ``dependencies``, and ``name`` (the
    belonging, which is also the install identity).
    """
    source_path = os.fspath(blob_or_path) if isinstance(blob_or_path, (str, os.PathLike)) else None
    try:
        with open_mxa(blob_or_path) as reader:
            reader.verify()
            paths = [member.path for member in reader.members]
            path_set = set(paths)

            prog_paths: list[str] = []
            auto_paths: list[str] = []
            icon_paths: list[str] = []
            unknown: list[str] = []
            for path in paths:
                if path in {"belonging", "arch", "version", "rely", "description", "meta"}:
                    continue
                if path.startswith("prog/"):
                    prog_paths.append(path)
                    continue
                if path.startswith("auto/"):
                    if not path.lower().endswith(".cush"):
                        raise CupkError(
                            f"CuPk auto member {path!r} must end with '.cush'"
                        )
                    auto_paths.append(path)
                    continue
                if path in {f"icon/{size}" for size in ICON_SIZES}:
                    icon_paths.append(path)
                    continue
                unknown.append(path)
            if unknown:
                raise CupkError("unexpected CuPk member(s): " + ", ".join(sorted(unknown)))

            for required in ("belonging", "arch", "version", "rely"):
                if required not in path_set:
                    raise CupkError(f"CuPk is missing required member {required!r}")

            belonging = _validate_belonging(
                _decode_member(reader, "belonging", "CuPk belonging")
            )
            arch = _validate_arch(_decode_member(reader, "arch", "CuPk arch"))
            version = _decode_member(reader, "version", "CuPk version")
            _parse_exact_version(version, "CuPk version")
            rely_text = _decode_member(reader, "rely", "CuPk rely")
            dependencies = _parse_rely(rely_text, "CuPk rely")

            description = ""
            if "description" in path_set:
                description = validate_text(
                    _decode_member(reader, "description", "CuPk description"),
                    "CuPk description",
                    allow_empty=True,
                    max_bytes=4096,
                )

            prog: dict[str, bytes] = {}
            if not prog_paths:
                raise CupkError("CuPk requires at least one prog/ member")
            for path in prog_paths:
                relative = _split_member(path, "prog/", "CuPk prog")
                validate_member_relative_path(relative, "CuPk prog member")
                extension = "." + relative.rsplit(".", 1)[-1].lower() if "." in relative.rsplit("/", 1)[-1] else ""
                if extension not in PROG_EXTENSIONS:
                    raise CupkError(
                        f"CuPk prog member {relative!r} has unsupported extension"
                    )
                payload = reader.read_member(path)
                if not payload:
                    raise CupkError(f"CuPk prog member {relative!r} must not be empty")
                prog[relative] = payload

            auto: dict[str, bytes] = {}
            for path in auto_paths:
                relative = _split_member(path, "auto/", "CuPk auto")
                validate_member_relative_path(relative, "CuPk auto member")
                auto[relative] = reader.read_member(path)

            icon: dict[int, bytes] = {}
            for path in icon_paths:
                size = int(path.split("/", 1)[1])
                icon[size] = validate_png(
                    reader.read_member(path), size, f"CuPk member {path}"
                )

            meta_values: dict[str, str] | None = None
            if "meta" in path_set:
                meta_values = parse_key_value_text(
                    _decode_member(reader, "meta", "CuPk meta"), "CuPk meta"
                )

            members = {member.path: reader.read_member(member.path) for member in reader.members}
            return {
                "name": belonging,
                "belonging": belonging,
                "arch": arch,
                "version": version,
                "rely": _format_rely(dependencies),
                "dependencies": dependencies,
                "description": description,
                "prog": prog,
                "auto": auto,
                "icon": icon,
                "meta": meta_values,
                "members": members,
                "member_names": sorted(paths),
                "path": source_path,
            }
    except CupkError:
        raise
    except CucoError:
        raise
    except Exception as exc:
        raise CupkError(f"invalid CuPk container: {exc}") from exc


# ---------------------------------------------------------------------------
# Versions and dependency resolution
# ---------------------------------------------------------------------------


def version_satisfies(installed: str, relation: str, required: str) -> bool:
    """Return whether *installed* satisfies ``relation required``.

    Versions are numeric components; ``1.2`` is treated as ``1.2.0``.
    Supported relations are ``>=``, ``<=``, ``=``, ``>`` and ``<``.
    """
    installed_tuple = _parse_requirement_version(installed, "installed version")
    required_tuple = _parse_requirement_version(required, "required version")
    if not isinstance(relation, str):
        raise CucoError(
            f"version relation must be text, got {type(relation).__name__}"
        )
    if relation == "==":
        relation = "="
    if relation not in _RELATIONS:
        raise CucoError(
            f"unsupported version relation {relation!r}; expected one of "
            + ", ".join(sorted(_RELATIONS))
        )
    if relation == ">=":
        return installed_tuple >= required_tuple
    if relation == "<=":
        return installed_tuple <= required_tuple
    if relation == ">":
        return installed_tuple > required_tuple
    if relation == "<":
        return installed_tuple < required_tuple
    return installed_tuple == required_tuple


def _as_package(package: Any, where: str = "package") -> dict:
    if isinstance(package, dict):
        if "dependencies" not in package:
            package = dict(package)
            package["dependencies"] = _parse_rely(package.get("rely", ""))
        return package
    if isinstance(package, (bytes, bytearray, memoryview, str, os.PathLike)):
        return parse_cupk(package)
    raise CucoError(
        f"{where} must be a parsed CuPk or an MXA path/bytes, got "
        f"{type(package).__name__}"
    )


def _package_dependencies(package: dict) -> list[dict[str, str | None]]:
    dependencies = package.get("dependencies")
    if dependencies is None:
        return _parse_rely(package.get("rely", ""))
    if not isinstance(dependencies, list):
        raise CucoError("package 'dependencies' must be a list")
    return dependencies


def _installed_version(info: Any, name: str) -> str:
    if isinstance(info, str):
        return info
    if isinstance(info, dict):
        version = info.get("version")
        if isinstance(version, str):
            return version
        package = info.get("package")
        if isinstance(package, dict) and isinstance(package.get("version"), str):
            return package["version"]
    raise CucoError(
        f"installed package {name!r} does not provide a version string"
    )


def _installed_satisfies(
    name: str,
    dependency: dict[str, str | None],
    installed: dict[str, Any],
) -> bool:
    if name not in installed:
        return False
    if dependency.get("version") is None:
        return True
    version = _installed_version(installed[name], name)
    return version_satisfies(version, str(dependency["relation"]), str(dependency["version"]))


def resolve_dependencies(
    package: Any,
    installed: dict,
    lookup,
) -> list[dict]:
    """Resolve dependencies depth-first.

    *package* is a parsed CuPk (or an MXA path/bytes).  *installed* maps
    package names to version strings or parsed packages.  *lookup(name)* must
    return an MXA blob or path for a missing package.

    Returns the packages to install in dependency-first order.  Each entry is
    a parsed CuPk dict whose ``name`` is the dependency name.  Already
    installed, satisfying packages are skipped (not reinstalled).  Cycles,
    missing dependencies, and chains deeper than 16 are rejected.
    """
    root = _as_package(package)
    if not isinstance(installed, dict):
        raise CucoError(
            f"installed must be a dict, got {type(installed).__name__}"
        )
    resolved: list[dict] = []
    scheduled: dict[str, dict] = {}
    visiting: list[str] = []
    root_name = root.get("name") or root.get("belonging")
    if isinstance(root_name, str):
        visiting.append(root_name)

    def walk(current: dict, depth: int, chain: list[str]) -> None:
        if depth > _DEPTH_LIMIT:
            raise CucoError(
                f"dependency chain exceeds {_DEPTH_LIMIT} levels: "
                + " -> ".join(chain)
            )
        for dependency in _package_dependencies(current):
            name = dependency.get("name")
            if not isinstance(name, str):
                raise CucoError("dependency entry has no package name")
            if _installed_satisfies(name, dependency, installed):
                continue
            if name in visiting:
                cycle = " -> ".join(visiting + [name])
                raise CucoError(f"dependency cycle detected: {cycle}")
            if name in scheduled:
                already = scheduled[name]
                if dependency.get("version") is None:
                    continue
                version = already.get("version")
                if isinstance(version, str) and version_satisfies(
                    version,
                    str(dependency["relation"]),
                    str(dependency["version"]),
                ):
                    continue
                raise CucoError(
                    f"conflicting dependencies for {name!r}: already resolved to "
                    f"{version!r}, which does not satisfy "
                    f"{dependency['relation']} {dependency['version']}"
                )
            if lookup is None:
                requirement = name
                if dependency.get("version") is not None:
                    requirement = f"{name} {dependency['relation']} {dependency['version']}"
                raise CucoError(
                    f"missing dependency {requirement!r}: no lookup callback was provided"
                )
            try:
                source = lookup(name)
            except CucoError:
                raise
            except Exception as exc:
                raise CucoError(f"lookup for dependency {name!r} failed: {exc}") from exc
            if source is None:
                requirement = name
                if dependency.get("version") is not None:
                    requirement = f"{name} {dependency['relation']} {dependency['version']}"
                raise CucoError(f"missing dependency {requirement!r}")
            child = _as_package(source, f"dependency {name!r}")
            child_name = child.get("name") or child.get("belonging")
            if child_name != name:
                raise CucoError(
                    f"lookup({name!r}) returned package {child_name!r}"
                )
            version = child.get("version")
            if not isinstance(version, str):
                raise CucoError(f"dependency {name!r} has no version")
            if dependency.get("version") is not None and not version_satisfies(
                version, str(dependency["relation"]), str(dependency["version"])
            ):
                raise CucoError(
                    f"dependency {name!r} resolved to version {version}, which does "
                    f"not satisfy {dependency['relation']} {dependency['version']}"
                )
            visiting.append(name)
            walk(child, depth + 1, chain + [name])
            visiting.pop()
            scheduled[name] = child
            resolved.append(child)

    walk(root, 0, [str(root_name)] if root_name else [])
    return resolved


# ---------------------------------------------------------------------------
# Install / remove
# ---------------------------------------------------------------------------


def _read_installed_text(path: pathlib.Path) -> str | None:
    if not path.is_file():
        return None
    try:
        text = path.read_bytes().decode("utf-8")
    except UnicodeDecodeError as exc:
        raise CupkError(f"installed package file {path} is not valid UTF-8: {exc}") from exc
    # Host text editors and Path.write_text may add platform line endings.
    return text.replace("\r\n", "\n").replace("\r", "\n").rstrip("\n")


def scan_installed(target_root: str | os.PathLike[str]) -> dict[str, dict]:
    """Return ``name -> metadata`` for every installed package under *target_root*."""
    root = pathlib.Path(target_root)
    application_root = root / "software" / "application"
    result: dict[str, dict] = {}
    if not application_root.is_dir():
        return result
    for entry in sorted(application_root.iterdir(), key=lambda item: item.name):
        if not entry.is_dir():
            continue
        belonging = _read_installed_text(entry / "belonging")
        name = belonging if belonging is not None else entry.name
        try:
            _validate_package_name(name)
        except CucoError as exc:
            raise CupkError(f"installed package directory {entry} is invalid: {exc}") from exc
        if belonging is not None and belonging != entry.name:
            raise CupkError(
                f"installed package directory {entry.name!r} declares belonging "
                f"{belonging!r}"
            )
        version = _read_installed_text(entry / "version")
        if version is not None:
            _parse_exact_version(version, f"installed package {name!r} version")
        arch = _read_installed_text(entry / "arch")
        if arch is not None:
            _validate_arch(arch)
        rely = _read_installed_text(entry / "rely")
        dependencies = _parse_rely(rely or "", f"installed package {name!r} rely")
        result[name] = {
            "name": name,
            "belonging": belonging or name,
            "version": version,
            "arch": arch,
            "rely": rely or "",
            "dependencies": dependencies,
            "path": str(entry),
        }
    return result


def _write_tree(package: dict, target_root: pathlib.Path) -> dict:
    belonging = _validate_belonging(package.get("belonging"))
    application_root = target_root / "software" / "application"
    destination = application_root / belonging

    if destination.exists():
        if not destination.is_dir():
            raise CupkError(f"install destination is not a directory: {destination}")
        shutil.rmtree(destination)
    for name in ("prog", "auto", "icon"):
        (destination / name).mkdir(parents=True, exist_ok=True)

    prog = package.get("prog")
    auto = package.get("auto") or {}
    icon = package.get("icon") or {}
    if not isinstance(prog, dict) or not prog:
        raise CupkError(f"package {belonging!r} has no prog members")
    for relative, payload in prog.items():
        relative = validate_member_relative_path(relative, "prog member")
        target = destination / "prog" / pathlib.PurePosixPath(relative)
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_bytes(bytes(payload))
    for relative, payload in auto.items():
        relative = validate_member_relative_path(relative, "auto member")
        target = destination / "auto" / pathlib.PurePosixPath(relative)
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_bytes(bytes(payload))
    for size, payload in icon.items():
        if int(size) not in ICON_SIZES:
            raise CupkError(f"package {belonging!r} has unsupported icon size {size}")
        (destination / "icon" / str(int(size))).write_bytes(bytes(payload))

    version = package.get("version")
    if not isinstance(version, str):
        raise CupkError(f"package {belonging!r} has no version")
    _parse_exact_version(version, f"package {belonging!r} version")
    arch = _validate_arch(package.get("arch"))
    dependencies = _package_dependencies(package)
    rely_text = _format_rely(dependencies)

    (destination / "version").write_bytes(version.encode("utf-8"))
    (destination / "belonging").write_bytes(belonging.encode("utf-8"))
    (destination / "rely").write_bytes(rely_text.encode("utf-8"))
    (destination / "arch").write_bytes(arch.encode("utf-8"))

    installed_blob = build_cupk(
        belonging,
        arch,
        version,
        rely_text,
        prog,
        auto or None,
        icon or None,
        str(package.get("description", "")),
        package.get("meta"),
    )
    (destination / "installed.cupk").write_bytes(installed_blob)

    return {
        "name": belonging,
        "belonging": belonging,
        "version": version,
        "arch": arch,
        "rely": rely_text,
        "path": str(destination),
    }


def install_package(
    package_blob,
    target_root: pathlib.Path,
    installed: dict | None = None,
    lookup=None,
    force: bool = False,
    *,
    name: str | None = None,
) -> dict:
    """Install a CuPk and its dependencies under *target_root*.

    The install tree is::

        software/application/<belonging>/{prog,auto,icon}/
        software/application/<belonging>/{version,belonging,rely,arch}
        software/application/<belonging>/installed.cupk

    Existing packages are not reinstalled when the installed version already
    satisfies the requested one, unless *force* is true.  Returns a summary
    whose ``installed`` key reports whether the package tree was written.
    """
    root = pathlib.Path(target_root)
    root.mkdir(parents=True, exist_ok=True)
    package = parse_cupk(package_blob)
    package_name = package["name"]
    if name is not None and name != package_name:
        raise CucoError(
            f"install name {name!r} does not match package belonging "
            f"{package_name!r}"
        )

    known = scan_installed(root)
    if installed is not None:
        if not isinstance(installed, dict):
            raise CucoError(
                f"installed must be a dict, got {type(installed).__name__}"
            )
        known.update(installed)

    if not force and package_name in known:
        existing_version = _installed_version(known[package_name], package_name)
        if version_satisfies(existing_version, ">=", package["version"]):
            return {
                "name": package_name,
                "belonging": package["belonging"],
                "version": existing_version,
                "arch": known[package_name].get("arch")
                if isinstance(known[package_name], dict)
                else package["arch"],
                "path": str(root / "software" / "application" / package["belonging"]),
                "installed": False,
                "reason": "already installed",
                "dependencies": [],
            }

    resolution = resolve_dependencies(package, known, lookup)
    installed_dependencies: list[str] = []
    for dependency in resolution:
        dependency_name = dependency["name"]
        summary = _write_tree(dependency, root)
        known[dependency_name] = summary
        installed_dependencies.append(dependency_name)

    summary = _write_tree(package, root)
    known[package_name] = summary
    return {
        **summary,
        "installed": True,
        "dependencies": installed_dependencies,
    }


def remove_package(
    name: str,
    target_root: str | os.PathLike[str],
    force: bool = False,
) -> bool:
    """Remove an installed package tree.

    Returns ``False`` when the package is not installed.  Refuses to remove a
    package that another installed package depends on unless *force* is true.
    """
    _validate_package_name(name)
    root = pathlib.Path(target_root)
    application_root = root / "software" / "application"
    destination = application_root / name
    if not destination.exists():
        return False
    if not destination.is_dir():
        raise CupkError(f"installed package path is not a directory: {destination}")

    if not force:
        installed = scan_installed(root)
        dependents = []
        for other_name, info in installed.items():
            if other_name == name:
                continue
            for dependency in info.get("dependencies", []):
                if dependency.get("name") == name:
                    dependents.append(other_name)
                    break
        if dependents:
            raise CupkError(
                f"cannot remove {name!r}; required by installed package(s): "
                + ", ".join(sorted(dependents))
                + " (use force=True to override)"
            )

    shutil.rmtree(destination)
    return True
