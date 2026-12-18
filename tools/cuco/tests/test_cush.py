from __future__ import annotations

import contextlib
import io
import pathlib
import sys
import tempfile
import unittest

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[2]))

import cuco


class CushTests(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.directory = pathlib.Path(self.temporary.name)

    def tearDown(self):
        self.temporary.cleanup()

    def _run(self, script, env=None, dispatch=None, path="<string>"):
        calls: list[tuple[str, str]] = []
        if dispatch is None:
            def dispatch(command, argument, environment):
                calls.append((command, argument))
                return 0
        stdout = io.StringIO()
        stderr = io.StringIO()
        with contextlib.redirect_stdout(stdout), contextlib.redirect_stderr(stderr):
            status = cuco.run_script(script, {} if env is None else env, dispatch, path)
        return status, stdout.getvalue(), stderr.getvalue(), calls

    def test_variables_and_quoting(self):
        status, stdout, stderr, _ = self._run(
            'set NAME "World Wide"\n'
            "echo \"Hello $NAME\"\n"
            "echo ${NAME}\n"
            "echo $$NAME\n"
            "echo $UNKNOWN.\n"
        )
        self.assertEqual(status, 0)
        self.assertEqual(stderr, "")
        self.assertEqual(
            stdout, "Hello World Wide\nWorld Wide\n$NAME\n.\n"
        )

    def test_set_and_unset(self):
        status, stdout, _, _ = self._run(
            "set X alpha\nset Y $X\nunset X\necho $X-$Y\n"
        )
        self.assertEqual(status, 0)
        self.assertEqual(stdout, "-alpha\n")

    def test_builtin_environment(self):
        seen = {}

        def dispatch(command, argument, env):
            seen.update(env)
            return 0

        status, _, _, _ = self._run("probe\n", dispatch=dispatch)
        self.assertEqual(status, 0)
        self.assertEqual(seen["OS_VERSION"], "2026Y12M")
        self.assertIn(seen["ARCH"], ("x86_64", "aarch64"))
        self.assertIn(seen["SYS"], ("cu", "posix", "nt"))
        self.assertIn("CWD", seen)

    def test_if_exist_and_not_exist(self):
        path = self.directory / "present.txt"
        path.write_text("x")
        status, stdout, _, _ = self._run(
            f"if exist {path} echo yes\n"
            f"if not exist {path} echo wrong\n"
            f"if not exist {self.directory / 'missing'} echo no\n"
        )
        self.assertEqual(status, 0)
        self.assertEqual(stdout, "yes\nno\n")

    def test_if_equal_and_notequal(self):
        status, stdout, stderr, _ = self._run(
            "set A one\nset B two\n"
            "if equal $A one echo equal\n"
            "if notequal $A $B echo different\n"
            "if equal $A $B echo wrong\n"
        )
        self.assertEqual(status, 0)
        self.assertEqual(stderr, "")
        self.assertEqual(stdout, "equal\ndifferent\n")

    def test_false_condition_does_not_change_status(self):
        def dispatch(command, argument, env):
            return 5

        status, stdout, _, _ = self._run(
            "probe\nif equal a b echo skipped\n", dispatch=dispatch
        )
        self.assertEqual(status, 5)
        self.assertEqual(stdout, "")

    def test_dispatch_arguments(self):
        status, _, _, calls = self._run('prog "a b" c\nprog $UNKNOWN tail\n')
        self.assertEqual(status, 0)
        self.assertEqual(
            calls,
            [
                ("prog", '"a b" c'),
                ("prog", '"" tail'),
            ],
        )

    def test_last_command_status(self):
        def dispatch(command, argument, env):
            return {"ok": 0, "fail": 3}[command]

        status, _, _, _ = self._run("fail\nok\n", dispatch=dispatch)
        self.assertEqual(status, 0)
        status, _, _, _ = self._run("ok\nfail\n", dispatch=dispatch)
        self.assertEqual(status, 3)

    def test_exit_status(self):
        status, stdout, _, _ = self._run("echo before\nexit 7\necho after\n")
        self.assertEqual(status, 7)
        self.assertEqual(stdout, "before\n")

    def test_exit_default_and_bad_code(self):
        status, _, _, _ = self._run("exit\n")
        self.assertEqual(status, 0)
        status, _, stderr, _ = self._run("exit nope\n")
        self.assertEqual(status, 2)
        self.assertIn("not an integer", stderr)

    def test_comments_and_blank_lines(self):
        status, stdout, _, _ = self._run(
            "# comment\n\n   # indented comment\necho done\n"
        )
        self.assertEqual(status, 0)
        self.assertEqual(stdout, "done\n")

    def test_call_with_relative_path_and_args(self):
        child = self.directory / "child.cush"
        child.write_text("echo child $ARGS\nprog nested value\n", encoding="utf-8")
        parent = self.directory / "parent.cush"
        parent.write_text(
            'call child.cush one "two three"\nprog parent\n', encoding="utf-8"
        )
        status, stdout, stderr, calls = self._run(
            parent.read_text(encoding="utf-8"), path=str(parent)
        )
        self.assertEqual(status, 0)
        self.assertEqual(stderr, "")
        self.assertEqual(stdout, 'child one "two three"\n')
        self.assertEqual(calls, [("prog", "nested value"), ("prog", "parent")])

    def test_call_missing_target(self):
        parent = self.directory / "parent.cush"
        status, _, stderr, _ = self._run(
            "call missing.cush\n", path=str(parent)
        )
        self.assertEqual(status, 2)
        self.assertIn("does not exist", stderr)

    def test_call_depth_limit(self):
        for index in range(10):
            path = self.directory / f"s{index}.cush"
            body = f"call s{index + 1}.cush\n" if index < 9 else ""
            path.write_text(body, encoding="utf-8")
        root = self.directory / "s0.cush"
        status, _, stderr, _ = self._run(
            root.read_text(encoding="utf-8"), path=str(root)
        )
        self.assertEqual(status, 2)
        self.assertIn("call depth exceeds 8", stderr)

    def test_syntax_errors_return_two(self):
        cases = [
            'echo "unterminated\n',
            "set\n",
            "unset\n",
            "unset 1bad\n",
            "if equal a\n",
            "if unknown a b echo x\n",
            "if notexist x echo y\n",
            "if exist x\n",
            "exit 300\n",
            "echo trailing\"quote\n",
        ]
        for script in cases:
            with self.subTest(script=script):
                status, _, stderr, _ = self._run(script)
                self.assertEqual(status, 2)
                self.assertNotEqual(stderr, "")

    def test_script_size_limit(self):
        status, _, stderr, _ = self._run("#" + "x" * (64 * 1024))
        self.assertEqual(status, 2)
        self.assertIn("limit is 65536", stderr)

    def test_dispatch_must_return_int(self):
        with self.assertRaisesRegex(cuco.CucoError, "expected int"):
            self._run("prog\n", dispatch=lambda command, argument, env: "0")

    def test_check_script(self):
        self.assertEqual(cuco.check_script("echo ok\nset X 1\n"), [])
        errors = cuco.check_script("echo \"unterminated\nif equal a\n")
        self.assertEqual(len(errors), 2)
        self.assertTrue(all(":1" in error or ":2" in error for error in errors))

    def test_cd_updates_environment(self):
        target = self.directory / "sub"
        target.mkdir()
        seen: list[pathlib.Path] = []

        def dispatch(command, argument, env):
            seen.append(pathlib.Path(env["CWD"]))
            return 0

        status, _, stderr, _ = self._run(f"cd {target}\nprobe\n", dispatch=dispatch)
        self.assertEqual(status, 0)
        self.assertEqual(stderr, "")
        self.assertEqual(seen, [target.resolve()])

        # A relative cd is resolved against CWD.
        status, _, stderr, _ = self._run(
            "cd sub\nprobe\n",
            env={"CWD": str(self.directory)},
            dispatch=dispatch,
        )
        self.assertEqual(status, 0)
        self.assertEqual(stderr, "")
        self.assertEqual(seen[-1], target.resolve())

        status, _, stderr, _ = self._run(f"cd {self.directory / 'missing'}\n")
        self.assertEqual(status, 2)
        self.assertIn("not a directory", stderr)


if __name__ == "__main__":
    unittest.main()
