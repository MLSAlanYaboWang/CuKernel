"""Negative tests: every reader rejection rule gets exercised."""

from __future__ import annotations

import os
import tempfile
import unittest

from mxa import MxaReader, build_archive
from mxa import format as fmt
from mxa.errors import (
    MxaFormatError,
    MxaIntegrityError,
    MxaUnsupportedError,
    MxaValidationError,
)
from mxa.writer import _BlockPlan, _assemble

CREATED = "2026-11-12T10:00:00Z"


def _member(path: str, data: bytes, block_ids: list[int], **overrides):
    entry = {
        "path": path,
        "size": len(data),
        "hash": fmt.digest_hex(data),
        "blocks": block_ids,
    }
    entry.update(overrides)
    return entry


def _block(data: bytes, *, algo: int = fmt.ALGO_RAW, flags: int = 0,
           payload: bytes | None = None, hash_hex: str | None = None):
    return _BlockPlan(
        payload=data if payload is None else payload,
        algo=algo,
        flags=flags,
        ulen=len(data),
        hash=hash_hex or fmt.digest_hex(data),
    )


def _assemble_raw(members, blocks, **kwargs) -> bytes:
    kwargs.setdefault("created", CREATED)
    return _assemble(members=members, blocks=blocks, **kwargs)


class ValidationTestCase(unittest.TestCase):
    def setUp(self) -> None:
        self._temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self._temporary.cleanup)
        self.tempdir = self._temporary.name

    def write(self, name: str, blob: bytes) -> str:
        path = os.path.join(self.tempdir, name)
        with open(path, "wb") as stream:
            stream.write(blob)
        return path

    def open_blob(self, blob: bytes, name: str = "test.mxa") -> MxaReader:
        reader = MxaReader(self.write(name, blob))
        self.addCleanup(reader.close)
        return reader

    @staticmethod
    def patch(blob: bytes, offset: int, width: int, value: int) -> bytes:
        data = bytearray(blob)
        data[offset : offset + width] = value.to_bytes(width, "little")
        return bytes(data)


class TestFixedHeaderRules(ValidationTestCase):
    def setUp(self) -> None:
        super().setUp()
        self.blob = build_archive({"a.txt": b"hello"}, compression="none",
                                  created=CREATED)

    def test_bad_magic(self) -> None:
        with self.assertRaises(MxaFormatError):
            self.open_blob(self.patch(self.blob, 0, 1, 0))

    def test_unsupported_version(self) -> None:
        with self.assertRaises(MxaUnsupportedError):
            self.open_blob(self.patch(self.blob, 8, 2, 2))

    def test_reserved_feature_flag(self) -> None:
        with self.assertRaises(MxaValidationError):
            self.open_blob(self.patch(self.blob, 10, 2, 0x0010))

    def test_header_offset_not_40(self) -> None:
        with self.assertRaises(MxaValidationError):
            self.open_blob(self.patch(self.blob, 12, 4, 41))

    def test_zero_header_length(self) -> None:
        with self.assertRaises(MxaValidationError):
            self.open_blob(self.patch(self.blob, 16, 8, 0))

    def test_header_length_past_eof(self) -> None:
        with self.assertRaises(MxaValidationError):
            self.open_blob(self.patch(self.blob, 16, 8, len(self.blob)))

    def test_truncated_file(self) -> None:
        with self.assertRaises(MxaFormatError):
            self.open_blob(self.blob[:100])

    def test_first_block_offset_mismatch(self) -> None:
        reader = self.open_blob(self.blob)
        data_offset = reader.header["data_offset"]
        with self.assertRaises(MxaValidationError):
            self.open_blob(self.patch(self.blob, 24, 8, data_offset + 4096),
                           "changed-first-block.mxa")

    def test_index_offset_fast_mismatch(self) -> None:
        reader = self.open_blob(self.blob)
        index_offset = reader.header["index_offset"]
        with self.assertRaises(MxaValidationError):
            self.open_blob(self.patch(self.blob, 32, 8, index_offset + 1),
                           "changed-index-fast.mxa")


class TestFooterRules(ValidationTestCase):
    def setUp(self) -> None:
        super().setUp()
        self.blob = build_archive({"a.txt": b"hello"}, compression="none",
                                  created=CREATED)
        self.footer_offset = len(self.blob) - fmt.FOOTER_SIZE
        self.reader = self.open_blob(self.blob)

    def test_bad_footer_magic(self) -> None:
        blob = bytearray(self.blob)
        blob[-8:] = b"NOTMXAEN"
        path = self.write("bad-footer.mxa", bytes(blob))
        reader = MxaReader(path)  # header-only open still works
        self.addCleanup(reader.close)
        # The probe path does not read the footer.
        self.assertEqual(reader.probe()["member_count"], 1)
        with self.assertRaises(MxaFormatError):
            reader.verify()

    def test_footer_index_offset_mismatch(self) -> None:
        index_offset = self.reader.header["index_offset"]
        blob = self.patch(self.blob, self.footer_offset, 8, index_offset + 1)
        reader = MxaReader(self.write("bad-index-offset.mxa", blob))
        self.addCleanup(reader.close)
        with self.assertRaises(MxaValidationError):
            _ = reader.footer

    def test_footer_index_length_mismatch(self) -> None:
        index_length = self.reader.header["index_length"]
        blob = self.patch(self.blob, self.footer_offset + 8, 8, index_length + 1)
        reader = MxaReader(self.write("bad-index-length.mxa", blob))
        self.addCleanup(reader.close)
        with self.assertRaises(MxaValidationError):
            _ = reader.footer

    def test_footer_digest_mismatch(self) -> None:
        blob = bytearray(self.blob)
        blob[self.footer_offset + 16] ^= 0xFF
        reader = MxaReader(self.write("bad-digest.mxa", bytes(blob)))
        self.addCleanup(reader.close)
        with self.assertRaises(MxaIntegrityError):
            reader.verify()


class TestMetadataRules(ValidationTestCase):
    def test_unsorted_files(self) -> None:
        blocks = [_block(b"b"), _block(b"a")]
        blob = _assemble_raw(
            [_member("b.txt", b"b", [0]), _member("a.txt", b"a", [1])], blocks
        )
        with self.assertRaises(MxaValidationError):
            self.open_blob(blob).members

    def test_duplicate_paths(self) -> None:
        blocks = [_block(b"x"), _block(b"y")]
        blob = _assemble_raw(
            [_member("a.txt", b"x", [0]), _member("a.txt", b"y", [1])], blocks
        )
        with self.assertRaises(MxaValidationError):
            self.open_blob(blob).members

    def test_invalid_paths(self) -> None:
        for bad_path in ("../evil", "/absolute", "a//b", "./a", "a/../../b", ""):
            with self.subTest(path=bad_path):
                blob = _assemble_raw(
                    [_member(bad_path, b"x", [0])], [_block(b"x")]
                )
                with self.assertRaises(MxaFormatError):
                    self.open_blob(blob, "bad-path.mxa").members

    def test_missing_member_key(self) -> None:
        member = _member("a.txt", b"x", [0])
        del member["blocks"]
        blob = _assemble_raw([member], [_block(b"x")])
        with self.assertRaises(MxaFormatError):
            self.open_blob(blob).members

    def test_member_size_mismatch(self) -> None:
        blob = _assemble_raw(
            [_member("a.txt", b"hello", [0], size=99)], [_block(b"hello")]
        )
        reader = self.open_blob(blob)
        with self.assertRaises(MxaIntegrityError):
            reader.read_member("a.txt")

    def test_member_hash_mismatch(self) -> None:
        blob = _assemble_raw(
            [_member("a.txt", b"hello", [0], hash="0" * 64)],
            [_block(b"hello")],
        )
        reader = self.open_blob(blob)
        with self.assertRaises(MxaIntegrityError):
            reader.read_member("a.txt")

    def test_nonexistent_block_reference(self) -> None:
        blob = _assemble_raw([_member("a.txt", b"x", [5])], [_block(b"x")])
        reader = self.open_blob(blob)
        _ = reader.members  # load metadata first; index load cross-checks it
        with self.assertRaises(MxaFormatError):
            _ = reader.block_entries
        with self.assertRaises(MxaFormatError):
            reader.read_member("a.txt")

    def test_member_hash_tamper_in_metadata(self) -> None:
        blob = bytearray(
            build_archive({"a.txt": b"hello"}, compression="none",
                          created=CREATED)
        )
        reader = self.open_blob(bytes(blob))
        meta_offset = reader.header["meta_offset"]
        meta_length = reader.header["meta_length"]
        member_hash = reader.find_member("a.txt").hash.encode()
        position = blob.find(member_hash, meta_offset, meta_offset + meta_length)
        self.assertNotEqual(position, -1)
        blob[position : position + 64] = b"0" * 64
        tampered = self.open_blob(bytes(blob), "member-hash.mxa")
        with self.assertRaises(MxaIntegrityError):
            tampered.read_member("a.txt")

    def test_unsupported_hash_algorithm(self) -> None:
        blob = _assemble_raw(
            [_member("a.txt", b"x", [0])], [_block(b"x")], hash_algo="sha512"
        )
        with self.assertRaises(MxaUnsupportedError):
            self.open_blob(blob)


class TestIndexRules(ValidationTestCase):
    def test_block_hash_tamper(self) -> None:
        blob = bytearray(
            build_archive({"a.txt": b"hello"}, compression="none",
                          created=CREATED)
        )
        reader = self.open_blob(bytes(blob))
        index_offset = reader.header["index_offset"]
        index_length = reader.header["index_length"]
        block_hash = reader.block_entries[0].hash.encode()
        position = blob.find(block_hash, index_offset, index_offset + index_length)
        self.assertNotEqual(position, -1)
        blob[position : position + 64] = b"0" * 64
        tampered = self.open_blob(bytes(blob), "block-hash.mxa")
        with self.assertRaises(MxaIntegrityError):
            tampered.read_block(0)

    def test_block_header_length_mismatch(self) -> None:
        blob = bytearray(build_archive({"a.txt": b"hello"},
                                       compression="none", created=CREATED))
        reader = self.open_blob(bytes(blob))
        offset = reader.block_entries[0].offset
        blob[offset : offset + 4] = (6).to_bytes(4, "little")
        tampered = self.open_blob(bytes(blob), "length.mxa")
        with self.assertRaises(MxaValidationError):
            tampered.read_block(0)

    def test_block_reserved_header_field(self) -> None:
        blob = bytearray(build_archive({"a.txt": b"hello"},
                                       compression="none", created=CREATED))
        reader = self.open_blob(bytes(blob))
        offset = reader.block_entries[0].offset
        blob[offset + 6 : offset + 8] = b"\x01\x00"
        tampered = self.open_blob(bytes(blob), "reserved.mxa")
        with self.assertRaises(MxaValidationError):
            tampered.read_block(0)

    def test_block_reserved_flags(self) -> None:
        blob = bytearray(build_archive({"a.txt": b"hello"},
                                       compression="none", created=CREATED))
        reader = self.open_blob(bytes(blob))
        offset = reader.block_entries[0].offset
        blob[offset + 5] |= 0x80
        tampered = self.open_blob(bytes(blob), "flags.mxa")
        with self.assertRaises(MxaValidationError):
            tampered.read_block(0)

    def test_block_unknown_algo_id(self) -> None:
        blob = bytearray(build_archive({"a.txt": b"hello"},
                                       compression="none", created=CREATED))
        reader = self.open_blob(bytes(blob))
        offset = reader.block_entries[0].offset
        blob[offset + 4] = 99
        tampered = self.open_blob(bytes(blob), "algo.mxa")
        with self.assertRaises(MxaUnsupportedError):
            tampered.read_block(0)

    def test_mmap_block_must_be_raw(self) -> None:
        data = b"compressible data " * 100
        compressed = fmt.compress_payload(fmt.ALGO_DEFLATE, data)
        block = _BlockPlan(
            payload=compressed,
            algo=fmt.ALGO_DEFLATE,
            flags=fmt.BLOCK_FLAG_MMAP_OK,
            ulen=len(data),
            hash=fmt.digest_hex(data),
        )
        blob = _assemble_raw([_member("a.bin", data, [0])], [block])
        reader = self.open_blob(blob)
        with self.assertRaises(MxaValidationError):
            reader.read_block(0)


class TestFeatureSupport(ValidationTestCase):
    def test_encrypted_feature_rejected_for_extraction(self) -> None:
        blob = _assemble_raw(
            [_member("a.txt", b"x", [0])],
            [_block(b"x")],
            feature_flags=fmt.FLAG_ENCRYPTED,
        )
        reader = self.open_blob(blob)
        self.assertIn("encrypted", reader.probe()["payload_magic_error"])
        with self.assertRaises(MxaUnsupportedError):
            reader.read_member("a.txt")
        with self.assertRaises(MxaUnsupportedError):
            reader.verify()

    def test_enc_algo_rejected_for_extraction(self) -> None:
        blob = _assemble_raw(
            [_member("a.txt", b"x", [0])],
            [_block(b"x")],
            enc_algo="aes-256-gcm",
        )
        reader = self.open_blob(blob)
        with self.assertRaises(MxaUnsupportedError):
            reader.read_member("a.txt")

    def test_multivolume_rejected_for_extraction(self) -> None:
        blob = _assemble_raw(
            [_member("a.txt", b"x", [0])],
            [_block(b"x")],
            feature_flags=fmt.FLAG_MULTIVOLUME,
        )
        reader = self.open_blob(blob)
        with self.assertRaises(MxaUnsupportedError):
            reader.read_member("a.txt")

    def test_signed_flag_is_informational(self) -> None:
        blob = _assemble_raw(
            [_member("a.txt", b"x", [0])],
            [_block(b"x")],
            feature_flags=fmt.FLAG_SIGNED,
        )
        reader = self.open_blob(blob)
        self.assertEqual(reader.read_member("a.txt"), b"x")
        self.assertIn("SIGNED", reader.probe()["feature_flags_names"])

    def test_canonical_flag_with_noncanonical_cbor(self) -> None:
        blob = _assemble_raw(
            [_member("a.txt", b"x", [0])],
            [_block(b"x")],
            canonical=False,
            feature_flags=fmt.FLAG_CANONICAL_CBOR,
        )
        with self.assertRaises(MxaValidationError):
            self.open_blob(blob)


if __name__ == "__main__":
    unittest.main()
