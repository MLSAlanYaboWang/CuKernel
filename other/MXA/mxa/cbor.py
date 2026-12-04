"""Minimal CBOR (RFC 8949) codec used by MXA.

The data model covers everything MXA needs plus the full set of values that
may legally appear inside opaque ``custom`` metadata: integers, byte and text
strings (definite and indefinite), arrays, maps, tags, booleans, null,
undefined, simple values and floats.

Encoding is always definite-length.  With ``canonical=True`` maps are ordered
by the bytewise lexicographic order of their encoded keys and every item uses
its shortest form, as required by RFC 8949 section 4.2 (the same encoding the
MXA ``CANONICAL_CBOR`` feature flag refers to).

This is a reference implementation, not a hardened C library: decoding is
bounded by input size and recursion depth, and duplicate map keys are
rejected, but it does not attempt to defend against every adversarial
allocation pattern.
"""

from __future__ import annotations

import math
import struct
from dataclasses import dataclass
from typing import Any

__all__ = [
    "CBORError",
    "Tag",
    "SimpleValue",
    "UNDEFINED",
    "loads",
    "dumps",
    "is_canonical",
]

MAX_DEPTH = 256


class CBORError(ValueError):
    """Raised when CBOR data is malformed or cannot be encoded."""


class _Undefined:
    __slots__ = ()

    def __repr__(self) -> str:  # pragma: no cover - debugging aid
        return "UNDEFINED"

    def __bool__(self) -> bool:
        return False


#: Singleton representing the CBOR "undefined" simple value (0xf7).
UNDEFINED = _Undefined()


@dataclass(frozen=True)
class Tag:
    """A tagged CBOR value (major type 6)."""

    tag: int
    value: Any


@dataclass(frozen=True)
class SimpleValue:
    """A CBOR simple value outside 20..23 (which map to bool/null/undefined)."""

    value: int


# ---------------------------------------------------------------------------
# Decoding
# ---------------------------------------------------------------------------


class _Decoder:
    def __init__(self, data: bytes | bytearray | memoryview) -> None:
        self._data = memoryview(data).cast("B")
        self._pos = 0
        self._depth = 0

    # -- low level ---------------------------------------------------------

    def _need(self, count: int) -> None:
        if count < 0 or self._pos + count > len(self._data):
            raise CBORError("unexpected end of CBOR data")

    def _read(self, count: int) -> bytes:
        self._need(count)
        chunk = bytes(self._data[self._pos : self._pos + count])
        self._pos += count
        return chunk

    def _u8(self) -> int:
        self._need(1)
        value = self._data[self._pos]
        self._pos += 1
        return int(value)

    def _argument(self, additional: int) -> int | None:
        """Decode the argument following an initial byte.

        Returns ``None`` for the indefinite-length marker (additional=31).
        """
        if additional < 24:
            return additional
        if additional == 24:
            return self._u8()
        if additional == 25:
            return struct.unpack(">H", self._read(2))[0]
        if additional == 26:
            return struct.unpack(">I", self._read(4))[0]
        if additional == 27:
            return struct.unpack(">Q", self._read(8))[0]
        if additional == 31:
            return None
        raise CBORError(f"reserved additional-information value {additional}")

    def _peek_break(self) -> bool:
        return self._pos < len(self._data) and self._data[self._pos] == 0xFF

    # -- main --------------------------------------------------------------

    def decode(self) -> Any:
        value = self._item()
        if self._pos != len(self._data):
            raise CBORError(
                f"{len(self._data) - self._pos} trailing byte(s) after CBOR item"
            )
        return value

    def _item(self) -> Any:
        if self._depth > MAX_DEPTH:
            raise CBORError(f"CBOR nesting exceeds {MAX_DEPTH} levels")

        initial = self._u8()
        major = initial >> 5
        additional = initial & 0x1F

        if major == 0:  # unsigned integer
            argument = self._argument(additional)
            if argument is None:
                raise CBORError("indefinite length is invalid for integers")
            return argument

        if major == 1:  # negative integer
            argument = self._argument(additional)
            if argument is None:
                raise CBORError("indefinite length is invalid for integers")
            return -1 - argument

        if major == 2:  # byte string
            return self._string(additional, text=False)

        if major == 3:  # text string
            return self._string(additional, text=True)

        if major == 4:  # array
            self._depth += 1
            try:
                argument = self._argument(additional)
                if argument is not None:
                    return [self._item() for _ in range(argument)]
                items = []
                while not self._peek_break():
                    items.append(self._item())
                self._pos += 1  # consume break
                return items
            finally:
                self._depth -= 1

        if major == 5:  # map
            self._depth += 1
            try:
                argument = self._argument(additional)
                result: dict[Any, Any] = {}
                if argument is not None:
                    for _ in range(argument):
                        self._insert_pair(result)
                    return result
                while not self._peek_break():
                    self._insert_pair(result)
                self._pos += 1  # consume break
                return result
            finally:
                self._depth -= 1

        if major == 6:  # tag
            argument = self._argument(additional)
            if argument is None:
                raise CBORError("indefinite length is invalid for tags")
            self._depth += 1
            try:
                return Tag(argument, self._item())
            finally:
                self._depth -= 1

        # major == 7: simple values and floats
        if additional == 20:
            return False
        if additional == 21:
            return True
        if additional == 22:
            return None
        if additional == 23:
            return UNDEFINED
        if additional == 24:
            simple = self._u8()
            if simple < 20:
                return SimpleValue(simple)
            raise CBORError(f"invalid simple value encoding 24/{simple}")
        if additional == 25:
            return struct.unpack(">e", self._read(2))[0]
        if additional == 26:
            return struct.unpack(">f", self._read(4))[0]
        if additional == 27:
            return struct.unpack(">d", self._read(8))[0]
        if additional == 31:
            raise CBORError("unexpected break code")
        if additional < 20:
            return SimpleValue(additional)
        raise CBORError(f"reserved additional-information value {additional}")

    def _string(self, additional: int, *, text: bool) -> Any:
        argument = self._argument(additional)
        if argument is not None:
            raw = self._read(argument)
            if text:
                try:
                    return raw.decode("utf-8")
                except UnicodeDecodeError as exc:
                    raise CBORError("invalid UTF-8 in CBOR text string") from exc
            return raw

        # Indefinite-length string: concatenate definite chunks of same type.
        chunks: list[bytes] = []
        while not self._peek_break():
            initial = self._u8()
            chunk_major = initial >> 5
            chunk_additional = initial & 0x1F
            expected = 3 if text else 2
            if chunk_major != expected or chunk_additional == 31:
                raise CBORError("invalid chunk in indefinite-length string")
            chunks.append(self._read(self._argument(chunk_additional) or 0))
        self._pos += 1  # consume break
        raw = b"".join(chunks)
        if text:
            try:
                return raw.decode("utf-8")
            except UnicodeDecodeError as exc:
                raise CBORError("invalid UTF-8 in CBOR text string") from exc
        return raw

    def _insert_pair(self, result: dict[Any, Any]) -> None:
        key = self._item()
        try:
            present = key in result
        except TypeError as exc:
            raise CBORError("unhashable CBOR map key") from exc
        if present:
            raise CBORError(f"duplicate CBOR map key {key!r}")
        result[key] = self._item()


def loads(data: bytes | bytearray | memoryview) -> Any:
    """Decode exactly one CBOR item; trailing bytes are an error."""
    return _Decoder(data).decode()


# ---------------------------------------------------------------------------
# Encoding
# ---------------------------------------------------------------------------

_BREAK = b"\xff"


def _head(major: int, argument: int) -> bytes:
    if argument < 0:
        raise CBORError("negative CBOR argument")
    if argument < 24:
        return bytes([(major << 5) | argument])
    if argument < 0x100:
        return bytes([(major << 5) | 24, argument])
    if argument < 0x10000:
        return bytes([(major << 5) | 25]) + struct.pack(">H", argument)
    if argument < 0x100000000:
        return bytes([(major << 5) | 26]) + struct.pack(">I", argument)
    if argument < 0x10000000000000000:
        return bytes([(major << 5) | 27]) + struct.pack(">Q", argument)
    raise CBORError("integer too large for CBOR")


def _encode_float(value: float) -> bytes:
    if math.isnan(value):
        # Canonical NaN, RFC 8949 section 3.3.
        return b"\xf9\x7e\x00"
    for fmt, prefix in ((">e", b"\xf9"), (">f", b"\xfa"), (">d", b"\xfb")):
        try:
            packed = struct.pack(fmt, value)
        except (OverflowError, struct.error):
            continue
        if struct.unpack(fmt, packed)[0] == value:
            return prefix + packed
    return b"\xfb" + struct.pack(">d", value)


def _encode(item: Any, out: bytearray, canonical: bool, depth: int) -> None:
    if depth > MAX_DEPTH:
        raise CBORError(f"CBOR nesting exceeds {MAX_DEPTH} levels")

    if item is None:
        out += b"\xf6"
        return
    if item is UNDEFINED:
        out += b"\xf7"
        return
    if item is True:
        out += b"\xf5"
        return
    if item is False:
        out += b"\xf4"
        return

    if isinstance(item, int):
        if item >= 0:
            out += _head(0, item)
        else:
            out += _head(1, -1 - item)
        return

    if isinstance(item, (bytes, bytearray, memoryview)):
        raw = bytes(item)
        out += _head(2, len(raw))
        out += raw
        return

    if isinstance(item, str):
        raw = item.encode("utf-8")
        out += _head(3, len(raw))
        out += raw
        return

    if isinstance(item, (list, tuple)):
        out += _head(4, len(item))
        depth += 1
        for element in item:
            _encode(element, out, canonical, depth)
        return

    if isinstance(item, dict):
        encoded_items: list[tuple[bytes, Any]] = []
        for key, value in item.items():
            key_bytes = bytearray()
            _encode(key, key_bytes, canonical, depth + 1)
            encoded_items.append((bytes(key_bytes), value))
        if canonical:
            encoded_items.sort(key=lambda pair: pair[0])
        out += _head(5, len(encoded_items))
        depth += 1
        for key_bytes, value in encoded_items:
            out += key_bytes
            _encode(value, out, canonical, depth)
        return

    if isinstance(item, Tag):
        out += _head(6, item.tag)
        _encode(item.value, out, canonical, depth + 1)
        return

    if isinstance(item, SimpleValue):
        if not 0 <= item.value < 20:
            raise CBORError(f"cannot encode simple value {item.value}")
        out += bytes([0xE0 | item.value])
        return

    if isinstance(item, float):
        out += _encode_float(item)
        return

    raise CBORError(f"cannot encode object of type {type(item).__name__}")


def dumps(item: Any, *, canonical: bool = True) -> bytes:
    """Encode ``item`` as CBOR.

    The output is deterministic: definite lengths, shortest integer/float
    forms, and (when *canonical* is true) RFC 8949 section 4.2 map key order.
    """
    out = bytearray()
    _encode(item, out, canonical, 0)
    return bytes(out)


def is_canonical(data: bytes | bytearray | memoryview) -> bool:
    """Return True if *data* is the canonical CBOR encoding of one item."""
    try:
        decoded = loads(data)
        return dumps(decoded, canonical=True) == bytes(data)
    except (CBORError, ValueError, TypeError):
        return False
