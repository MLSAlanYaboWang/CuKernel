"""MXA (Modern eXchange Archive) format v1.0 — Python reference implementation.

Public API::

    from mxa import MxaReader, build_archive, create_archive

    payload = build_archive({"a.txt": b"hello"})
    create_archive("example.mxa", {"a.txt": b"hello"})

    with MxaReader("example.mxa") as archive:
        print(archive.probe())
        print(archive.read_member("a.txt"))
        archive.verify()
"""

from __future__ import annotations

from .errors import (
    MxaError,
    MxaFormatError,
    MxaIntegrityError,
    MxaUnsupportedError,
    MxaValidationError,
)
from .reader import MxaReader, probe, read_fixed_header
from .writer import (
    SourceMember,
    build_archive,
    create_archive,
    create_from_directory,
)

__version__ = "0.1.0"

__all__ = [
    "__version__",
    "MxaReader",
    "probe",
    "read_fixed_header",
    "SourceMember",
    "build_archive",
    "create_archive",
    "create_from_directory",
    "MxaError",
    "MxaFormatError",
    "MxaValidationError",
    "MxaUnsupportedError",
    "MxaIntegrityError",
]
