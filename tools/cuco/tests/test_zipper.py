from __future__ import annotations

import pathlib
import sys
import tempfile
import unittest
import zipfile

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[2]))

import cuco
from support import make_cucm, make_cuex, make_png


class ZipperTests(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.root = pathlib.Path(self.temporary.name)
        self.source = self.root / "source"
        self.source.mkdir()
        (self.source / "a.txt").write_bytes(b"alpha")
        (self.source / "sub").mkdir()
        (self.source / "sub" / "b.txt").write_bytes(b"beta")

    def tearDown(self):
        self.temporary.cleanup()

    def test_zip_round_trip(self):
        archive = self.root / "out.zip"
        cuco.zip_path(self.source, archive)
        destination = self.root / "unzipped"
        written = cuco.unzip_path(archive, destination)
        self.assertEqual(sorted(written), ["a.txt", "sub/b.txt"])
        self.assertEqual((destination / "a.txt").read_bytes(), b"alpha")
        self.assertEqual((destination / "sub" / "b.txt").read_bytes(), b"beta")

    def test_zip_output_is_deterministic(self):
        first = self.root / "one.zip"
        second = self.root / "two.zip"
        cuco.zip_path(self.source, first)
        cuco.zip_path(self.source, second)
        self.assertEqual(first.read_bytes(), second.read_bytes())

    def test_zip_missing_source_rejected(self):
        with self.assertRaisesRegex(cuco.CucoError, "does not exist"):
            cuco.zip_path(self.root / "missing", self.root / "out.zip")

    def test_unzip_rejects_path_traversal(self):
        archive = self.root / "evil.zip"
        with zipfile.ZipFile(archive, "w") as handle:
            handle.writestr("../escape.txt", b"evil")
        with self.assertRaisesRegex(cuco.CucoError, "unsafe path segment"):
            cuco.unzip_path(archive, self.root / "out")
        self.assertFalse((self.root / "escape.txt").exists())

    def test_unzip_rejects_absolute_member(self):
        archive = self.root / "absolute.zip"
        with zipfile.ZipFile(archive, "w") as handle:
            handle.writestr("/absolute.txt", b"evil")
        with self.assertRaisesRegex(cuco.CucoError, "absolute"):
            cuco.unzip_path(archive, self.root / "out")

    def test_unzip_rejects_symlink_member(self):
        archive = self.root / "symlink.zip"
        info = zipfile.ZipInfo("link")
        info.external_attr = (0o120777 << 16)
        with zipfile.ZipFile(archive, "w") as handle:
            handle.writestr(info, b"target")
        with self.assertRaisesRegex(cuco.CucoError, "symlink"):
            cuco.unzip_path(archive, self.root / "out")

    def test_mxa_pack_and_unpack(self):
        archive = self.root / "out.mxa"
        cuco.pack_directory(self.source, archive, "mxa")
        destination = self.root / "mxa-out"
        written = cuco.unpack_archive(archive, destination)
        self.assertEqual(sorted(written), ["a.txt", "sub/b.txt"])
        self.assertEqual((destination / "a.txt").read_bytes(), b"alpha")

    def test_unpack_auto_detects_mxa_with_unknown_suffix(self):
        archive = self.root / "renamed.bin"
        cuco.pack_directory(self.source, archive, "mxa")
        destination = self.root / "sniffed"
        written = cuco.unpack_archive(archive, destination)
        self.assertIn("a.txt", written)

    def test_unpack_auto_detects_zip(self):
        archive = self.root / "renamed.dat"
        cuco.zip_path(self.source, archive)
        destination = self.root / "sniffed-zip"
        written = cuco.unpack_archive(archive, destination)
        self.assertIn("a.txt", written)

    def test_unpack_unknown_format_rejected(self):
        unknown = self.root / "unknown.bin"
        unknown.write_bytes(b"not an archive")
        with self.assertRaisesRegex(cuco.CucoError, "cannot determine archive format"):
            cuco.unpack_archive(unknown, self.root / "out")

    def test_pack_cucm_directory(self):
        directory = self.root / "cucm-src"
        (directory / "x86_64").mkdir(parents=True)
        (directory / "aarch64").mkdir()
        (directory / "description").write_text("packed command", encoding="utf-8")
        (directory / "x86_64" / "Hello.bin").write_bytes(make_cuex())
        (directory / "aarch64" / "Hello.bin").write_bytes(make_cuex())
        archive = self.root / "Hello.cucm"
        cuco.pack_directory(directory, archive, "cucm")
        parsed = cuco.parse_cucm(archive)
        self.assertEqual(parsed["name"], "Hello")
        self.assertEqual(parsed["description"], "packed command")

    def test_pack_cupk_directory(self):
        directory = self.root / "cupk-src"
        (directory / "prog").mkdir(parents=True)
        (directory / "auto").mkdir()
        (directory / "icon").mkdir()
        (directory / "belonging").write_text("app", encoding="utf-8")
        (directory / "arch").write_text("all", encoding="utf-8")
        (directory / "version").write_text("1.0.0", encoding="utf-8")
        (directory / "rely").write_text("lib >= 1.0.0", encoding="utf-8")
        (directory / "description").write_text("packed app", encoding="utf-8")
        (directory / "prog" / "app.cucm").write_bytes(make_cucm("app"))
        (directory / "auto" / "boot.cush").write_bytes(b"echo boot\n")
        for size in (32, 64, 128):
            (directory / "icon" / str(size)).write_bytes(make_png(size))
        archive = self.root / "app.cupk"
        cuco.pack_directory(directory, archive, "cupk")
        parsed = cuco.parse_cupk(archive)
        self.assertEqual(parsed["name"], "app")
        self.assertEqual(parsed["version"], "1.0.0")
        self.assertEqual(parsed["dependencies"][0]["name"], "lib")
        self.assertEqual(parsed["description"], "packed app")

        destination = self.root / "cupk-out"
        cuco.unpack_archive(archive, destination)
        self.assertTrue((destination / "prog" / "app.cucm").is_file())
        self.assertTrue((destination / "belonging").is_file())

    def test_pack_cuic_directory(self):
        directory = self.root / "cuic-src"
        directory.mkdir()
        for size in (32, 64, 128):
            (directory / f"{size}x{size}.png").write_bytes(make_png(size))
        (directory / "meta").write_text("artist=cuco\n", encoding="utf-8")
        archive = self.root / "icons.cuic"
        cuco.pack_directory(directory, archive, "cuic")
        parsed = cuco.parse_cuic(archive)
        self.assertEqual(sorted(parsed), [32, 64, 128])
        destination = self.root / "cuic-out"
        cuco.unpack_archive(archive, destination)
        self.assertEqual((destination / "meta").read_text(), "artist=cuco")

    def test_pack_cudv_directory(self):
        directory = self.root / "cudv-src"
        (directory / "x86_64").mkdir(parents=True)
        (directory / "aarch64").mkdir()
        (directory / "description").write_text("Demo driver",
                                               encoding="utf-8")
        (directory / "driver.tab").write_text("version=0.3\nkind=char\n",
                                              encoding="utf-8")
        (directory / "x86_64" / "demo.drv").write_bytes(b"x86")
        (directory / "aarch64" / "demo.drv").write_bytes(b"arm")
        archive = self.root / "demo.cudv"
        cuco.pack_directory(directory, archive, "cudv")
        parsed = cuco.parse_cudv(archive)
        self.assertEqual(parsed["name"], "demo")
        self.assertEqual(parsed["driver"]["version"], "0.3")
        self.assertEqual(parsed["payloads"]["x86_64"], b"x86")
        self.assertEqual(parsed["payloads"]["aarch64"], b"arm")

    def test_pack_infers_format_from_suffix(self):
        archive = self.root / "inferred.mxa"
        cuco.pack_directory(self.source, archive)
        self.assertTrue(cuco.unpack_archive(archive, self.root / "inferred-out"))

    def test_pack_rejects_non_directory(self):
        with self.assertRaisesRegex(cuco.CucoError, "not a directory"):
            cuco.pack_directory(self.source / "a.txt", self.root / "x.mxa", "mxa")


if __name__ == "__main__":
    unittest.main()
