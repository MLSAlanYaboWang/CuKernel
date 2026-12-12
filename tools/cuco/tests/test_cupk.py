from __future__ import annotations

import pathlib
import sys
import tempfile
import unittest

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[2]))

import cuco
from cuco.mxautil import build_mxa
from support import make_cucm, make_cupk, make_icons, make_png


class CupkFormatTests(unittest.TestCase):
    def test_round_trip(self):
        icons = make_icons()
        blob = make_cupk(
            "demo",
            "1.2.3",
            ["lib >= 1.0.0", "base"],
            auto={"boot.cush": b"echo boot\n"},
            icon=icons,
            arch="x86_64",
            description="demo package",
        )
        parsed = cuco.parse_cupk(blob)
        self.assertEqual(parsed["name"], "demo")
        self.assertEqual(parsed["belonging"], "demo")
        self.assertEqual(parsed["arch"], "x86_64")
        self.assertEqual(parsed["version"], "1.2.3")
        self.assertEqual(
            parsed["dependencies"],
            [
                {"name": "lib", "relation": ">=", "version": "1.0.0"},
                {"name": "base", "relation": ">=", "version": None},
            ],
        )
        self.assertEqual(parsed["rely"], "lib >= 1.0.0\nbase")
        self.assertEqual(sorted(parsed["prog"]), ["demo.cucm"])
        self.assertEqual(parsed["auto"], {"boot.cush": b"echo boot\n"})
        self.assertEqual(sorted(parsed["icon"]), [32, 64, 128])
        self.assertEqual(parsed["description"], "demo package")

    def test_rely_accepts_list_and_string(self):
        from_list = make_cupk("a", "1.0.0", ["lib >= 1.0.0", "x = 2.0.0"])
        from_string = make_cupk("a", "1.0.0", "lib >= 1.0.0\nx = 2.0.0")
        self.assertEqual(
            cuco.parse_cupk(from_list)["dependencies"],
            cuco.parse_cupk(from_string)["dependencies"],
        )

    def test_bad_version_rejected(self):
        for version in ("1.2", "1.2.3.4", "01.2.3", "1.a.3", ""):
            with self.subTest(version=version):
                with self.assertRaises(cuco.CucoError):
                    make_cupk("bad", version)

    def test_bad_arch_rejected(self):
        with self.assertRaisesRegex(cuco.CucoError, "arch must be one of"):
            make_cupk("bad", "1.0.0", arch="riscv")

    def test_bad_belonging_rejected(self):
        with self.assertRaises(cuco.CucoError):
            make_cupk("a/b", "1.0.0")

    def test_prog_extension_rejected(self):
        with self.assertRaisesRegex(cuco.CucoError, "unsupported extension"):
            make_cupk("bad", "1.0.0", prog={"tool.exe": b"binary"})

    def test_empty_prog_rejected(self):
        with self.assertRaisesRegex(cuco.CucoError, "at least one prog"):
            cuco.build_cupk("bad", "all", "1.0.0", "", {}, None, None)

    def test_auto_extension_rejected(self):
        with self.assertRaisesRegex(cuco.CucoError, "must end with '.cush'"):
            make_cupk("bad", "1.0.0", auto={"boot.txt": b"echo"})

    def test_icon_dimensions_rejected(self):
        with self.assertRaisesRegex(cuco.CucoError, "exactly 64x64 is required"):
            make_cupk("bad", "1.0.0", icon={32: make_png(32), 64: make_png(32), 128: make_png(128)})

    def test_duplicate_dependency_rejected(self):
        with self.assertRaisesRegex(cuco.CucoError, "more than once"):
            make_cupk("bad", "1.0.0", ["lib >= 1.0.0", "lib >= 2.0.0"])

    def test_malformed_dependency_rejected(self):
        with self.assertRaisesRegex(cuco.CucoError, "not a valid dependency"):
            make_cupk("bad", "1.0.0", ["lib >= "])

    def test_parse_rejects_missing_required_member(self):
        blob = build_mxa(
            {
                "belonging": b"x",
                "arch": b"all",
                "version": b"1.0.0",
                "prog/x.cuex": b"payload",
            }
        )
        with self.assertRaisesRegex(cuco.CucoError, "missing required member 'rely'"):
            cuco.parse_cupk(blob)

    def test_parse_rejects_bad_version(self):
        blob = build_mxa(
            {
                "belonging": b"x",
                "arch": b"all",
                "version": b"1.2",
                "rely": b"",
                "prog/x.cuex": b"payload",
            }
        )
        with self.assertRaisesRegex(cuco.CucoError, "MAJOR.MINOR.PATCH"):
            cuco.parse_cupk(blob)

    def test_parse_rejects_unexpected_member(self):
        blob = build_mxa(
            {
                "belonging": b"x",
                "arch": b"all",
                "version": b"1.0.0",
                "rely": b"",
                "prog/x.cuex": b"payload",
                "extra": b"nope",
            }
        )
        with self.assertRaisesRegex(cuco.CucoError, "unexpected CuPk member"):
            cuco.parse_cupk(blob)


class VersionTests(unittest.TestCase):
    def test_relations(self):
        cases = [
            ("1.2.3", ">=", "1.2.0", True),
            ("1.2.0", ">=", "1.2.0", True),
            ("1.1.9", ">=", "1.2.0", False),
            ("1.2.3", ">", "1.2.3", False),
            ("1.2.4", ">", "1.2.3", True),
            ("1.2.3", "<=", "1.2.3", True),
            ("1.2.3", "<", "1.2.3", False),
            ("1.2.3", "=", "1.2.3", True),
            ("1.2", "=", "1.2.0", True),
            ("2", ">=", "2.0.0", True),
        ]
        for installed, relation, required, expected in cases:
            with self.subTest(installed=installed, relation=relation, required=required):
                self.assertEqual(
                    cuco.version_satisfies(installed, relation, required), expected
                )

    def test_bad_relation_rejected(self):
        with self.assertRaisesRegex(cuco.CucoError, "unsupported version relation"):
            cuco.version_satisfies("1.0.0", "~=", "1.0.0")


class DependencyTests(unittest.TestCase):
    def _lookup(self, blobs):
        return lambda name: blobs.get(name)

    def test_depth_first_order(self):
        core = make_cupk("core", "1.0.0")
        lib = make_cupk("lib", "1.0.0", "core >= 1.0.0")
        base = make_cupk("base", "1.0.0")
        app = make_cupk("app", "1.0.0", ["lib >= 1.0.0", "base >= 1.0.0"])
        resolved = cuco.resolve_dependencies(
            app, {}, self._lookup({"core": core, "lib": lib, "base": base})
        )
        self.assertEqual([package["name"] for package in resolved], ["core", "lib", "base"])

    def test_already_installed_is_not_resolved_or_reinstalled(self):
        lib = make_cupk("lib", "1.0.0")
        app = make_cupk("app", "1.0.0", "lib >= 1.0.0")
        resolved = cuco.resolve_dependencies(
            app, {"lib": {"version": "2.0.0"}}, self._lookup({"lib": lib})
        )
        self.assertEqual(resolved, [])

    def test_installed_string_version(self):
        app = make_cupk("app", "1.0.0", "lib >= 1.0.0")
        self.assertEqual(cuco.resolve_dependencies(app, {"lib": "2.0.0"}, None), [])

    def test_missing_dependency_without_lookup(self):
        app = make_cupk("app", "1.0.0", "lib >= 1.0.0")
        with self.assertRaisesRegex(cuco.CucoError, "no lookup callback"):
            cuco.resolve_dependencies(app, {}, None)

    def test_missing_dependency_returned_none(self):
        app = make_cupk("app", "1.0.0", "lib >= 1.0.0")
        with self.assertRaisesRegex(cuco.CucoError, "missing dependency 'lib >= 1.0.0'"):
            cuco.resolve_dependencies(app, {}, self._lookup({}))

    def test_conflicting_dependency_constraints_rejected(self):
        lib = make_cupk("lib", "1.5.0")
        dep = make_cupk("dep", "1.0.0", "lib >= 2.0.0")
        app = make_cupk("app", "1.0.0", ["lib >= 1.0.0", "dep >= 1.0.0"])
        with self.assertRaisesRegex(cuco.CucoError, "conflicting dependencies"):
            cuco.resolve_dependencies(
                app, {}, self._lookup({"lib": lib, "dep": dep})
            )

    def test_resolved_version_must_satisfy(self):
        app = make_cupk("app", "1.0.0", "lib >= 2.0.0")
        lib = make_cupk("lib", "1.0.0")
        with self.assertRaisesRegex(cuco.CucoError, "does not satisfy"):
            cuco.resolve_dependencies(app, {}, self._lookup({"lib": lib}))

    def test_cycle_rejected(self):
        a = make_cupk("a", "1.0.0", "b >= 1.0.0")
        b = make_cupk("b", "1.0.0", "a >= 1.0.0")
        with self.assertRaisesRegex(cuco.CucoError, "dependency cycle"):
            cuco.resolve_dependencies(a, {}, self._lookup({"a": a, "b": b}))

    def test_depth_limit(self):
        packages = {}
        for index in range(18):
            rely = f"p{index + 1} >= 1.0.0" if index < 17 else ""
            packages[f"p{index}"] = make_cupk(f"p{index}", "1.0.0", rely)
        with self.assertRaisesRegex(cuco.CucoError, "exceeds 16 levels"):
            cuco.resolve_dependencies(
                packages["p0"], {}, self._lookup(packages)
            )


class InstallTests(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.root = pathlib.Path(self.temporary.name)
        self.icons = make_icons()

    def tearDown(self):
        self.temporary.cleanup()

    def _app(self):
        return make_cupk(
            "app",
            "1.0.0",
            "lib >= 1.0.0",
            auto={"boot.cush": b"echo boot\n"},
            icon=self.icons,
        )

    def _lookup(self, blobs):
        return lambda name: blobs.get(name)

    def test_install_tree_layout(self):
        lib = make_cupk("lib", "1.5.0")
        app = self._app()
        summary = cuco.install_package(
            app, self.root, lookup=self._lookup({"lib": lib})
        )
        self.assertTrue(summary["installed"])
        self.assertEqual(summary["dependencies"], ["lib"])
        application = self.root / "software" / "application"
        app_dir = application / "app"
        self.assertTrue((app_dir / "prog" / "app.cucm").is_file())
        self.assertTrue((app_dir / "auto" / "boot.cush").is_file())
        for size in (32, 64, 128):
            self.assertTrue((app_dir / "icon" / str(size)).is_file())
        self.assertEqual((app_dir / "version").read_text(), "1.0.0")
        self.assertEqual((app_dir / "belonging").read_text(), "app")
        self.assertEqual((app_dir / "rely").read_text(), "lib >= 1.0.0")
        self.assertEqual((app_dir / "arch").read_text(), "all")
        installed = cuco.parse_cupk(app_dir / "installed.cupk")
        self.assertEqual(installed["name"], "app")
        self.assertIn("app.cucm", installed["prog"])
        self.assertTrue((application / "lib" / "prog" / "lib.cucm").is_file())

    def test_installed_package_is_not_reinstalled(self):
        lib = make_cupk("lib", "1.5.0")
        app = self._app()
        first = cuco.install_package(app, self.root, lookup=self._lookup({"lib": lib}))
        self.assertTrue(first["installed"])
        second = cuco.install_package(app, self.root, lookup=self._lookup({"lib": lib}))
        self.assertFalse(second["installed"])
        self.assertEqual(second["reason"], "already installed")

    def test_dependency_not_reinstalled_for_second_package(self):
        lib = make_cupk("lib", "1.5.0")
        other = make_cupk("other", "1.0.0", "lib >= 1.0.0")
        cuco.install_package(self._app(), self.root, lookup=self._lookup({"lib": lib}))
        summary = cuco.install_package(
            other, self.root, lookup=self._lookup({"lib": lib})
        )
        self.assertEqual(summary["dependencies"], [])

    def test_force_reinstalls(self):
        app = self._app()
        cuco.install_package(app, self.root, lookup=self._lookup({"lib": make_cupk("lib", "1.0.0")}))
        summary = cuco.install_package(
            app,
            self.root,
            lookup=self._lookup({"lib": make_cupk("lib", "1.0.0")}),
            force=True,
        )
        self.assertTrue(summary["installed"])

    def test_remove_refuses_when_dependency_exists(self):
        lib = make_cupk("lib", "1.5.0")
        cuco.install_package(self._app(), self.root, lookup=self._lookup({"lib": lib}))
        with self.assertRaisesRegex(cuco.CucoError, "required by installed package"):
            cuco.remove_package("lib", self.root)
        self.assertTrue(cuco.remove_package("lib", self.root, force=True))
        self.assertTrue(cuco.remove_package("app", self.root))
        self.assertFalse(cuco.remove_package("app", self.root))

    def test_scan_installed_tolerates_platform_line_endings(self):
        manual = self.root / "software" / "application" / "manual"
        manual.mkdir(parents=True)
        (manual / "belonging").write_text("manual\n", encoding="utf-8")
        (manual / "version").write_text("1.0.0\n", encoding="utf-8")
        (manual / "arch").write_text("all\n", encoding="utf-8")
        (manual / "rely").write_text("lib >= 1.0.0\n", encoding="utf-8")
        installed = cuco.scan_installed(self.root)
        self.assertEqual(installed["manual"]["version"], "1.0.0")
        self.assertEqual(installed["manual"]["arch"], "all")
        self.assertEqual(installed["manual"]["rely"], "lib >= 1.0.0")

    def test_scan_installed(self):
        lib = make_cupk("lib", "1.5.0")
        cuco.install_package(self._app(), self.root, lookup=self._lookup({"lib": lib}))
        installed = cuco.scan_installed(self.root)
        self.assertEqual(sorted(installed), ["app", "lib"])
        self.assertEqual(installed["lib"]["version"], "1.5.0")
        self.assertEqual(installed["app"]["dependencies"][0]["name"], "lib")


if __name__ == "__main__":
    unittest.main()
