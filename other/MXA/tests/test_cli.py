"""End-to-end tests for the ``python -m mxa`` command line interface."""

from __future__ import annotations

import json
import os
import subprocess
import sys
import tempfile
import unittest

PROJECT_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


class CliTestCase(unittest.TestCase):
    def setUp(self) -> None:
        self._temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self._temporary.cleanup)
        self.tempdir = self._temporary.name
        self.source = os.path.join(self.tempdir, "source")
        os.makedirs(os.path.join(self.source, "sub"))
        self.write(os.path.join(self.source, "a.txt"), b"hello")
        self.write(os.path.join(self.source, "sub", "b.bin"), bytes(range(256)) * 10)
        self.archive = os.path.join(self.tempdir, "archive.mxa")
        self.env = dict(os.environ)
        self.env["SOURCE_DATE_EPOCH"] = "1700000000"

    @staticmethod
    def write(path: str, data: bytes) -> None:
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "wb") as stream:
            stream.write(data)

    def run_cli(self, *args: str, timeout: int = 120) -> subprocess.CompletedProcess:
        return subprocess.run(
            [sys.executable, "-m", "mxa", *args],
            cwd=PROJECT_ROOT,
            env=self.env,
            capture_output=True,
            timeout=timeout,
        )

    def test_create_info_cat_extract_verify(self) -> None:
        created = self.run_cli("create", self.archive, self.source)
        self.assertEqual(created.returncode, 0, created.stderr.decode())

        info = self.run_cli("info", "--json", self.archive)
        self.assertEqual(info.returncode, 0, info.stderr.decode())
        payload = json.loads(info.stdout)
        self.assertEqual(payload["version"], 1)
        self.assertEqual(payload["member_count"], 2)
        self.assertIn("CANONICAL_CBOR", payload["feature_flags_names"])
        self.assertEqual(payload["header"]["created"], "2023-11-14T22:13:20Z")

        listing = self.run_cli("list", self.archive)
        self.assertEqual(listing.returncode, 0, listing.stderr.decode())
        self.assertEqual(
            listing.stdout.decode().splitlines(), ["a.txt", "sub/b.bin"]
        )

        cat = self.run_cli("cat", self.archive, "a.txt")
        self.assertEqual(cat.returncode, 0, cat.stderr.decode())
        self.assertEqual(cat.stdout, b"hello")

        destination = os.path.join(self.tempdir, "out")
        extracted = self.run_cli("extract", self.archive, destination)
        self.assertEqual(extracted.returncode, 0, extracted.stderr.decode())
        with open(os.path.join(destination, "a.txt"), "rb") as stream:
            self.assertEqual(stream.read(), b"hello")
        with open(os.path.join(destination, "sub", "b.bin"), "rb") as stream:
            self.assertEqual(stream.read(), bytes(range(256)) * 10)

        verified = self.run_cli("verify", self.archive)
        self.assertEqual(verified.returncode, 0, verified.stderr.decode())
        self.assertIn(b"manifest ok", verified.stdout)

    def test_corrupt_footer_probe_succeeds_verify_fails(self) -> None:
        created = self.run_cli("create", self.archive, self.source)
        self.assertEqual(created.returncode, 0, created.stderr.decode())
        with open(self.archive, "rb") as stream:
            blob = bytearray(stream.read())
        blob[-8:] = b"BROKEN!!"
        with open(self.archive, "wb") as stream:
            stream.write(blob)

        info = self.run_cli("info", self.archive)
        self.assertEqual(info.returncode, 0, info.stderr.decode())
        verified = self.run_cli("verify", self.archive)
        self.assertEqual(verified.returncode, 1)
        self.assertIn(b"magic", verified.stderr.lower())

    def test_source_date_epoch_reproducibility(self) -> None:
        second = os.path.join(self.tempdir, "second.mxa")
        self.assertEqual(self.run_cli("create", self.archive, self.source).returncode, 0)
        self.assertEqual(self.run_cli("create", second, self.source).returncode, 0)
        with open(self.archive, "rb") as first_stream, open(second, "rb") as second_stream:
            self.assertEqual(first_stream.read(), second_stream.read())

    def test_version_and_missing_file(self) -> None:
        version = self.run_cli("--version")
        self.assertEqual(version.returncode, 0)
        self.assertIn(b"mxa", version.stdout)
        missing = self.run_cli("info", os.path.join(self.tempdir, "missing.mxa"))
        self.assertEqual(missing.returncode, 1)
        self.assertTrue(missing.stderr)


if __name__ == "__main__":
    unittest.main()
