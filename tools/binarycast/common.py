"""Shared constants and helpers for binaryCast.

binaryCast reuses the CuKernel host tooling instead of duplicating it:

* ``tools/linker/culinker.py`` supplies the MXA writer glue, the string
  table, the CuManifest record layout, and the ELF64 ``ET_REL`` parser used
  by CuSL.
* ``tools/mxa`` supplies the MXA container reader/writer.

Nothing in this package executes or emulates host code.  Conversion is a
pure byte transformation.
"""

from __future__ import annotations

import hashlib
import struct
import sys
from dataclasses import dataclass, field
from pathlib import Path

TOOLS_DIR = Path(__file__).resolve().parent.parent
REPO_ROOT = TOOLS_DIR.parent
LINKER_DIR = TOOLS_DIR / "linker"
MXA_DIR = TOOLS_DIR / "mxa"

for _candidate in (MXA_DIR, LINKER_DIR):
    if _candidate.is_dir() and str(_candidate) not in sys.path:
        sys.path.insert(0, str(_candidate))

try:  # pragma: no cover - the failure path is only for broken checkouts
    import culinker
    from mxa import MxaError, MxaReader, build_archive
except ImportError as exc:  # pragma: no cover
    raise SystemExit(
        "binarycast: cannot import the CuKernel host tooling from "
        f"{TOOLS_DIR}\n  original error: {exc}"
    )


class BinaryCastError(Exception):
    """A deterministic, user-facing conversion failure."""


# ---------------------------------------------------------------------------
# Cu formats
# ---------------------------------------------------------------------------

KIND_NAMES = {1: "cuex", 2: "cudl", 3: "cusl", 4: "cukm"}
KIND_VALUES = {name: value for value, name in KIND_NAMES.items()}
MAGIC_BY_KIND = {
    1: b"CUEX\x00\x00\x00\x00",
    2: b"CUDL\x00\x00\x00\x00",
    3: b"CUSL\x00\x00\x00\x00",
    4: b"CUKM\x00\x00\x00\x00",
}
KIND_BY_MAGIC = {value: key for key, value in MAGIC_BY_KIND.items()}

CUEX_HEADER_SIZE = 64
CUEX_FORMAT_VERSION = 1
CUMF_MAGIC = 0x464D5543  # 'CUMF'
ABI_SYSV_C = 1

# CuMagic flags (MXA-DRAFT.md section 2.1).
MAGIC_FLAG_SIGNED = 0x1
MAGIC_FLAG_PIE = 0x2
MAGIC_FLAG_STRIPPED = 0x4

# CuSegment / CuSection permissions.
SEG_READ = 0x1
SEG_WRITE = 0x2
SEG_EXEC = 0x4
SEG_BSS = 0x8

# CuSymbol flags (MXA-DRAFT.md section 2.4).
SYM_GLOBAL = 0x1
SYM_WEAK = 0x2
SYM_FUNC = 0x4
SYM_OBJECT = 0x8

# CuObject flags (SPEC.md section 8).
OBJ_HAS_CODE = 0x1
OBJ_HAS_DATA = 0x2
OBJ_HAS_TLS = 0x4
OBJ_HAS_RELOC = 0x8

# CuPack table magic values (SPEC.md sections 6.4-6.6, 8).
CUSY_MAGIC = 0x59535543  # 'CUSY'
CUIM_MAGIC = 0x4D495543  # 'CUIM'
CUEP_MAGIC = 0x50455543  # 'CUEP'
CUOB_MAGIC = 0x424F5543  # 'CUOB'

# ---------------------------------------------------------------------------
# Arch / sys ABI identifiers (sdk/include/cu/syscall.h)
# ---------------------------------------------------------------------------

ARCH_ANY = 0
ARCH_X86_64 = 1
ARCH_AARCH64 = 2
ARCH_NAMES = {ARCH_ANY: "any", ARCH_X86_64: "x86_64", ARCH_AARCH64: "aarch64"}
ARCH_VALUES = {"any": ARCH_ANY, "x86_64": ARCH_X86_64, "amd64": ARCH_X86_64,
               "aarch64": ARCH_AARCH64}

SYS_ANY = 0
SYS_CU = 1
SYS_POSIX = 2
SYS_NT = 3
SYS_NAMES = {SYS_ANY: "any", SYS_CU: "cu", SYS_POSIX: "posix", SYS_NT: "nt"}
SYS_VALUES = {"any": SYS_ANY, "cu": SYS_CU, "posix": SYS_POSIX, "nt": SYS_NT}

PAGE_SIZE = 0x1000
USER_ADDRESS_LIMIT = 0x0000_8000_0000_0000
MASK64 = 0xFFFFFFFFFFFFFFFF

# CuKernel Beta 1.1 user loader window (src/module/AMD64/user.cpp).
CU_USER_MIN_BASE = 0x0000_0100_0000_0000          # 1 TiB
CU_USER_STACK_TOP = 0x0000_0200_0000_0000        # 2 TiB
CU_USER_STACK_PAGES = 16
CU_USER_MAX_END = CU_USER_STACK_TOP - CU_USER_STACK_PAGES * PAGE_SIZE

# Default fixed bases for unlinked / PIE inputs.  Both are inside the loader
# window; libraries get a higher base so an executable and a library do not
# collide unless the user asks for it.
CUEX_DEFAULT_BASE = CU_USER_MIN_BASE
CUDL_DEFAULT_BASE = CU_USER_MIN_BASE + 0x1_0000_0000  # 1 TiB + 4 GiB

TOOL_ID = "binarycast/1.1.0"


# ---------------------------------------------------------------------------
# Small helpers
# ---------------------------------------------------------------------------


def align_up(value: int, alignment: int) -> int:
    if alignment <= 1:
        return value
    return (value + alignment - 1) & ~(alignment - 1)


def align_down(value: int, alignment: int) -> int:
    if alignment <= 1:
        return value
    return value & ~(alignment - 1)


def is_power_of_two(value: int) -> bool:
    return value > 0 and (value & (value - 1)) == 0


def require(condition: bool, message: str) -> None:
    if not condition:
        raise BinaryCastError(message)


def parse_int(text: str, what: str) -> int:
    original = text
    try:
        if text.lower().startswith("0x"):
            return int(text, 16)
        return int(text, 10)
    except (TypeError, ValueError):
        raise BinaryCastError(
            f"{what} must be a decimal or 0x-prefixed integer, got {original!r}"
        )


def read_cstr(data: bytes, offset: int, what: str = "string") -> str:
    if offset < 0 or offset >= len(data):
        raise BinaryCastError(f"{what} offset {offset} is out of bounds")
    end = data.find(b"\x00", offset)
    if end < 0:
        raise BinaryCastError(f"{what} at offset {offset} is not NUL-terminated")
    try:
        return data[offset:end].decode("utf-8")
    except UnicodeDecodeError as exc:
        raise BinaryCastError(
            f"{what} at offset {offset} is not valid UTF-8: {exc}"
        )


def resolve_timestamp() -> str:
    """Return a deterministic MXA creation timestamp.

    Honors ``SOURCE_DATE_EPOCH`` exactly as CuLinker does and otherwise uses
    the Unix epoch so identical inputs produce identical bytes.
    """
    try:
        return culinker.resolve_timestamp(None)
    except Exception as exc:  # culinker.LinkError
        raise BinaryCastError(f"cannot resolve SOURCE_DATE_EPOCH: {exc}")


def sha256(data: bytes) -> bytes:
    return hashlib.sha256(data).digest()


def arch_name(value: int) -> str:
    return ARCH_NAMES.get(value, f"unknown({value})")


def sys_name(value: int) -> str:
    return SYS_NAMES.get(value, f"unknown({value})")


def kind_name(value: int) -> str:
    return KIND_NAMES.get(value, f"unknown({value})")


# ---------------------------------------------------------------------------
# Conversion model
# ---------------------------------------------------------------------------


@dataclass
class ConvertOptions:
    """User-selected conversion knobs."""

    kind: str | None = None
    arch: int | None = None
    sys: int | None = None
    image_base: int | None = None
    entry: str | None = None
    path: Path | None = None


@dataclass
class OutSegment:
    name: str
    flags: int
    vaddr: int
    data: bytes
    mem_size: int
    align: int

    @property
    def file_size(self) -> int:
        return len(self.data)


@dataclass
class OutSymbol:
    name: str
    flags: int
    segment: int
    value: int
    size: int


@dataclass
class OutImport:
    name: str
    library: str | None = None
    weak: bool = False


@dataclass
class OutExport:
    name: str
    symbol: int = 0xFFFFFFFF
    kind: int = 1  # 1 = function, 2 = object
    weak: bool = False
    segment: int = 0xFFFFFFFF
    value: int = 0


@dataclass
class OutReloc:
    rtype: int
    segment: int
    offset: int
    addend: int = 0
    symbol: int = 0xFFFFFFFF


@dataclass
class OutObject:
    name: str  # member path, for example object/foo.o
    data: bytes
    flags: int = 0
    align: int = 8
    symbol_start: int = 0
    symbol_count: int = 0


@dataclass
class ConversionImage:
    kind: str
    arch: int
    sys: int
    entry_segment: int = 0xFFFFFFFF
    entry_offset: int = 0
    segments: list[OutSegment] = field(default_factory=list)
    symbols: list[OutSymbol] = field(default_factory=list)
    imports: list[OutImport] = field(default_factory=list)
    exports: list[OutExport] = field(default_factory=list)
    relocs: list[OutReloc] = field(default_factory=list)
    dependencies: list[str] = field(default_factory=list)
    objects: list[OutObject] = field(default_factory=list)
    build_id: int = 0
    soname: str | None = None
    warnings: list[str] = field(default_factory=list)

    def add_warning(self, message: str) -> None:
        if message not in self.warnings:
            self.warnings.append(message)


def find_segment_for_address(segments: list[OutSegment], address: int,
                             width: int = 0) -> tuple[int, int] | None:
    """Return ``(index, offset)`` for an address inside a segment.

    ``width`` additionally requires that ``address + width`` stays inside the
    segment's memory image.
    """
    for index, segment in enumerate(segments):
        if segment.vaddr <= address:
            offset = address - segment.vaddr
            if offset + width <= segment.mem_size:
                return index, offset
    return None


def compute_build_id(segments: list[OutSegment], symbols: list[OutSymbol],
                     objects: list[OutObject] | None = None) -> int:
    """Deterministic 64-bit build identifier (same input -> same id)."""
    digest = hashlib.sha256()
    for segment in segments:
        digest.update(segment.name.encode("utf-8"))
        digest.update(struct.pack("<QQQ", segment.vaddr, segment.mem_size,
                                  segment.flags))
        digest.update(segment.data)
    for symbol in symbols:
        digest.update(symbol.name.encode("utf-8"))
        digest.update(struct.pack("<IIQ", symbol.flags, symbol.segment,
                                  symbol.value))
    for obj in objects or []:
        digest.update(obj.name.encode("utf-8"))
        digest.update(struct.pack("<QQ", len(obj.data), obj.flags))
        digest.update(obj.data)
    return int.from_bytes(digest.digest()[:8], "little")
