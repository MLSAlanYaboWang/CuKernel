"""End-to-end tests for building, probing, extracting, and verifying archives."""

from __future__ import annotations

import os
import tempfile
import unittest

from mxa import (
    SourceMember,
    MxaReader,
    build_archive,
    create_from_directory,
    read_fixed_header,
)
from mxa import cbor
from mxa import format as fmt
from mxa.errors import MxaFormatError, MxaIntegrityError

CREATED = "2026-11-12T10:00:00Z"


def _write(directory: str, name: str, data: bytes) -> str:
    path = os.path.join(directory, name)
    with open(path, "wb") as stream:
        stream.write(data)
    return path


class ArchiveTestCase(unittest.TestCase):
    def setUp(self) -> None:
        self._temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self._temporary.cleanup)
        self.tempdir = self._temporary.name

    def open_archive(self, blob: bytes, name: str = "archive.mxa") -> MxaReader:
        path = _write(self.tempdir, name, blob)
        reader = MxaReader(path)
        self.addCleanup(reader.close)
        return reader


class TestWorkedExample(ArchiveTestCase):
    """Reproduce the layout described in MXA section 16."""

    def setUp(self) -> None:
        super().setUp()
        self.blob = build_archive(
            {"a.txt": b"hello", "b.txt": b"world"},
            compression="none",
            created=CREATED,
            tool="mxa/1.0",
        )

    def test_fixed_header(self) -> None:
        (
            magic,
            version,
            flags,
            header_offset,
            header_length,
            first_block_offset,
            index_offset_fast,
        ) = fmt.FIXED_HEADER_STRUCT.unpack(self.blob[:40])
        self.assertEqual(magic, b"MXA\0\0\0\0\0")
        self.assertEqual(version, 1)
        self.assertEqual(flags & fmt.FLAG_CANONICAL_CBOR, fmt.FLAG_CANONICAL_CBOR)
        self.assertEqual(header_offset, 40)
        self.assertGreater(header_length, 0)
        self.assertEqual(first_block_offset % 4096, 0)
        self.assertGreaterEqual(index_offset_fast, first_block_offset)

    def test_header_and_metadata(self) -> None:
        _, _, _, _, header_length, _, _ = fmt.FIXED_HEADER_STRUCT.unpack(
            self.blob[:40]
        )
        header = cbor.loads(self.blob[40 : 40 + header_length])
        self.assertTrue(cbor.is_canonical(self.blob[40 : 40 + header_length]))
        self.assertEqual(
            set(header),
            {
                "hash_algo", "comp_algo", "enc_algo", "meta_offset",
                "meta_length", "data_offset", "index_offset", "index_length",
                "created", "tool",
            },
        )
        self.assertEqual(header["hash_algo"], "sha256")
        self.assertEqual(header["comp_algo"], "raw")
        self.assertIsNone(header["enc_algo"])
        self.assertEqual(header["created"], CREATED)
        self.assertEqual(header["tool"], "mxa/1.0")
        self.assertEqual(header["meta_offset"], 40 + header_length)

        metadata_bytes = self.blob[
            header["meta_offset"] : header["meta_offset"] + header["meta_length"]
        ]
        self.assertTrue(cbor.is_canonical(metadata_bytes))
        metadata = cbor.loads(metadata_bytes)
        self.assertEqual([item["path"] for item in metadata["files"]],
                         ["a.txt", "b.txt"])
        self.assertEqual(metadata["files"][0]["blocks"], [0])
        self.assertEqual(metadata["files"][1]["blocks"], [1])

    def test_data_blocks(self) -> None:
        _, _, _, _, header_length, data_offset, _ = fmt.FIXED_HEADER_STRUCT.unpack(
            self.blob[:40]
        )
        header = cbor.loads(self.blob[40 : 40 + header_length])
        self.assertEqual(data_offset, 4096)  # section 16's example value

        length, algo, flags, reserved = fmt.BLOCK_HEADER_STRUCT.unpack(
            self.blob[data_offset : data_offset + 8]
        )
        self.assertEqual((length, algo, flags, reserved), (5, 0, 0, 0))
        self.assertEqual(
            self.blob[data_offset + 8 : data_offset + 13], b"hello"
        )
        second = data_offset + 13
        self.assertEqual(
            self.blob[second : second + 8], b"\x05\x00\x00\x00\x00\x00\x00\x00"
        )
        self.assertEqual(self.blob[second + 8 : second + 13], b"world")

    def test_index_and_footer(self) -> None:
        reader = self.open_archive(self.blob)
        entries = reader.block_entries
        self.assertEqual(len(entries), 2)
        self.assertEqual(entries[0].clen, 13)
        self.assertEqual(entries[0].ulen, 5)
        self.assertEqual(entries[1].offset, entries[0].offset + 13)
        index_bytes = reader._index_bytes
        self.assertTrue(cbor.is_canonical(index_bytes))

        footer = reader.footer
        self.assertEqual(footer.index_offset, reader.header["index_offset"])
        self.assertEqual(footer.index_length, reader.header["index_length"])
        self.assertEqual(footer.magic, b"MXAEND\0\0")
        self.assertEqual(
            len(self.blob),
            footer.index_offset + footer.index_length + fmt.FOOTER_SIZE,
        )
        self.assertEqual(reader.verify()["manifest"], "ok")
        self.assertEqual(reader.compute_manifest_sha256(),
                         footer.manifest_sha256.hex())


class TestRoundtrip(ArchiveTestCase):
    def test_all_compression_algorithms(self) -> None:
        import random

        payload = b"the quick brown fox " * 200 + bytes(
            random.Random(7).randbytes(4096)
        )
        members = {
            "a.txt": b"hello",
            "dir/blob.bin": payload,
        }
        expected_names = {"none": "raw", "zstd": "zstd",
                          "deflate": "deflate", "lzma": "lzma"}
        for compression, header_name in expected_names.items():
            if compression == "zstd" and not fmt.zstd_available():
                continue
            with self.subTest(compression=compression):
                blob = build_archive(members, compression=compression,
                                     created=CREATED)
                reader = self.open_archive(blob, f"{compression}.mxa")
                self.assertEqual(reader.header["comp_algo"], header_name)
                self.assertEqual(reader.read_member("a.txt"), b"hello")
                self.assertEqual(reader.read_member("dir/blob.bin"), payload)
                self.assertEqual(reader.verify()["manifest"], "ok")
                destination = os.path.join(self.tempdir, f"out-{compression}")
                reader.extract(destination)
                with open(os.path.join(destination, "dir", "blob.bin"), "rb") as f:
                    self.assertEqual(f.read(), payload)

    def test_multiblock_member(self) -> None:
        payload = bytes(range(256)) * 800  # 204 800 bytes
        blob = build_archive(
            {"big.bin": payload},
            compression="none",
            block_size=65536,
            created=CREATED,
        )
        reader = self.open_archive(blob)
        member = reader.find_member("big.bin")
        self.assertIsNotNone(member)
        self.assertEqual(len(member.blocks), 4)
        self.assertEqual([reader.block_entries[i].ulen for i in member.blocks],
                         [65536, 65536, 65536, 204800 - 3 * 65536])
        self.assertEqual(reader.read_member("big.bin"), payload)
        self.assertEqual(reader.verify()["manifest"], "ok")

    def test_empty_member(self) -> None:
        blob = build_archive({"empty.txt": b""}, compression="none",
                             created=CREATED)
        reader = self.open_archive(blob)
        member = reader.find_member("empty.txt")
        self.assertEqual(member.size, 0)
        self.assertEqual(member.blocks, ())
        self.assertEqual(
            member.hash,
            "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855",
        )
        self.assertEqual(reader.read_member("empty.txt"), b"")
        self.assertEqual(reader.verify()["manifest"], "ok")
        destination = os.path.join(self.tempdir, "empty-out")
        reader.extract(destination)
        self.assertTrue(os.path.isfile(os.path.join(destination, "empty.txt")))

    def test_member_metadata_fields(self) -> None:
        blob = build_archive(
            [
                SourceMember(
                    "文件/hello.txt",
                    b"hello",
                    mime="text/plain",
                    mtime="2026-01-02T03:04:05Z",
                    mode=0o100644,
                )
            ],
            compression="none",
            created=CREATED,
        )
        reader = self.open_archive(blob)
        member = reader.find_member("文件/hello.txt")
        self.assertEqual(member.mime, "text/plain")
        self.assertEqual(member.mtime, "2026-01-02T03:04:05Z")
        self.assertEqual(member.mode, 0o100644)
        destination = os.path.join(self.tempdir, "meta-out")
        reader.extract(destination, preserve_mode=True, preserve_mtime=True)
        target = os.path.join(destination, "文件", "hello.txt")
        with open(target, "rb") as stream:
            self.assertEqual(stream.read(), b"hello")

    def test_extract_subset(self) -> None:
        blob = build_archive(
            {"a.txt": b"a", "b.txt": b"b", "c.txt": b"c"},
            compression="none",
            created=CREATED,
        )
        reader = self.open_archive(blob)
        destination = os.path.join(self.tempdir, "subset")
        written = reader.extract(destination, ["b.txt"])
        self.assertEqual(len(written), 1)
        self.assertTrue(os.path.isfile(os.path.join(destination, "b.txt")))
        self.assertFalse(os.path.exists(os.path.join(destination, "a.txt")))
        self.assertFalse(os.path.exists(os.path.join(destination, "c.txt")))

    def test_empty_archive(self) -> None:
        blob = build_archive({}, compression="none", created=CREATED)
        reader = self.open_archive(blob, "empty.mxa")
        self.assertEqual(reader.members, ())
        self.assertEqual(reader.block_entries, ())
        self.assertEqual(reader.header["data_offset"],
                         reader.header["index_offset"])
        info = reader.probe()
        self.assertEqual(info["member_count"], 0)
        self.assertEqual(info["block_count"], 0)
        self.assertIsNone(info["payload_magic"])
        self.assertEqual(reader.verify()["manifest"], "ok")

    def test_custom_metadata_is_preserved(self) -> None:
        custom = {"kind": "static-library", "version": 3}
        blob = build_archive({"a.txt": b"a"}, created=CREATED, custom=custom)
        reader = self.open_archive(blob)
        self.assertEqual(reader.metadata["custom"], custom)
        self.assertEqual(reader.probe()["custom"], custom)
        self.assertEqual(reader.verify()["manifest"], "ok")

    def test_fixed_header_only_probe(self) -> None:
        blob = build_archive({"a.txt": b"a"}, compression="none",
                             created=CREATED)
        path = _write(self.tempdir, "fixed.mxa", blob)
        fixed = read_fixed_header(path)
        reader = self.open_archive(blob)
        self.assertEqual(fixed, reader.fixed)
        self.assertEqual(fixed.version, 1)
        with self.assertRaises(MxaFormatError):
            read_fixed_header(_write(self.tempdir, "bad.mxa", b"not an archive"))

    def test_probe_full_reports_footer(self) -> None:
        blob = build_archive({"a.txt": b"a"}, compression="none",
                             created=CREATED)
        reader = self.open_archive(blob)
        info = reader.probe(full=True)
        self.assertEqual(info["footer"]["index_offset"],
                         reader.header["index_offset"])
        self.assertEqual(len(bytes.fromhex(info["footer"]["manifest_sha256"])), 32)


class TestProbeMagic(ArchiveTestCase):
    def test_magic_member_is_raw_mmap_block(self) -> None:
        blob = build_archive(
            {"a.txt": b"a" * 100, "root/magic": b"\x7fELF\x02\x01\x01"},
            compression="zstd" if fmt.zstd_available() else "none",
            created=CREATED,
        )
        reader = self.open_archive(blob)
        member = reader.find_member("root/magic")
        self.assertEqual(len(member.blocks), 1)
        entry = reader.block_entries[member.blocks[0]]
        self.assertEqual(entry.offset % 4096, 0)
        length, algo, flags, reserved = fmt.BLOCK_HEADER_STRUCT.unpack(
            bytes(reader._read_at(entry.offset, 8))
        )
        self.assertEqual(algo, fmt.ALGO_RAW)
        self.assertEqual(flags & fmt.BLOCK_FLAG_MMAP_OK,
                         fmt.BLOCK_FLAG_MMAP_OK)
        self.assertEqual(reserved, 0)
        self.assertEqual(length, 7)

        info = reader.probe()
        self.assertEqual(info["payload_magic"]["hex"], b"\x7fELF\x02\x01\x01".hex())
        self.assertIsNone(info["payload_magic_error"])

        view = reader.read_block_mmap(member.blocks[0])
        self.assertIsInstance(view, memoryview)
        self.assertEqual(bytes(view), b"\x7fELF\x02\x01\x01")
        del view

    def test_probe_does_not_decompress_other_blocks(self) -> None:
        other = b"compress me " * 1000
        blob = bytearray(
            build_archive(
                {"root/magic": b"\x7fELF", "other.bin": other},
                compression="zstd" if fmt.zstd_available() else "deflate",
                created=CREATED,
            )
        )
        reader = self.open_archive(bytes(blob))
        other_entry = reader.block_entries[
            reader.find_member("other.bin").blocks[0]
        ]
        # Flip one payload byte of the non-magic block.
        blob[other_entry.offset + 8 + 5] ^= 0xFF
        path = _write(self.tempdir, "corrupt-other.mxa", bytes(blob))

        with MxaReader(path) as probe_reader:
            info = probe_reader.probe()  # must not touch the broken block
            self.assertEqual(info["payload_magic"]["hex"], b"\x7fELF".hex())
            with self.assertRaises(MxaIntegrityError):
                probe_reader.read_member("other.bin")
            with self.assertRaises(MxaIntegrityError):
                probe_reader.verify()


class TestManifest(ArchiveTestCase):
    def setUp(self) -> None:
        super().setUp()
        self.blob = build_archive(
            {"a.txt": b"hello", "root/magic": b"\x7fELF"},
            compression="none",
            created=CREATED,
        )
        self.reader = self.open_archive(self.blob)
        self.footer_offset = len(self.blob) - fmt.FOOTER_SIZE

    def _rewrite(self, blob: bytes, name: str) -> MxaReader:
        return MxaReader(_write(self.tempdir, name, blob))

    def test_footer_digest_tamper_detected(self) -> None:
        blob = bytearray(self.blob)
        blob[self.footer_offset + 16] ^= 0x01
        reader = self._rewrite(bytes(blob), "bad-digest.mxa")
        self.addCleanup(reader.close)
        with self.assertRaises(MxaIntegrityError):
            reader.verify()

    def test_data_tamper_detected(self) -> None:
        blob = bytearray(self.blob)
        data_offset = self.reader.header["data_offset"]
        blob[data_offset + 8] ^= 0x01
        reader = self._rewrite(bytes(blob), "bad-data.mxa")
        self.addCleanup(reader.close)
        with self.assertRaises(MxaIntegrityError):
            reader.verify()

    def test_metadata_to_data_gap_is_not_manifested(self) -> None:
        header = self.reader.header
        gap_start = header["meta_offset"] + header["meta_length"]
        self.assertLess(gap_start, header["data_offset"])
        blob = bytearray(self.blob)
        blob[gap_start] = 0xFF
        reader = self._rewrite(bytes(blob), "gap.mxa")
        self.addCleanup(reader.close)
        self.assertEqual(reader.verify()["manifest"], "ok")

    def test_inter_block_padding_is_manifested(self) -> None:
        # root/magic is MMAP_OK, so there is zero padding between the first
        # block and the magic block.  The manifest covers it (section 9.1
        # item 4: "including inter-block zero padding").
        entries = self.reader.block_entries
        first_end = entries[0].offset + entries[0].clen
        self.assertLess(first_end, entries[1].offset)
        blob = bytearray(self.blob)
        blob[first_end] = 0xFF
        reader = self._rewrite(bytes(blob), "padding.mxa")
        self.addCleanup(reader.close)
        with self.assertRaises(MxaIntegrityError):
            reader.verify()


class TestReproducibility(ArchiveTestCase):
    def test_identical_bytes(self) -> None:
        members = {"b.txt": b"world", "a.txt": b"hello"}
        first = build_archive(members, created=CREATED, tool="test/1")
        second = build_archive(members, created=CREATED, tool="test/1")
        self.assertEqual(first, second)
        other = build_archive(members, created="2026-11-12T10:00:01Z",
                              tool="test/1")
        self.assertNotEqual(first, other)

    def test_directory_archives_are_reproducible(self) -> None:
        source = os.path.join(self.tempdir, "source")
        os.makedirs(os.path.join(source, "sub"))
        _write(source, "b.txt", b"b")
        _write(os.path.join(source, "sub"), "a.txt", b"a")
        first = os.path.join(self.tempdir, "first.mxa")
        second = os.path.join(self.tempdir, "second.mxa")
        create_from_directory(first, source, created=CREATED, tool="test/1")
        create_from_directory(second, source, created=CREATED, tool="test/1")
        with open(first, "rb") as f1, open(second, "rb") as f2:
            self.assertEqual(f1.read(), f2.read())

    def test_canonical_flag_and_encoding(self) -> None:
        blob = build_archive({"a.txt": b"a"}, created=CREATED)
        reader = self.open_archive(blob)
        self.assertTrue(
            reader.feature_flags & fmt.FLAG_CANONICAL_CBOR
        )
        self.assertTrue(cbor.is_canonical(reader._header_bytes))
        _ = reader.metadata  # load lazily-read CBOR blobs
        _ = reader.index
        self.assertTrue(cbor.is_canonical(reader._metadata_bytes))
        self.assertTrue(cbor.is_canonical(reader._index_bytes))

    def test_noncanonical_option(self) -> None:
        blob = build_archive(
            {"a.txt": b"a"}, created=CREATED, canonical=False
        )
        reader = self.open_archive(blob)
        self.assertFalse(reader.feature_flags & fmt.FLAG_CANONICAL_CBOR)
        self.assertEqual(reader.read_member("a.txt"), b"a")
        self.assertEqual(reader.verify()["manifest"], "ok")

    def test_root_magic_prefix(self) -> None:
        source = os.path.join(self.tempdir, "prefix-source")
        os.makedirs(source)
        _write(source, "magic", b"\x7fELF")
        output = os.path.join(self.tempdir, "prefix.mxa")
        create_from_directory(output, source, prefix="root", created=CREATED)
        with MxaReader(output) as reader:
            self.assertIsNotNone(reader.find_member("root/magic"))
            self.assertEqual(reader.probe()["payload_magic"]["hex"],
                             b"\x7fELF".hex())


if __name__ == "__main__":
    unittest.main()
