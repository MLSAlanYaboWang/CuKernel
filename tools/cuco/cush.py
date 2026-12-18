"""CuSh v1 — shell script interpreter (``.cush``).

The interpreter implements the statement set from ``docs/formats/CUSH.md``:
``set``/``unset``/``echo``, ``if exist``, ``if not exist``, ``if equal``,
``if notequal``, ``call`` with an eight-level limit, ``exit``, ``cd``,
variable expansion (``$NAME``, ``${NAME}``, ``$$``), and double-quote
grouping with only ``\\"`` and ``\\\\`` as escapes.

Syntax errors are diagnostics, not exceptions: :func:`run_script` prints
``path:line: message`` to stderr and returns status ``2``, matching the
format specification.
"""

from __future__ import annotations

import getpass
import os
import pathlib
import re
import sys
from dataclasses import dataclass
from typing import Any, Callable

from .errors import CucoError
from .mxautil import host_arch, host_sys

__all__ = [
    "SCRIPT_LIMIT",
    "CALL_DEPTH_LIMIT",
    "run_script",
    "check_script",
]

#: Kernel limit from CUSH.md: 64 KiB per script.
SCRIPT_LIMIT = 64 * 1024

#: Maximum ``call`` nesting depth.
CALL_DEPTH_LIMIT = 8

OS_VERSION = "2026Y12M"
_VARIABLE_RE = re.compile(r"[A-Za-z_][A-Za-z0-9_]*\Z")
_INTRINSICS = {"Set", "Unset", "Echo", "Call", "Exit", "Cd"}


class _Syntax(Exception):
    def __init__(self, line: int, message: str) -> None:
        super().__init__(message)
        self.line = line
        self.message = message


class _ExitScript(Exception):
    def __init__(self, code: int) -> None:
        super().__init__(code)
        self.code = code


@dataclass(frozen=True)
class _Token:
    value: str
    start: int
    end: int


def _diagnose(path: str, line: int, message: str) -> None:
    if line:
        print(f"{path}:{line}: {message}", file=sys.stderr)
    else:
        print(f"{path}: {message}", file=sys.stderr)


def _tokenize(line: str, path: str, lineno: int) -> list[_Token]:
    tokens: list[_Token] = []
    index = 0
    length = len(line)
    while index < length:
        while index < length and line[index] in " \t":
            index += 1
        if index >= length:
            break
        start = index
        value: list[str] = []
        if line[index] == '"':
            index += 1
            closed = False
            while index < length:
                character = line[index]
                if character == '"':
                    index += 1
                    closed = True
                    break
                if character == "\\":
                    if index + 1 < length and line[index + 1] in ('"', "\\"):
                        value.append(line[index + 1])
                        index += 2
                        continue
                    value.append("\\")
                    index += 1
                    continue
                value.append(character)
                index += 1
            if not closed:
                raise _Syntax(lineno, "unterminated double quote")
            if index < length and line[index] not in " \t":
                raise _Syntax(lineno, "text after a closing double quote")
        else:
            while index < length and line[index] not in " \t":
                character = line[index]
                if character == '"':
                    raise _Syntax(lineno, "unexpected double quote inside a token")
                if character == "\\":
                    if index + 1 < length and line[index + 1] in ('"', "\\"):
                        value.append(line[index + 1])
                        index += 2
                        continue
                    value.append("\\")
                    index += 1
                    continue
                value.append(character)
                index += 1
        tokens.append(_Token("".join(value), start, index))
    return tokens


def _expand(text: str, env: dict[str, str], lineno: int = 0) -> str:
    output: list[str] = []
    index = 0
    length = len(text)
    while index < length:
        character = text[index]
        if character != "$":
            output.append(character)
            index += 1
            continue
        if index + 1 >= length:
            output.append("$")
            index += 1
            continue
        following = text[index + 1]
        if following == "$":
            output.append("$")
            index += 2
            continue
        if following == "{":
            closing = text.find("}", index + 2)
            if closing == -1:
                raise _Syntax(lineno, "unterminated ${...} variable reference")
            name = text[index + 2 : closing]
            if not _VARIABLE_RE.fullmatch(name):
                raise _Syntax(lineno, f"invalid variable name {name!r}")
            output.append(str(env.get(name, "")))
            index = closing + 1
            continue
        match = re.match(r"[A-Za-z_][A-Za-z0-9_]*", text[index + 1 :])
        if match is None:
            output.append("$")
            index += 1
            continue
        output.append(str(env.get(match.group(0), "")))
        index += 1 + len(match.group(0))
    return "".join(output)


def _argument_text(tokens: list[_Token], env: dict[str, str], lineno: int) -> str:
    parts: list[str] = []
    for token in tokens:
        value = _expand(token.value, env, lineno)
        if value == "" or any(character in value for character in " \t"):
            escaped = value.replace("\\", "\\\\").replace('"', '\\"')
            parts.append(f'"{escaped}"')
        else:
            parts.append(value)
    return " ".join(parts)


def _populate_builtins(env: dict[str, str]) -> None:
    env.setdefault("CWD", os.getcwd())
    env.setdefault("ARCH", host_arch())
    env.setdefault("SYS", host_sys())
    try:
        user = getpass.getuser()
    except Exception:  # pragma: no cover - unusual host environment
        user = os.environ.get("USERNAME") or os.environ.get("USER") or ""
    env.setdefault("USER", user)
    env.setdefault("OS_VERSION", OS_VERSION)
    for key in ("CWD", "ARCH", "SYS", "USER", "OS_VERSION"):
        if not isinstance(env[key], str):
            raise CucoError(f"environment variable {key!r} must be text")


def _normalise_exit_code(value: str, lineno: int) -> int:
    try:
        code = int(value, 10)
    except ValueError as exc:
        raise _Syntax(lineno, f"exit code {value!r} is not an integer") from exc
    if not 0 <= code <= 255:
        raise _Syntax(lineno, f"exit code {code} is outside 0..255")
    return code


def _call_target(
    tokens: list[_Token],
    env: dict[str, str],
    current_path: str,
    lineno: int,
) -> pathlib.Path:
    if len(tokens) < 2:
        raise _Syntax(lineno, "call requires a script path")
    raw = _expand(tokens[1].value, env, lineno)
    target = pathlib.Path(raw)
    if not target.is_absolute():
        if current_path not in ("", "<string>"):
            base = pathlib.Path(current_path).resolve().parent
        else:
            base = pathlib.Path(env.get("CWD", os.getcwd()))
        target = base / target
    return target


def _run_tokens(
    tokens: list[_Token],
    env: dict[str, str],
    dispatch: Callable[[str, str, dict], int],
    path: str,
    depth: int,
    lineno: int,
) -> int:
    command = _expand(tokens[0].value, env, lineno)
    keyword = command.lower()

    if keyword == "set":
        if len(tokens) < 3:
            raise _Syntax(lineno, "set requires NAME and VALUE")
        name = tokens[1].value
        if not _VARIABLE_RE.fullmatch(name):
            raise _Syntax(lineno, f"invalid variable name {name!r}")
        env[name] = " ".join(_expand(token.value, env, lineno) for token in tokens[2:])
        return 0

    if keyword == "unset":
        if len(tokens) != 2:
            raise _Syntax(lineno, "unset requires exactly one variable name")
        name = tokens[1].value
        if not _VARIABLE_RE.fullmatch(name):
            raise _Syntax(lineno, f"invalid variable name {name!r}")
        env.pop(name, None)
        return 0

    if keyword == "echo":
        text = " ".join(_expand(token.value, env, lineno) for token in tokens[1:])
        print(text)
        return 0

    if keyword == "call":
        target = _call_target(tokens, env, path, lineno)
        if depth + 1 > CALL_DEPTH_LIMIT:
            _diagnose(path, lineno, f"call depth exceeds {CALL_DEPTH_LIMIT}")
            return 2
        if not target.is_file():
            _diagnose(path, lineno, f"call target does not exist: {target}")
            return 2
        try:
            script = target.read_bytes().decode("utf-8")
        except UnicodeDecodeError as exc:
            _diagnose(path, lineno, f"call target is not valid UTF-8: {exc}")
            return 2
        except OSError as exc:
            _diagnose(path, lineno, f"cannot read call target {target}: {exc}")
            return 2
        saved_args = env.get("ARGS")
        env["ARGS"] = _argument_text(tokens[2:], env, lineno)
        try:
            try:
                return _run(script, env, dispatch, str(target), depth + 1)
            except _ExitScript as exc:
                return exc.code
            except _Syntax as exc:
                _diagnose(str(target), exc.line, exc.message)
                return 2
        finally:
            if saved_args is None:
                env.pop("ARGS", None)
            else:
                env["ARGS"] = saved_args

    if keyword == "exit":
        if len(tokens) > 2:
            raise _Syntax(lineno, "exit accepts at most one code")
        code = (
            0
            if len(tokens) == 1
            else _normalise_exit_code(_expand(tokens[1].value, env, lineno), lineno)
        )
        raise _ExitScript(code)

    if keyword == "cd":
        if len(tokens) != 2:
            raise _Syntax(lineno, "cd requires exactly one directory")
        target = pathlib.Path(_expand(tokens[1].value, env, lineno))
        if not target.is_absolute():
            target = pathlib.Path(env.get("CWD", os.getcwd())) / target
        target = target.resolve()
        if not target.is_dir():
            _diagnose(path, lineno, f"cd target is not a directory: {target}")
            return 2
        env["CWD"] = str(target)
        return 0

    argument = _argument_text(tokens[1:], env, lineno)
    try:
        status = dispatch(command, argument, env)
    except CucoError:
        raise
    except Exception as exc:
        raise CucoError(f"dispatch for command {command!r} failed: {exc}") from exc
    if isinstance(status, bool) or not isinstance(status, int):
        raise CucoError(
            f"dispatch for command {command!r} returned "
            f"{type(status).__name__}, expected int"
        )
    return status


def _handle_if(
    tokens: list[_Token],
    env: dict[str, str],
    dispatch: Callable[[str, str, dict], int],
    path: str,
    depth: int,
    lineno: int,
) -> int | None:
    if len(tokens) < 2:
        raise _Syntax(lineno, "if requires a condition")
    kind = tokens[1].value.lower()

    if kind == "not":
        if len(tokens) < 3 or tokens[2].value.lower() != "exist":
            raise _Syntax(lineno, "expected 'if not exist PATH COMMAND'")
        if len(tokens) < 5:
            raise _Syntax(lineno, "if not exist requires PATH and a command")
        operand = _expand(tokens[3].value, env, lineno)
        condition = not _path_exists(operand, env)
        command_tokens = tokens[4:]
    elif kind == "exist":
        if len(tokens) < 4:
            raise _Syntax(lineno, "if exist requires PATH and a command")
        operand = _expand(tokens[2].value, env, lineno)
        condition = _path_exists(operand, env)
        command_tokens = tokens[3:]
    elif kind in ("equal", "notequal"):
        if len(tokens) < 5:
            raise _Syntax(lineno, f"if {kind} requires A, B and a command")
        left = _expand(tokens[2].value, env, lineno)
        right = _expand(tokens[3].value, env, lineno)
        condition = (left == right) if kind == "equal" else (left != right)
        command_tokens = tokens[4:]
    else:
        raise _Syntax(lineno, f"unknown if condition {kind!r}")

    if not condition:
        return None
    if not command_tokens:
        raise _Syntax(lineno, "if condition has no command")
    if command_tokens[0].value.lower() == "if":
        return _handle_if(command_tokens, env, dispatch, path, depth, lineno)
    return _run_tokens(command_tokens, env, dispatch, path, depth, lineno)


def _path_exists(operand: str, env: dict[str, str]) -> bool:
    candidate = pathlib.Path(operand)
    if not candidate.is_absolute():
        candidate = pathlib.Path(env.get("CWD", os.getcwd())) / candidate
    return candidate.exists()


def _run(
    text: str,
    env: dict[str, str],
    dispatch: Callable[[str, str, dict], int],
    path: str,
    depth: int,
) -> int:
    try:
        encoded = text.encode("utf-8")
    except UnicodeEncodeError as exc:
        raise _Syntax(0, f"script is not valid UTF-8: {exc}") from exc
    if len(encoded) > SCRIPT_LIMIT:
        raise _Syntax(
            0, f"script is {len(encoded)} bytes; the limit is {SCRIPT_LIMIT}"
        )
    status = 0
    for lineno, raw in enumerate(text.splitlines(), 1):
        if "\x00" in raw:
            raise _Syntax(lineno, "line contains a NUL byte")
        stripped = raw.strip()
        if stripped == "" or stripped.startswith("#"):
            continue
        tokens = _tokenize(raw, path, lineno)
        if not tokens:
            continue
        if tokens[0].value.lower() == "if":
            result = _handle_if(tokens, env, dispatch, path, depth, lineno)
        else:
            result = _run_tokens(tokens, env, dispatch, path, depth, lineno)
        if result is not None:
            status = result
    return status


def run_script(
    text: str,
    env: dict,
    dispatch: Callable[[str, str, dict], int],
    path: str = "<string>",
) -> int:
    """Execute a CuSh script and return its exit status.

    *env* is the mutable environment; built-ins are added when absent and
    ``set``/``unset``/``cd`` update it.  *dispatch(command, argument, env)* is
    called for every non-intrinsic command and must return an integer status.

    A syntax error prints a diagnostic to stderr and returns ``2``.
    """
    if not isinstance(text, str):
        raise CucoError(f"script text must be text, got {type(text).__name__}")
    if not isinstance(env, dict):
        raise CucoError(f"env must be a dict, got {type(env).__name__}")
    if not callable(dispatch):
        raise CucoError("dispatch must be callable")
    if not isinstance(path, str):
        raise CucoError(f"path must be text, got {type(path).__name__}")
    _populate_builtins(env)
    try:
        return _run(text, env, dispatch, path, 0)
    except _ExitScript as exc:
        return exc.code
    except _Syntax as exc:
        _diagnose(path, exc.line, exc.message)
        return 2


def _check_tokens(
    tokens: list[_Token],
    path: str,
    lineno: int,
    errors: list[str],
    env: dict[str, str],
) -> None:
    if tokens[0].value.lower() == "if":
        if len(tokens) < 2:
            errors.append(f"{path}:{lineno}: if requires a condition")
            return
        kind = tokens[1].value.lower()
        if kind == "not":
            if len(tokens) < 5 or tokens[2].value.lower() != "exist":
                errors.append(f"{path}:{lineno}: expected 'if not exist PATH COMMAND'")
                return
            command = tokens[4:]
        elif kind == "exist":
            if len(tokens) < 4:
                errors.append(f"{path}:{lineno}: if exist requires PATH and a command")
                return
            command = tokens[3:]
        elif kind in ("equal", "notequal"):
            if len(tokens) < 5:
                errors.append(f"{path}:{lineno}: if {kind} requires A, B and a command")
                return
            command = tokens[4:]
        else:
            errors.append(f"{path}:{lineno}: unknown if condition {kind!r}")
            return
        if command:
            _check_tokens(command, path, lineno, errors, env)
        return

    command = tokens[0].value
    keyword = command.lower()
    try:
        if keyword == "set":
            if len(tokens) < 3:
                errors.append(f"{path}:{lineno}: set requires NAME and VALUE")
            elif not _VARIABLE_RE.fullmatch(tokens[1].value):
                errors.append(f"{path}:{lineno}: invalid variable name {tokens[1].value!r}")
        elif keyword == "unset":
            if len(tokens) != 2:
                errors.append(f"{path}:{lineno}: unset requires exactly one variable name")
            elif not _VARIABLE_RE.fullmatch(tokens[1].value):
                errors.append(f"{path}:{lineno}: invalid variable name {tokens[1].value!r}")
        elif keyword == "exit":
            if len(tokens) > 2:
                errors.append(f"{path}:{lineno}: exit accepts at most one code")
            elif len(tokens) == 2:
                _normalise_exit_code(tokens[1].value, lineno)
        elif keyword == "cd":
            if len(tokens) != 2:
                errors.append(f"{path}:{lineno}: cd requires exactly one directory")
        elif keyword == "call":
            if len(tokens) < 2:
                errors.append(f"{path}:{lineno}: call requires a script path")
        for token in tokens:
            _expand(token.value, env, lineno)
    except _Syntax as exc:
        errors.append(f"{path}:{exc.line or lineno}: {exc.message}")


def check_script(text: str, path: str = "<string>") -> list[str]:
    """Return a list of syntax diagnostics without executing the script."""
    if not isinstance(text, str):
        raise CucoError(f"script text must be text, got {type(text).__name__}")
    try:
        encoded = text.encode("utf-8")
    except UnicodeEncodeError as exc:
        return [f"{path}: script is not valid UTF-8: {exc}"]
    if len(encoded) > SCRIPT_LIMIT:
        return [f"{path}: script is {len(encoded)} bytes; the limit is {SCRIPT_LIMIT}"]
    errors: list[str] = []
    env: dict[str, str] = {}
    for lineno, raw in enumerate(text.splitlines(), 1):
        if "\x00" in raw:
            errors.append(f"{path}:{lineno}: line contains a NUL byte")
            continue
        stripped = raw.strip()
        if stripped == "" or stripped.startswith("#"):
            continue
        try:
            tokens = _tokenize(raw, path, lineno)
        except _Syntax as exc:
            errors.append(f"{path}:{exc.line}: {exc.message}")
            continue
        if tokens:
            _check_tokens(tokens, path, lineno, errors, env)
    return errors
