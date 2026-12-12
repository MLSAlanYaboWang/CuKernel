"""Entry point for ``python -m cuco`` and ``python tools/cuco``."""

from __future__ import annotations

import pathlib
import sys

if __package__ in (None, ""):  # executed as a directory: python tools/cuco
    sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent.parent))
    from cuco.cli import main  # type: ignore[no-redef]
else:
    from .cli import main


if __name__ == "__main__":
    sys.exit(main())
