"""Tests for the in-tree CBOR codec."""

from __future__ import annotations

import math
import unittest

from mxa import cbor


class TestCoreTypes(unittest.TestCase):
    def test_roundtrip(self) -> None:
        values = [
            None,
            True,
            False,
            cbor.UNDEFINED,
            0,
            23,
            24,
            255,
            256,
            65535,
            65536,
            2**32 - 1,
            2**32,
            2**64 - 1,
            -1,
            -24,
            -25,
            -256,
            b"",
            b"\x00\xff",
            "",
            "hello",
            "héllo 世界",
            [],
            [1, "two", b"three"],
            {},
            {"a": 1, "b": [True, None]},
            {1: "int key", "1": "text key"},
            cbor.Tag(1, 1363896240),
            cbor.SimpleValue(16),
            1.5,
            -0.0,
            1.1,
            float("inf"),
            float("-inf"),
        ]
        for value in values:
            with self.subTest(value=value):
                self.assertEqual(cbor.loads(cbor.dumps(value)), value)

    def test_nan_roundtrip(self) -> None:
        decoded = cbor.loads(cbor.dumps(float("nan")))
        self.assertTrue(math.isnan(decoded))

    def test_integer_boundaries(self) -> None:
        self.assertEqual(cbor.dumps(23), b"\x17")
        self.assertEqual(cbor.dumps(24), b"\x18\x18")
        self.assertEqual(cbor.dumps(255), b"\x18\xff")
        self.assertEqual(cbor.dumps(256), b"\x19\x01\x00")
        self.assertEqual(cbor.dumps(65536), b"\x1a\x00\x01\x00\x00")
        self.assertEqual(cbor.dumps(2**32), b"\x1b\x00\x00\x00\x01\x00\x00\x00\x00")
        self.assertEqual(cbor.dumps(-1), b"\x20")
        self.assertEqual(cbor.dumps(-24), b"\x37")
        self.assertEqual(cbor.dumps(-25), b"\x38\x18")

    def test_float_shortest_form(self) -> None:
        self.assertEqual(cbor.dumps(1.5), b"\xf9\x3e\x00")
        self.assertEqual(cbor.dumps(math.inf), b"\xf9\x7c\x00")
        self.assertEqual(cbor.dumps(float("nan")), b"\xf9\x7e\x00")
        self.assertEqual(cbor.dumps(1.1), b"\xfb" + __import__("struct").pack(">d", 1.1))

    def test_simple_values(self) -> None:
        self.assertEqual(cbor.dumps(cbor.SimpleValue(16)), b"\xf0")
        self.assertEqual(cbor.loads(b"\xf0"), cbor.SimpleValue(16))
        self.assertIs(cbor.loads(b"\xf7"), cbor.UNDEFINED)
        self.assertIsNone(cbor.loads(b"\xf6"))
        self.assertIs(cbor.loads(b"\xf5"), True)
        self.assertIs(cbor.loads(b"\xf4"), False)

    def test_tag(self) -> None:
        encoded = cbor.dumps(cbor.Tag(1, 1363896240))
        self.assertEqual(encoded[0], 0xC1)
        self.assertEqual(cbor.loads(encoded), cbor.Tag(1, 1363896240))

    def test_cannot_encode_unsupported(self) -> None:
        with self.assertRaises(cbor.CBORError):
            cbor.dumps(object())
        with self.assertRaises(cbor.CBORError):
            cbor.dumps(cbor.SimpleValue(24))


class TestCanonical(unittest.TestCase):
    def test_map_key_order_is_bytewise(self) -> None:
        # "a" < "b" < "aa" in bytewise encoded-key order, even though "aa" < "b"
        # in plain lexicographic order.
        encoded = cbor.dumps({"b": 1, "aa": 2, "a": 3})
        self.assertEqual(encoded, b"\xa3\x61a\x03\x61b\x01\x62aa\x02")

    def test_non_canonical_key_order_detected(self) -> None:
        canonical = cbor.dumps({"b": 1, "a": 2})
        self.assertTrue(cbor.is_canonical(canonical))
        swapped = b"\xa2\x61b\x01\x61a\x02"
        self.assertFalse(cbor.is_canonical(swapped))
        self.assertEqual(cbor.loads(swapped), {"b": 1, "a": 2})

    def test_non_minimal_integer_detected(self) -> None:
        self.assertFalse(cbor.is_canonical(b"\x18\x01"))
        self.assertTrue(cbor.is_canonical(b"\x01"))

    def test_indefinite_encoding_not_canonical(self) -> None:
        self.assertFalse(cbor.is_canonical(b"\x9f\x01\x02\xff"))
        self.assertEqual(cbor.loads(b"\x9f\x01\x02\xff"), [1, 2])

    def test_canonical_flag_does_not_affect_scalars(self) -> None:
        self.assertEqual(
            cbor.dumps({"a": 1}, canonical=False), cbor.dumps({"a": 1})
        )


class TestDecodingErrors(unittest.TestCase):
    def test_trailing_bytes(self) -> None:
        with self.assertRaises(cbor.CBORError):
            cbor.loads(b"\x01\x02")

    def test_truncated(self) -> None:
        for data in (b"", b"\x18", b"\x19\x00", b"\x5a\x00\x00"):
            with self.subTest(data=data):
                with self.assertRaises(cbor.CBORError):
                    cbor.loads(data)

    def test_duplicate_map_keys(self) -> None:
        with self.assertRaises(cbor.CBORError):
            cbor.loads(b"\xa2\x61a\x01\x61a\x02")

    def test_invalid_utf8(self) -> None:
        with self.assertRaises(cbor.CBORError):
            cbor.loads(b"\x61\xff")

    def test_reserved_additional_information(self) -> None:
        with self.assertRaises(cbor.CBORError):
            cbor.loads(b"\x1c")

    def test_unexpected_break(self) -> None:
        with self.assertRaises(cbor.CBORError):
            cbor.loads(b"\xff")

    def test_depth_limit(self) -> None:
        depth = cbor.MAX_DEPTH + 5
        data = b"\x81" * depth + b"\x00"
        with self.assertRaises(cbor.CBORError):
            cbor.loads(data)

    def test_deeply_nested_encode_rejected(self) -> None:
        value: list = []
        cursor = value
        for _ in range(cbor.MAX_DEPTH + 5):
            child: list = []
            cursor.append(child)
            cursor = child
        with self.assertRaises(cbor.CBORError):
            cbor.dumps(value)

    def test_indefinite_strings(self) -> None:
        self.assertEqual(cbor.loads(b"\x5f\x42ab\x42cd\xff"), b"abcd")
        self.assertEqual(cbor.loads(b"\x7f\x62ab\x62cd\xff"), "abcd")

    def test_indefinite_map(self) -> None:
        self.assertEqual(
            cbor.loads(b"\xbf\x61a\x01\x61b\x02\xff"), {"a": 1, "b": 2}
        )

    def test_wide_length_beyond_input(self) -> None:
        with self.assertRaises(cbor.CBORError):
            cbor.loads(b"\x5b\xff\xff\xff\xff\xff\xff\xff\xff")


if __name__ == "__main__":
    unittest.main()
