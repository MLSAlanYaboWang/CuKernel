"""binaryCast - convert host binaries into CuKernel Cu formats.

Public entry points live in :mod:`binarycast.binarycast`.  The package does
not execute, emulate, or load the input; it only parses host binary headers
and emits MXA-wrapped CuEx/CuDL/CuSL containers.
"""

from __future__ import annotations

from .common import (  # noqa: F401 - re-exported for callers
    ARCH_AARCH64,
    ARCH_NAMES,
    ARCH_X86_64,
    BinaryCastError,
    ConversionImage,
    ConvertOptions,
    KIND_NAMES,
    SYS_CU,
    SYS_NAMES,
    SYS_NT,
    SYS_POSIX,
    TOOL_ID,
)

__version__ = "1.1.0"
__all__ = [
    "ARCH_AARCH64",
    "ARCH_NAMES",
    "ARCH_X86_64",
    "BinaryCastError",
    "ConversionImage",
    "ConvertOptions",
    "KIND_NAMES",
    "SYS_CU",
    "SYS_NAMES",
    "SYS_NT",
    "SYS_POSIX",
    "TOOL_ID",
    "__version__",
]
