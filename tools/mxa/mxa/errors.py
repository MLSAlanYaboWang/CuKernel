"""Exception hierarchy for the MXA reference implementation."""

from __future__ import annotations

__all__ = [
    "MxaError",
    "MxaFormatError",
    "MxaValidationError",
    "MxaUnsupportedError",
    "MxaIntegrityError",
]


class MxaError(Exception):
    """Base class for all MXA errors."""


class MxaFormatError(MxaError):
    """The file is malformed or fails a mandatory container validation rule."""


class MxaValidationError(MxaFormatError):
    """A reader rejection rule of MXA section 13 was violated."""


class MxaUnsupportedError(MxaError):
    """The container uses a feature this implementation does not support."""


class MxaIntegrityError(MxaError):
    """A hash, size, or decompression check failed."""
