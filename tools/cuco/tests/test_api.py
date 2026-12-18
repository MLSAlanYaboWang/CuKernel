from __future__ import annotations

import contextlib
import io
import json
import pathlib
import sys
import tempfile
import unittest

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[2]))

import cuco
from cuco.cli import main
from support import make_cuex


class ApiTests(unittest.TestCase):
    def test_stable_exports(self):
        required = [
            "CucoError",
            "build_cucm",
            "parse_cucm",
            "build_cupk",
            "parse_cupk",
            "version_satisfies",
            "resolve_dependencies",
            "install_package",
            "remove_package",
            "build_cuic",
            "parse_cuic",
            "run_script",
            "zip_path",
            "unzip_path",
            "pack_directory",
            "unpack_archive",
        ]
        for name in required:
            with self.subTest(name=name):
                self.assertTrue(hasattr(cuco, name))
                self.assertIn(name, cuco.__all__)
        self.assertEqual(cuco.__version__, "2026Y12M")

    def test_parse_accepts_path(self):
        with tempfile.TemporaryDirectory() as temporary:
            path = pathlib.Path(temporary) / "cmd.cucm"
            path.write_bytes(
                cuco.build_cucm(
                    "cmd",
                    "from a path",
                    {"x86_64": make_cuex(), "aarch64": make_cuex()},
                )
            )
            parsed = cuco.parse_cucm(path)
            self.assertEqual(parsed["name"], "cmd")
            self.assertEqual(parsed["path"], str(path))


class CliTests(unittest.TestCase):
    def _run_main(self, argv):
        stdout = io.StringIO()
        stderr = io.StringIO()
        with contextlib.redirect_stdout(stdout), contextlib.redirect_stderr(stderr):
            status = main(argv)
        return status, stdout.getvalue(), stderr.getvalue()

    def test_help(self):
        status, stdout, _ = self._run_main(["help"])
        self.assertEqual(status, 0)
        self.assertIn("cucm", stdout)
        status, _, _ = self._run_main(["help", "cupk"])
        self.assertEqual(status, 0)

    def test_cucm_build_and_inspect(self):
        with tempfile.TemporaryDirectory() as temporary:
            directory = pathlib.Path(temporary)
            x86 = directory / "x86.bin"
            arm = directory / "arm.bin"
            x86.write_bytes(make_cuex())
            arm.write_bytes(make_cuex())
            output = directory / "Cmd.cucm"
            status, stdout, stderr = self._run_main(
                [
                    "cucm",
                    "build",
                    str(output),
                    "--name",
                    "Cmd",
                    "--description",
                    "cli command",
                    "--x86_64",
                    str(x86),
                    "--aarch64",
                    str(arm),
                ]
            )
            self.assertEqual(status, 0, stderr)
            self.assertTrue(output.is_file())
            self.assertIn("created", stdout)

            status, stdout, stderr = self._run_main(
                ["cucm", "inspect", str(output), "--json"]
            )
            self.assertEqual(status, 0, stderr)
            payload = json.loads(stdout)
            self.assertEqual(payload["name"], "Cmd")
            self.assertEqual(payload["description"], "cli command")

            selected = directory / "selected.bin"
            status, stdout, stderr = self._run_main(
                [
                    "cucm",
                    "extract",
                    str(output),
                    str(selected),
                    "--arch",
                    "x86_64",
                ]
            )
            self.assertEqual(status, 0, stderr)
            self.assertEqual(selected.read_bytes(), x86.read_bytes())

    def test_cush_check(self):
        with tempfile.TemporaryDirectory() as temporary:
            path = pathlib.Path(temporary) / "ok.cush"
            path.write_text("echo ok\n", encoding="utf-8")
            status, _, _ = self._run_main(["cush", "check", str(path)])
            self.assertEqual(status, 0)
            path.write_text('echo "bad\n', encoding="utf-8")
            status, _, stderr = self._run_main(["cush", "check", str(path)])
            self.assertEqual(status, 2)
            self.assertIn("unterminated", stderr)

    def test_cup_list_empty(self):
        with tempfile.TemporaryDirectory() as temporary:
            status, stdout, _ = self._run_main(["cup", "list", "--root", temporary])
            self.assertEqual(status, 0)
            self.assertIn("no packages installed", stdout)

    def test_error_status(self):
        status, _, stderr = self._run_main(["cucm", "inspect", "does-not-exist"])
        self.assertEqual(status, 1)
        self.assertIn("cuco: error:", stderr)


if __name__ == "__main__":
    unittest.main()
