"""Command line interface for ``python -m cuco``."""

from __future__ import annotations

import argparse
import json
import os
import pathlib
import sys
from typing import Any

from .cucm import ARCHITECTURES, build_cucm, parse_cucm
from .cudv import build_cudv, parse_cudv
from .cuic import ICON_SIZES, build_cuic, parse_cuic
from .cupk import (
    ARCH_VALUES,
    build_cupk,
    install_package,
    parse_cupk,
    remove_package,
    scan_installed,
)
from .cush import check_script, run_script
from .errors import CucoError
from .mxautil import parse_key_value_text, verify_mxa
from .zipper import FORMATS, pack_directory, unpack_archive, unzip_path, zip_path

__all__ = ["main", "build_parser"]


def _write(path: pathlib.Path, data: bytes) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(data)


def _read(path_arg: str) -> bytes:
    path = pathlib.Path(path_arg)
    if not path.is_file():
        raise CucoError(f"file does not exist: {path}")
    return path.read_bytes()


def _read_text(path_arg: str) -> str:
    try:
        return _read(path_arg).decode("utf-8")
    except UnicodeDecodeError as exc:
        raise CucoError(f"{path_arg} is not valid UTF-8: {exc}") from exc


def _assignments(values: list[str], option: str) -> dict[str, bytes]:
    result: dict[str, bytes] = {}
    for value in values:
        if "=" not in value:
            raise CucoError(f"{option} expects NAME=FILE, got {value!r}")
        name, filename = value.split("=", 1)
        if not name:
            raise CucoError(f"{option} has an empty name in {value!r}")
        if name in result:
            raise CucoError(f"{option} repeats name {name!r}")
        result[name] = _read(filename)
    return result


def _json(value: Any) -> str:
    return json.dumps(value, indent=2, sort_keys=True, default=str)


# ---------------------------------------------------------------------------
# cucm
# ---------------------------------------------------------------------------


def _cmd_cucm_build(args: argparse.Namespace) -> int:
    meta = None
    if args.meta:
        meta = parse_key_value_text(_read_text(args.meta), "CuCm meta")
    blob = build_cucm(
        args.name,
        args.description,
        {"x86_64": _read(args.x86_64), "aarch64": _read(args.aarch64)},
        meta,
    )
    _write(pathlib.Path(args.output), blob)
    print(f"created {args.output} ({len(blob)} bytes)")
    return 0


def _cmd_cucm_inspect(args: argparse.Namespace) -> int:
    parsed = parse_cucm(args.file)
    if args.json:
        print(
            _json(
                {
                    "name": parsed["name"],
                    "description": parsed["description"],
                    "meta": parsed["meta"],
                    "members": {
                        arch: len(payload)
                        for arch, payload in parsed["members"].items()
                    },
                    "member_names": parsed["member_names"],
                }
            )
        )
        return 0
    print(f"name:        {parsed['name']}")
    print(f"description: {parsed['description']}")
    for arch in ARCHITECTURES:
        if arch in parsed["members"]:
            print(f"{arch}: {len(parsed['members'][arch])} bytes")
    if parsed["meta"]:
        for key, value in sorted(parsed["meta"].items()):
            print(f"meta {key}={value}")
    return 0


def _cmd_cucm_extract(args: argparse.Namespace) -> int:
    destination = pathlib.Path(args.destination)
    if args.arch:
        parsed = parse_cucm(args.file)
        payload = parsed["select"](args.arch)
        if destination.exists() and destination.is_dir():
            destination = destination / f"{parsed['name']}.bin"
        _write(destination, payload)
        print(f"wrote {args.arch} payload ({len(payload)} bytes) to {destination}")
        return 0
    written = unpack_archive(args.file, destination)
    print(f"extracted {len(written)} member(s) to {destination}")
    return 0


# ---------------------------------------------------------------------------
# cush
# ---------------------------------------------------------------------------


def _cmd_cush_check(args: argparse.Namespace) -> int:
    text = _read_text(args.file)
    errors = check_script(text, args.file)
    for error in errors:
        print(error, file=sys.stderr)
    if errors:
        return 2
    print(f"OK: {args.file}")
    return 0


def _cmd_cush_run(args: argparse.Namespace) -> int:
    text = _read_text(args.file)
    environment: dict[str, str] = dict(os.environ)
    for assignment in args.set:
        if "=" not in assignment:
            raise CucoError(f"--set expects NAME=VALUE, got {assignment!r}")
        name, value = assignment.split("=", 1)
        if not name:
            raise CucoError("--set has an empty variable name")
        environment[name] = value

    mode = "dry-run" if args.dry_run else "run"

    def dispatch(command: str, argument: str, env: dict) -> int:
        line = f"[{mode}] {command}"
        if argument:
            line += f" {argument}"
        print(line)
        return 0

    status = run_script(text, environment, dispatch, args.file)
    print(f"status {status}")
    return status


# ---------------------------------------------------------------------------
# cupk
# ---------------------------------------------------------------------------


def _cmd_cupk_build(args: argparse.Namespace) -> int:
    prog = _assignments(args.prog, "--prog")
    auto = _assignments(args.auto, "--auto") if args.auto else None
    icon = _assignments(args.icon, "--icon") if args.icon else None
    meta = None
    if args.meta:
        meta = parse_key_value_text(_read_text(args.meta), "CuPk meta")
    blob = build_cupk(
        args.belonging,
        args.arch,
        args.version,
        args.rely,
        prog,
        auto,
        icon,
        args.description,
        meta,
    )
    _write(pathlib.Path(args.output), blob)
    print(f"created {args.output} ({len(blob)} bytes)")
    return 0


def _cmd_cupk_inspect(args: argparse.Namespace) -> int:
    parsed = parse_cupk(args.file)
    summary = {
        "name": parsed["name"],
        "belonging": parsed["belonging"],
        "arch": parsed["arch"],
        "version": parsed["version"],
        "rely": parsed["rely"],
        "dependencies": parsed["dependencies"],
        "description": parsed["description"],
        "prog": sorted(parsed["prog"]),
        "auto": sorted(parsed["auto"]),
        "icon": {str(size): len(payload) for size, payload in sorted(parsed["icon"].items())},
        "meta": parsed["meta"],
        "member_names": parsed["member_names"],
    }
    if args.json:
        print(_json(summary))
        return 0
    print(f"name:        {summary['name']}")
    print(f"belonging:   {summary['belonging']}")
    print(f"version:     {summary['version']}")
    print(f"arch:        {summary['arch']}")
    print(f"rely:        {summary['rely'] or '(none)'}")
    if summary["description"]:
        print(f"description: {summary['description']}")
    print("prog:        " + (", ".join(summary["prog"]) or "(none)"))
    print("auto:        " + (", ".join(summary["auto"]) or "(none)"))
    print(
        "icon:        "
        + (", ".join(sorted(summary["icon"], key=int)) or "(none)")
    )
    return 0


def _cmd_cupk_verify(args: argparse.Namespace) -> int:
    parsed = parse_cupk(args.file)
    verify_mxa(args.file)
    print(f"OK: {args.file} ({len(parsed['member_names'])} members)")
    return 0


# ---------------------------------------------------------------------------
# cuic
# ---------------------------------------------------------------------------


def _cmd_cuic_build(args: argparse.Namespace) -> int:
    pngs = {
        32: _read(args.png32),
        64: _read(args.png64),
        128: _read(args.png128),
    }
    blob = build_cuic(pngs)
    _write(pathlib.Path(args.output), blob)
    print(f"created {args.output} ({len(blob)} bytes)")
    return 0


def _cmd_cuic_inspect(args: argparse.Namespace) -> int:
    icons = parse_cuic(args.file)
    if args.json:
        print(_json({str(size): len(payload) for size, payload in sorted(icons.items())}))
        return 0
    for size in ICON_SIZES:
        print(f"{size}x{size}: {len(icons[size])} bytes")
    return 0


# ---------------------------------------------------------------------------
# cudv
# ---------------------------------------------------------------------------


def _cmd_cudv_build(args: argparse.Namespace) -> int:
    payloads = {"x86_64": _read(args.x86), "aarch64": _read(args.arm)}
    driver = {}
    for item in args.driver:
        key, separator, value = item.partition("=")
        if not separator or not key:
            raise CucoError(f"--driver expects KEY=VALUE, got {item!r}")
        driver[key] = value
    resources = {}
    for item in args.resource:
        if "=" not in item:
            raise CucoError(f"--resource expects PATH=FILE, got {item!r}")
        path, source = item.split("=", 1)
        resources[f"resource/{path.lstrip('/')}"] = _read(source)
    blob = build_cudv(args.name, args.description, payloads,
                      driver=driver, resources=resources)
    _write(pathlib.Path(args.output), blob)
    print(f"created {args.output} ({len(blob)} bytes)")
    return 0


def _cmd_cudv_inspect(args: argparse.Namespace) -> int:
    info = parse_cudv(args.file)
    if args.json:
        print(_json({key: info[key] for key in
                     ("name", "description", "driver", "meta",
                      "member_names")}))
        return 0
    print(f"name: {info['name']}")
    print(f"description: {info['description']}")
    print(f"driver: {info['driver']}")
    for arch, payload in info["payloads"].items():
        print(f"{arch}: {len(payload)} bytes")
    for path in info["resources"]:
        print(f"resource: {path}")
    return 0


# ---------------------------------------------------------------------------
# zip / pack
# ---------------------------------------------------------------------------


def _cmd_zip(args: argparse.Namespace) -> int:
    destination = zip_path(args.source, args.destination)
    print(f"created {destination}")
    return 0


def _cmd_unzip(args: argparse.Namespace) -> int:
    written = unzip_path(args.source, args.destination)
    print(f"extracted {len(written)} member(s) to {args.destination}")
    return 0


def _cmd_pack(args: argparse.Namespace) -> int:
    destination = pack_directory(args.source, args.destination, args.format)
    print(f"created {destination}")
    return 0


def _cmd_unpack(args: argparse.Namespace) -> int:
    written = unpack_archive(args.source, args.destination)
    print(f"extracted {len(written)} member(s) to {args.destination}")
    return 0


# ---------------------------------------------------------------------------
# cup
# ---------------------------------------------------------------------------


def _repo_lookup(repositories: list[str]):
    def lookup(name: str):
        for repository in repositories:
            directory = pathlib.Path(repository)
            for suffix in (".cupk", ".mxa"):
                candidate = directory / f"{name}{suffix}"
                if candidate.is_file():
                    return candidate
        return None

    return lookup


def _cmd_cup_install(args: argparse.Namespace) -> int:
    lookup = _repo_lookup(args.repo) if args.repo else None
    summary = install_package(
        pathlib.Path(args.file),
        pathlib.Path(args.root),
        lookup=lookup,
        force=args.force,
    )
    if summary.get("installed"):
        print(
            f"installed {summary['name']} {summary['version']} "
            f"({summary['arch']}) at {summary['path']}"
        )
        if summary.get("dependencies"):
            print("installed dependencies: " + ", ".join(summary["dependencies"]))
    else:
        print(f"{summary['name']} {summary['version']} is already installed")
    return 0


def _cmd_cup_remove(args: argparse.Namespace) -> int:
    removed = remove_package(args.name, pathlib.Path(args.root), force=args.force)
    if not removed:
        print(f"{args.name} is not installed", file=sys.stderr)
        return 1
    print(f"removed {args.name}")
    return 0


def _cmd_cup_list(args: argparse.Namespace) -> int:
    installed = scan_installed(pathlib.Path(args.root))
    if not installed:
        print("(no packages installed)")
        return 0
    for name in sorted(installed):
        info = installed[name]
        print(
            f"{name}\t{info.get('version') or '?'}\t"
            f"{info.get('arch') or '?'}\t{info.get('belonging')}"
        )
    return 0


def _cmd_cup_info(args: argparse.Namespace) -> int:
    installed = scan_installed(pathlib.Path(args.root))
    if args.name not in installed:
        print(f"{args.name} is not installed", file=sys.stderr)
        return 1
    info = installed[args.name]
    installed_path = pathlib.Path(info["path"]) / "installed.cupk"
    package = None
    if installed_path.is_file():
        package = parse_cupk(installed_path)
    if args.json:
        package_summary = None
        if package is not None:
            package_summary = {
                "name": package["name"],
                "belonging": package["belonging"],
                "arch": package["arch"],
                "version": package["version"],
                "rely": package["rely"],
                "dependencies": package["dependencies"],
                "description": package["description"],
                "prog": sorted(package["prog"]),
                "auto": sorted(package["auto"]),
                "icon": sorted(package["icon"]),
                "meta": package["meta"],
            }
        print(_json({"installed": info, "package": package_summary}))
        return 0
    print(f"name:        {info['name']}")
    print(f"version:     {info.get('version') or '(unknown)'}")
    print(f"arch:        {info.get('arch') or '(unknown)'}")
    print(f"belonging:   {info.get('belonging')}")
    print(f"rely:        {info.get('rely') or '(none)'}")
    print(f"path:        {info['path']}")
    if package is not None:
        if package["description"]:
            print(f"description: {package['description']}")
        print("prog:        " + (", ".join(sorted(package["prog"])) or "(none)"))
        print("auto:        " + (", ".join(sorted(package["auto"])) or "(none)"))
    return 0


# ---------------------------------------------------------------------------
# parser
# ---------------------------------------------------------------------------


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        prog="cuco",
        description="CuKernel Beta 1.1.0 host toolkit: CuCm, CuSh, CuPk, CuIc, CuZipper, CuPackage.",
    )
    parser.add_argument("--version", action="version", version="cuco 2026Y12M")
    groups = parser.add_subparsers(dest="group", required=True)

    # -- cucm -------------------------------------------------------------
    cucm = groups.add_parser("cucm", help="CuCm command modules")
    cucm_sub = cucm.add_subparsers(dest="action", required=True)
    build = cucm_sub.add_parser("build", help="build a .cucm")
    build.add_argument("output")
    build.add_argument("--name", required=True)
    build.add_argument("--description", required=True)
    build.add_argument("--x86_64", required=True, dest="x86_64")
    build.add_argument("--aarch64", required=True, dest="aarch64")
    build.add_argument("--meta", default=None, help="key=value text file")
    build.set_defaults(func=_cmd_cucm_build)
    inspect = cucm_sub.add_parser("inspect", help="inspect a .cucm")
    inspect.add_argument("file")
    inspect.add_argument("--json", action="store_true")
    inspect.set_defaults(func=_cmd_cucm_inspect)
    extract = cucm_sub.add_parser("extract", help="extract a .cucm")
    extract.add_argument("file")
    extract.add_argument("destination")
    extract.add_argument("--arch", choices=ARCHITECTURES, default=None)
    extract.set_defaults(func=_cmd_cucm_extract)

    # -- cush -------------------------------------------------------------
    cush = groups.add_parser("cush", help="CuSh scripts")
    cush_sub = cush.add_subparsers(dest="action", required=True)
    check = cush_sub.add_parser("check", help="check script syntax")
    check.add_argument("file")
    check.set_defaults(func=_cmd_cush_check)
    run = cush_sub.add_parser("run", help="run a script with a host stub dispatcher")
    run.add_argument("file")
    run.add_argument("--dry-run", action="store_true")
    run.add_argument("--set", action="append", default=[], metavar="NAME=VALUE")
    run.set_defaults(func=_cmd_cush_run)

    # -- cupk -------------------------------------------------------------
    cupk = groups.add_parser("cupk", help="CuPk software packages")
    cupk_sub = cupk.add_subparsers(dest="action", required=True)
    build = cupk_sub.add_parser("build", help="build a .cupk")
    build.add_argument("output")
    build.add_argument("--belonging", required=True)
    build.add_argument("--arch", required=True, choices=ARCH_VALUES)
    build.add_argument("--version", required=True)
    build.add_argument("--rely", default="", help="newline-separated dependency lines")
    build.add_argument("--prog", action="append", required=True, metavar="NAME=FILE")
    build.add_argument("--auto", action="append", default=[], metavar="NAME=FILE")
    build.add_argument("--icon", action="append", default=[], metavar="SIZE=FILE")
    build.add_argument("--description", default="")
    build.add_argument("--meta", default=None, help="key=value text file")
    build.set_defaults(func=_cmd_cupk_build)
    inspect = cupk_sub.add_parser("inspect", help="inspect a .cupk")
    inspect.add_argument("file")
    inspect.add_argument("--json", action="store_true")
    inspect.set_defaults(func=_cmd_cupk_inspect)
    verify = cupk_sub.add_parser("verify", help="verify a .cupk")
    verify.add_argument("file")
    verify.set_defaults(func=_cmd_cupk_verify)

    # -- cuic -------------------------------------------------------------
    cuic = groups.add_parser("cuic", help="CuIc icon archives")
    cuic_sub = cuic.add_subparsers(dest="action", required=True)
    build = cuic_sub.add_parser("build", help="build a .cuic")
    build.add_argument("output")
    build.add_argument("--32", dest="png32", required=True, metavar="FILE")
    build.add_argument("--64", dest="png64", required=True, metavar="FILE")
    build.add_argument("--128", dest="png128", required=True, metavar="FILE")
    build.set_defaults(func=_cmd_cuic_build)
    inspect = cuic_sub.add_parser("inspect", help="inspect a .cuic")
    inspect.add_argument("file")
    inspect.add_argument("--json", action="store_true")
    inspect.set_defaults(func=_cmd_cuic_inspect)

    # -- cudv -------------------------------------------------------------
    cudv = groups.add_parser("cudv", help="CuDv driver packages")
    cudv_sub = cudv.add_subparsers(dest="action", required=True)
    build = cudv_sub.add_parser("build", help="build a .cudv")
    build.add_argument("output")
    build.add_argument("--name", required=True)
    build.add_argument("--description", required=True)
    build.add_argument("--x86", required=True, metavar="FILE")
    build.add_argument("--arm", required=True, metavar="FILE")
    build.add_argument("--driver", action="append", default=[],
                       metavar="KEY=VALUE")
    build.add_argument("--resource", action="append", default=[],
                       metavar="PATH=FILE")
    build.set_defaults(func=_cmd_cudv_build)
    inspect = cudv_sub.add_parser("inspect", help="inspect a .cudv")
    inspect.add_argument("file")
    inspect.add_argument("--json", action="store_true")
    inspect.set_defaults(func=_cmd_cudv_inspect)
    verify = cudv_sub.add_parser("verify", help="verify a .cudv")
    verify.add_argument("file")
    verify.set_defaults(func=_cmd_cudv_inspect)

    # -- zipper -----------------------------------------------------------
    zip_parser = groups.add_parser("zip", help="create a .zip")
    zip_parser.add_argument("source")
    zip_parser.add_argument("destination")
    zip_parser.set_defaults(func=_cmd_zip)

    unzip_parser = groups.add_parser("unzip", help="extract a .zip")
    unzip_parser.add_argument("source")
    unzip_parser.add_argument("destination")
    unzip_parser.set_defaults(func=_cmd_unzip)

    pack_parser = groups.add_parser("pack", help="pack a directory")
    pack_parser.add_argument("source")
    pack_parser.add_argument("destination")
    pack_parser.add_argument("--format", choices=FORMATS, default=None)
    pack_parser.set_defaults(func=_cmd_pack)

    unpack_parser = groups.add_parser("unpack", help="extract any supported archive")
    unpack_parser.add_argument("source")
    unpack_parser.add_argument("destination")
    unpack_parser.set_defaults(func=_cmd_unpack)

    # -- cup --------------------------------------------------------------
    cup = groups.add_parser("cup", help="install, remove, list and inspect packages")
    cup_sub = cup.add_subparsers(dest="action", required=True)
    install = cup_sub.add_parser("install", help="install a .cupk")
    install.add_argument("file")
    install.add_argument("--root", required=True)
    install.add_argument("--repo", action="append", default=[])
    install.add_argument("--force", action="store_true")
    install.set_defaults(func=_cmd_cup_install)
    remove = cup_sub.add_parser("remove", help="remove an installed package")
    remove.add_argument("name")
    remove.add_argument("--root", required=True)
    remove.add_argument("--force", action="store_true")
    remove.set_defaults(func=_cmd_cup_remove)
    listing = cup_sub.add_parser("list", help="list installed packages")
    listing.add_argument("--root", required=True)
    listing.set_defaults(func=_cmd_cup_list)
    info = cup_sub.add_parser("info", help="show one installed package")
    info.add_argument("name")
    info.add_argument("--root", required=True)
    info.add_argument("--json", action="store_true")
    info.set_defaults(func=_cmd_cup_info)

    # -- help -------------------------------------------------------------
    help_parser = groups.add_parser("help", help="show help")
    help_parser.add_argument("topic", nargs="?", default=None)
    help_parser.set_defaults(func=lambda args: _cmd_help(parser, groups, args))

    return parser


def _cmd_help(
    parser: argparse.ArgumentParser,
    groups: argparse._SubParsersAction,  # type: ignore[name-defined]
    args: argparse.Namespace,
) -> int:
    if args.topic and args.topic in groups.choices:
        groups.choices[args.topic].print_help()
    else:
        parser.print_help()
    return 0


def main(argv: list[str] | None = None) -> int:
    parser = build_parser()
    try:
        args = parser.parse_args(argv)
    except SystemExit as exc:
        return int(exc.code or 0)
    try:
        return int(args.func(args) or 0)
    except CucoError as exc:
        print(f"cuco: error: {exc}", file=sys.stderr)
        return 1
    except OSError as exc:
        print(f"cuco: error: {exc}", file=sys.stderr)
        return 1
