"""Exception hierarchy for the ``cuco`` host toolkit.

Every validation failure raises :class:`CucoError` (or a subclass) with a
message that names the offending field or member.  The toolkit deliberately
never falls back to a best-effort interpretation of malformed input.
"""

from __future__ import annotations

__all__ = [
    "CucoError",
    "CucmError",
    "CushError",
    "CupkError",
    "CuicError",
    "ZipError",
]


class CucoError(Exception):
    """Base class for all cuco errors."""


class CucmError(CucoError):
    """A CuCm container is malformed or fails validation."""


class CushError(CucoError):
    """A CuSh script is malformed."""


class CupkError(CucoError):
    """A CuPk container is malformed or fails validation."""


class CuicError(CucoError):
    """A CuIc container or embedded PNG is malformed."""


class ZipError(CucoError):
    """A zip archive operation failed."""
