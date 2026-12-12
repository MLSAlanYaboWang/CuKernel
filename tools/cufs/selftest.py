#!/usr/bin/env python3
"""Unit tests for the CuFS v1 host implementation.

Run with ``python tools/cufs/selftest.py``.
"""

from __future__ import annotations

import os
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

from cufs import (  # noqa: E402
    MAX_FILE_SIZE,
    TYPE_DIR,
    TYPE_FILE,
    CuFS,
    CuFSError,
    format_image,
)


class CuFSBase(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls._tempdir = tempfile.TemporaryDirectory(prefix="cufs-test-")
        cls.root = cls._tempdir.name

    @classmethod
    def tearDownClass(cls):
        cls._tempdir.cleanup()

    def image_path(self, name: str, size_mib: int = 64) -> str:
        path = os.path.join(self.root, name + ".img")
        format_image(path, size_mib * 1024 * 1024)
        return path

    def mount(self, path: str, writable: bool = True) -> CuFS:
        return CuFS().mount(path, writable=writable)

    def assertClean(self, fs: CuFS) -> None:
        self.assertEqual(fs.fsck(), [])


class FormatTests(CuFSBase):
    def test_format_16_and_64_mib(self):
        for size_mib, expected_blocks in ((16, 4096), (64, 16384)):
            path = os.path.join(self.root, "size-%d.img" % size_mib)
            format_image(path, size_mib * 1024 * 1024)
            self.assertEqual(os.path.getsize(path), size_mib * 1024 * 1024)
            with self.mount(path) as fs:
                self.assertEqual(fs.total_blocks, expected_blocks)
                self.assertGreater(fs.free_blocks, 0)
                self.assertLess(fs.free_blocks, fs.total_blocks)
                root = fs.stat("/")
                self.assertEqual(root["mode"] & 0x0F, TYPE_DIR)
                self.assertEqual(root["inode"], 1)
                self.assertEqual(fs.listdir("/"), [])
                self.assertEqual(fs.tree("/"), "/\n")
                self.assertClean(fs)

    def test_format_too_small_and_unaligned(self):
        path = os.path.join(self.root, "tiny.img")
        with self.assertRaises(CuFSError):
            format_image(path, 4096)
        with self.assertRaises(CuFSError):
            format_image(path, 16 * 1024 * 1024 + 1)
        with self.assertRaises(CuFSError):
            format_image(path, 16 * 1024 * 1024, block_size=512)
        with self.assertRaises(CuFSError):
            format_image(path, 16 * 1024 * 1024, label="x" * 33)


class DirectoryTests(CuFSBase):
    def test_nested_directories_and_links(self):
        path = self.image_path("nested")
        with self.mount(path) as fs:
            fs.mkdir("/a")
            fs.mkdir("/a/b")
            fs.mkdir("/a/b/c")
            fs.write_file("/a/b/c/file.txt", b"nested")
            self.assertEqual(fs.stat("/")["links"], 3)  # . + .. + /a
            self.assertEqual(fs.stat("/a")["links"], 3)  # . + .. + /a/b
            self.assertEqual(fs.stat("/a/b")["links"], 3)
            self.assertEqual(fs.stat("/a/b/c")["links"], 2)
            self.assertEqual(
                [e["name"] for e in fs.listdir("/a/b/c")], ["file.txt"]
            )
            tree = fs.tree("/")
            self.assertIn("/", tree)
            self.assertIn("a/", tree)
            self.assertIn("b/", tree)
            self.assertIn("c/", tree)
            self.assertIn("file.txt", tree)
            self.assertClean(fs)

    def test_dot_and_dotdot_are_real_entries(self):
        path = self.image_path("dots")
        with self.mount(path) as fs:
            fs.mkdir("/a")
            fs.mkdir("/a/b")
            child_ino, _ = fs._lookup("/a/b")
            parent_ino, _ = fs._lookup("/a")
            entries = fs._directory_entries(fs._read_inode(child_ino))
            dots = {entry["name"]: entry["inode"] for entry in entries}
            self.assertEqual(dots["."], child_ino)
            self.assertEqual(dots[".."], parent_ino)
            root_entries = fs._directory_entries(fs._read_inode(1))
            root_dots = {entry["name"]: entry["inode"] for entry in root_entries}
            self.assertEqual(root_dots["."], 1)
            self.assertEqual(root_dots[".."], 1)

    def test_long_and_illegal_names(self):
        path = self.image_path("names")
        long_name = "n" * 255
        with self.mount(path) as fs:
            fs.write_file("/" + long_name, b"long")
            self.assertIn(long_name, [e["name"] for e in fs.listdir("/")])
            fs.write_file("/CaseSensitive", b"upper")
            fs.write_file("/casesensitive", b"lower")
            self.assertEqual(fs.read_file("/CaseSensitive"), b"upper")
            self.assertEqual(fs.read_file("/casesensitive"), b"lower")
            fs.mkdir("/dir")
            with self.assertRaises(CuFSError):
                fs.mkdir("/dir")
            with self.assertRaises(CuFSError):
                fs.mkdir("/" + "n" * 256)
            with self.assertRaises(CuFSError):
                fs.write_file("relative", b"x")
            with self.assertRaises(CuFSError):
                fs.write_file("/..", b"x")
            with self.assertRaises(CuFSError):
                fs.write_file("/.", b"x")
            with self.assertRaises(CuFSError):
                fs.mkdir("/a//b")
            with self.assertRaises(CuFSError):
                fs.mkdir("/trailing/")
            with self.assertRaises(CuFSError):
                fs.write_file("/bad\\name", b"x")
            with self.assertRaises(CuFSError):
                fs.write_file("/bad\x00name", b"x")
            with self.assertRaises(CuFSError):
                fs.stat("/does/not/exist")
            self.assertClean(fs)


class FileTests(CuFSBase):
    def test_write_read_sizes(self):
        path = self.image_path("sizes")
        cases = [
            (b"x", 1),
            (b"y" * 4096, 4096),
            (bytes((i * 31) & 0xFF for i in range(3 * 1024 * 1024)), 3 * 1024 * 1024),
        ]
        with self.mount(path) as fs:
            for index, (data, size) in enumerate(cases):
                name = "/file%d" % index
                fs.write_file(name, data)
                self.assertEqual(fs.stat(name)["size"], size)
                self.assertEqual(fs.read_file(name), data)

    def test_truncate_extend_and_limit(self):
        path = self.image_path("truncate")
        with self.mount(path) as fs:
            fs.write_file("/f", b"abcdefgh" * 1024)
            fs.truncate("/f", 100)
            self.assertEqual(fs.stat("/f")["size"], 100)
            self.assertEqual(fs.read_file("/f"), (b"abcdefgh" * 1024)[:100])
            fs.truncate("/f", 5000)
            data = fs.read_file("/f")
            self.assertEqual(len(data), 5000)
            self.assertEqual(data[:100], (b"abcdefgh" * 1024)[:100])
            self.assertEqual(data[100:], b"\x00" * 4900)
            fs.truncate("/f", 0)
            self.assertEqual(fs.read_file("/f"), b"")

            fs.write_file("/max", b"M" * MAX_FILE_SIZE)
            self.assertEqual(fs.stat("/max")["size"], MAX_FILE_SIZE)
            self.assertEqual(len(fs.read_file("/max")), MAX_FILE_SIZE)
            self.assertClean(fs)
            with self.assertRaises(CuFSError):
                fs.write_file("/too-big", b"X" * (MAX_FILE_SIZE + 1))
            with self.assertRaises(CuFSError):
                fs.truncate("/max", MAX_FILE_SIZE + 1)

    def test_indirect_block_allocation(self):
        path = self.image_path("indirect")
        block = 4096
        data = bytes(range(256)) * ((11 * block + 123 + 255) // 256)
        data = data[: 11 * block + 123]
        with self.mount(path) as fs:
            free_before = fs.free_blocks
            fs.write_file("/indirect", data)
            inode_no, inode = fs._lookup("/indirect")
            self.assertTrue(all(inode["blocks"]))
            self.assertNotEqual(inode["indirect"], 0)
            self.assertEqual(fs.read_file("/indirect"), data)
            # 12 data blocks plus one indirect block.
            self.assertEqual(free_before - fs.free_blocks, 13)
            self.assertClean(fs)
            fs.truncate("/indirect", 4096)
            inode_no, inode = fs._lookup("/indirect")
            self.assertEqual(inode["indirect"], 0)
            self.assertEqual(fs.free_blocks, free_before - 1)
            fs.truncate("/indirect", 0)
            self.assertEqual(fs.free_blocks, free_before)
            self.assertClean(fs)

    def test_remove_rename_and_replacement(self):
        path = self.image_path("rename")
        with self.mount(path) as fs:
            fs.mkdir("/a")
            fs.mkdir("/b")
            fs.write_file("/a/file", b"payload")
            fs.write_file("/a/other", b"other")
            fs.rename("/a/file", "/a/renamed")
            self.assertEqual(fs.read_file("/a/renamed"), b"payload")
            with self.assertRaises(CuFSError):
                fs.read_file("/a/file")

            fs.rename("/a/renamed", "/b/moved")
            self.assertEqual(fs.read_file("/b/moved"), b"payload")
            self.assertEqual(fs.stat("/a")["links"], 2)
            self.assertEqual(fs.stat("/b")["links"], 2)

            fs.mkdir("/a/sub")
            fs.rename("/a/sub", "/b/sub")
            self.assertEqual(fs.stat("/a")["links"], 2)
            self.assertEqual(fs.stat("/b")["links"], 3)
            self.assertEqual(fs.stat("/b/sub")["links"], 2)
            self.assertEqual(fs.listdir("/b/sub"), [])
            self.assertClean(fs)

            fs.write_file("/b/replace", b"old")
            fs.rename("/a/other", "/b/replace")
            self.assertEqual(fs.read_file("/b/replace"), b"other")

            with self.assertRaises(CuFSError):
                fs.rename("/b", "/b/sub/inside")
            with self.assertRaises(CuFSError):
                fs.remove("/b")  # not empty
            fs.remove("/b/moved")
            fs.remove("/b/replace")
            fs.remove("/b/sub")
            fs.remove("/a")  # now empty
            self.assertEqual([e["name"] for e in fs.listdir("/")], ["b"])
            self.assertEqual(fs.listdir("/")[0]["type"], TYPE_DIR)
            fs.remove("/b")
            self.assertEqual(fs.listdir("/"), [])
            self.assertEqual(fs.stat("/")["links"], 2)
            self.assertClean(fs)

    def test_free_count_accounting(self):
        path = self.image_path("free")
        with self.mount(path) as fs:
            base = fs.free_blocks
            fs.write_file("/one", b"x")
            self.assertEqual(fs.free_blocks, base - 1)
            fs.write_file("/two", b"y" * 4097)
            self.assertEqual(fs.free_blocks, base - 3)
            fs.mkdir("/dir")
            self.assertEqual(fs.free_blocks, base - 4)
            fs.remove("/two")
            self.assertEqual(fs.free_blocks, base - 2)
            fs.remove("/dir")
            self.assertEqual(fs.free_blocks, base - 1)
            fs.remove("/one")
            self.assertEqual(fs.free_blocks, base)
            self.assertClean(fs)

    def test_full_disk_error_is_clean(self):
        path = self.image_path("full", size_mib=16)
        payload = b"F" * (4 * 1024 * 1024)
        with self.mount(path) as fs:
            before = fs.free_blocks
            written = 0
            with self.assertRaises(CuFSError):
                while True:
                    fs.write_file("/file%d" % written, payload)
                    written += 1
            self.assertGreater(written, 0)
            self.assertEqual(fs.free_blocks, before - written * 1025)
            self.assertEqual(len(fs.listdir("/")), written)
            self.assertClean(fs)
            after_failure = fs.free_blocks
            with self.assertRaises(CuFSError):
                fs.write_file("/nope", payload)
            self.assertEqual(fs.free_blocks, after_failure)
            self.assertClean(fs)
            fs.remove("/file0")
            self.assertGreater(fs.free_blocks, after_failure)
            self.assertClean(fs)

    def test_reopen_mounted_image(self):
        path = self.image_path("reopen")
        with self.mount(path) as fs:
            fs.mkdir("/data")
            fs.write_file("/data/file", b"persisted")
            fs.close()
            with self.mount(path, writable=False) as fs2:
                self.assertEqual(fs2.read_file("/data/file"), b"persisted")
                self.assertEqual(fs2.listdir("/"), [{"name": "data", "inode": fs2.stat("/data")["inode"], "type": TYPE_DIR}])
                self.assertClean(fs2)
            with self.mount(path, writable=True) as fs3:
                fs3.write_file("/data/file", b"updated")
                self.assertEqual(fs3.fsck(), [])

            with self.mount(path, writable=False) as fs4, self.mount(path, writable=False) as fs5:
                self.assertEqual(fs4.read_file("/data/file"), b"updated")
                self.assertEqual(fs5.read_file("/data/file"), b"updated")
            # Close the outer context's already-closed handle safely.
        with self.mount(path, writable=False) as fs6:
            self.assertEqual(fs6.read_file("/data/file"), b"updated")
            self.assertClean(fs6)


if __name__ == "__main__":
    unittest.main(verbosity=2)
