"""cuco — CuKernel Cooper 2026Y12M host toolkit.

Stable public API for CuCm, CuSh, CuPk, CuIc, CuZipper and CuPackage::

    from cuco import build_cucm, parse_cucm
    blob = build_cucm("Hello", "say hello",
                      {"x86_64": x86, "aarch64": arm})
    command = parse_cucm(blob)
    payload = command["select"]("x86_64")

Run the command line interface from the repository's ``tools`` directory::

    python -m cuco --help
"""

from __future__ import annotations

from .errors import CucoError
from .cucm import build_cucm, parse_cucm
from .cudv import build_cudv, parse_cudv
from .cuic import (build_cuic, pack_rgba, parse_cuic, parse_cuic_rgba,
                   validate_png, validate_rgba)
from .cupk import (
    build_cupk,
    install_package,
    parse_cupk,
    remove_package,
    resolve_dependencies,
    scan_installed,
    version_satisfies,
)
from .cush import check_script, run_script
from .zipper import pack_directory, unpack_archive, unzip_path, zip_path

__version__ = "2026Y12M"

__all__ = [
    "__version__",
    "CucoError",
    # CuCm
    "build_cucm",
    "parse_cucm",
    # CuSh
    "run_script",
    "check_script",
    # CuPk / CuPackage
    "build_cupk",
    "parse_cupk",
    "version_satisfies",
    "resolve_dependencies",
    "install_package",
    "remove_package",
    "scan_installed",
    # CuIc
    "build_cuic",
    "parse_cuic",
    "parse_cuic_rgba",
    "pack_rgba",
    "validate_png",
    "validate_rgba",
    # CuDv
    "build_cudv",
    "parse_cudv",
    # CuZipper
    "zip_path",
    "unzip_path",
    "pack_directory",
    "unpack_archive",
]
