"""Tests for format constants, path validation, and compression primitives."""

from __future__ import annotations

import os
import tempfile
import unittest

from mxa import format as fmt
from mxa.errors import (
    MxaFormatError,
    MxaIntegrityError,
    MxaUnsupportedError,
)


class TestStructures(unittest.TestCase):
    def test_sizes(self) -> None:
        self.assertEqual(fmt.FIXED_HEADER_SIZE, 40)
        self.assertEqual(fmt.FOOTER_SIZE, 64)
        self.assertEqual(fmt.BLOCK_HEADER_SIZE, 8)
        self.assertEqual(fmt.FIXED_HEADER_STRUCT.size, 40)
        self.assertEqual(fmt.FOOTER_STRUCT.size, 64)
        self.assertEqual(fmt.BLOCK_HEADER_STRUCT.size, 8)

    def test_fixed_header_layout(self) -> None:
        packed = fmt.FIXED_HEADER_STRUCT.pack(
            fmt.MAGIC, 1, 0, 40, 100, 4096, 8192
        )
        self.assertEqual(packed[:8], b"MXA\0\0\0\0\0")
        self.assertEqual(packed[8:10], b"\x01\x00")
        self.assertEqual(packed[12:16], (40).to_bytes(4, "little"))
        self.assertEqual(packed[24:32], (4096).to_bytes(8, "little"))
        self.assertEqual(packed[32:40], (8192).to_bytes(8, "little"))

    def test_footer_layout(self) -> None:
        packed = fmt.FOOTER_STRUCT.pack(100, 20, b"\x11" * 32, 0, fmt.MAGIC_END)
        self.assertEqual(packed[-8:], b"MXAEND\0\0")
        self.assertEqual(len(fmt.footer_prefix(100, 20, 0)), 56)

    def test_align_up(self) -> None:
        self.assertEqual(fmt.align_up(0, 4096), 0)
        self.assertEqual(fmt.align_up(1, 4096), 4096)
        self.assertEqual(fmt.align_up(4096, 4096), 4096)
        self.assertEqual(fmt.align_up(4097, 4096), 8192)
        self.assertEqual(fmt.align_up(37, 1), 37)

    def test_is_uint(self) -> None:
        self.assertTrue(fmt.is_uint(0))
        self.assertTrue(fmt.is_uint(2**64))
        self.assertFalse(fmt.is_uint(-1))
        self.assertFalse(fmt.is_uint(True))
        self.assertFalse(fmt.is_uint("1"))


class TestPaths(unittest.TestCase):
    VALID = [
        "a",
        "a/b",
        "root/magic",
        "root/binary/foo.bin",
        "a b/c-d_e.txt",
        "文件/名.txt",
        "a..b/...c",
        "C:not-a-drive",
    ]
    INVALID = [
        "",
        "/absolute",
        "//double",
        "a//b",
        "a/",
        "./a",
        "a/./b",
        "../a",
        "a/../b",
        "..",
        ".",
        "a/..",
        "\x00",
        "a/\x00b",
    ]

    def test_valid_paths(self) -> None:
        for path in self.VALID:
            with self.subTest(path=path):
                self.assertEqual(fmt.validate_member_path(path), path.encode())

    def test_invalid_paths(self) -> None:
        for path in self.INVALID:
            with self.subTest(path=path):
                with self.assertRaises(MxaFormatError):
                    fmt.validate_member_path(path)

    def test_non_string(self) -> None:
        with self.assertRaises(MxaFormatError):
            fmt.validate_member_path(b"a")

    def test_path_length_limit(self) -> None:
        ok = "a" * fmt.MAX_PATH_BYTES
        fmt.validate_member_path(ok)
        with self.assertRaises(MxaFormatError):
            fmt.validate_member_path(ok + "a")

    def test_safe_destination(self) -> None:
        with tempfile.TemporaryDirectory() as root:
            target = fmt.safe_member_destination(root, "a/b.txt")
            self.assertTrue(os.path.abspath(target).startswith(os.path.abspath(root)))
            with self.assertRaises(MxaFormatError):
                fmt.safe_member_destination(root, "../escape")
            with self.assertRaises(MxaFormatError):
                fmt.safe_member_destination(root, "a/../../escape")

    @unittest.skipUnless(os.name == "nt", "Windows-specific path interpretation")
    def test_windows_unsafe_paths(self) -> None:
        with tempfile.TemporaryDirectory() as root:
            for member in (
                "C:/evil",
                "C:evil",
                "..\\evil",
                "a/..\\..\\evil",
                "CON",
                "sub/aux.txt",
                "trailing.",
                "trailing ",
            ):
                with self.subTest(member=member):
                    with self.assertRaises(MxaFormatError):
                        fmt.safe_member_destination(root, member)

    def test_case_collision_detection_on_extract(self) -> None:
        # Only meaningful on case-insensitive filesystems; skip elsewhere.
        import unittest.mock

        with tempfile.TemporaryDirectory() as root:
            with unittest.mock.patch("os.path.normcase", side_effect=lambda p: p.lower()):
                from mxa import MxaReader, build_archive

                blob = build_archive(
                    {"a.txt": b"lower", "A.txt": b"UPPER"},
                    compression="none",
                    created="2026-11-12T10:00:00Z",
                )
                path = os.path.join(root, "case.mxa")
                with open(path, "wb") as stream:
                    stream.write(blob)
                with MxaReader(path) as reader:
                    with self.assertRaises(MxaFormatError):
                        reader.extract(os.path.join(root, "out"))


class TestHashes(unittest.TestCase):
    def test_sha256_hex(self) -> None:
        self.assertEqual(
            fmt.digest_hex(b""),
            "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855",
        )

    def test_hash_validation(self) -> None:
        good = "ab" * 32
        self.assertEqual(fmt.validate_hash_hex(good, "sha256"), good)
        self.assertEqual(fmt.validate_hash_hex(good.upper(), "sha256"), good)
        for bad in (
            "",
            "ab" * 31,
            "zz" * 32,
            12,
            "+" + "0" * 63,  # int(..., 16) would accept this
            "_" * 64,  # int(..., 16) would accept underscores
            "0" * 63 + "g",
        ):
            with self.subTest(bad=bad):
                with self.assertRaises(MxaFormatError):
                    fmt.validate_hash_hex(bad, "sha256")
        with self.assertRaises(MxaUnsupportedError):
            fmt.validate_hash_hex(good, "sha512")


class TestCompression(unittest.TestCase):
    DATA = b"the quick brown fox " * 100 + bytes(range(256))

    def test_roundtrip_algorithms(self) -> None:
        algorithms = [fmt.ALGO_RAW, fmt.ALGO_DEFLATE, fmt.ALGO_LZMA]
        if fmt.zstd_available():
            algorithms.append(fmt.ALGO_ZSTD)
        for algo in algorithms:
            with self.subTest(algo=algo):
                packed = fmt.compress_payload(algo, self.DATA)
                self.assertEqual(fmt.decompress_payload(algo, packed, len(self.DATA)),
                                 self.DATA)

    def test_empty_payload(self) -> None:
        algorithms = [fmt.ALGO_RAW, fmt.ALGO_DEFLATE, fmt.ALGO_LZMA]
        if fmt.zstd_available():
            algorithms.append(fmt.ALGO_ZSTD)
        for algo in algorithms:
            with self.subTest(algo=algo):
                packed = fmt.compress_payload(algo, b"")
                self.assertEqual(fmt.decompress_payload(algo, packed, 0), b"")

    def test_raw_size_mismatch(self) -> None:
        with self.assertRaises(MxaIntegrityError):
            fmt.decompress_payload(fmt.ALGO_RAW, b"abcd", 3)

    def test_compressed_size_mismatch(self) -> None:
        packed = fmt.compress_payload(fmt.ALGO_DEFLATE, b"x" * 100)
        with self.assertRaises(MxaIntegrityError):
            fmt.decompress_payload(fmt.ALGO_DEFLATE, packed, 99)

    def test_corrupt_stream(self) -> None:
        with self.assertRaises(MxaIntegrityError):
            fmt.decompress_payload(fmt.ALGO_DEFLATE, b"not deflate", 10)
        with self.assertRaises(MxaIntegrityError):
            fmt.decompress_payload(fmt.ALGO_LZMA, b"not lzma", 10)

    def test_decompression_size_cap(self) -> None:
        # A valid stream that expands to more than the index claims must be
        # rejected without materialising the full output.
        packed = fmt.compress_payload(fmt.ALGO_DEFLATE, b"a" * 1_000_000)
        with self.assertRaises(MxaIntegrityError):
            fmt.decompress_payload(fmt.ALGO_DEFLATE, packed, 10)

    def test_unknown_algorithms(self) -> None:
        with self.assertRaises(MxaUnsupportedError):
            fmt.compress_payload(99, b"x")
        with self.assertRaises(MxaUnsupportedError):
            fmt.decompress_payload(99, b"x", 1)
        with self.assertRaises(MxaUnsupportedError):
            fmt.compression_id("brotli")


if __name__ == "__main__":
    unittest.main()
