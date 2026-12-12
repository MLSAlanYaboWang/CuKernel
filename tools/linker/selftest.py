#!/usr/bin/env python3
"""End-to-end smoke test for CuLinker.

The test builds two tiny objects (one C, one NASM), links them with CuLinker,
and reopens the result with the MXA reader.  If build/obj exists it also links
the current kernel objects at the kernel base.

Run from anywhere:

    python DevTools/CuLinker/selftest.py
"""

from __future__ import annotations

import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

TOOL_DIR = Path(__file__).resolve().parent
REPO_ROOT = TOOL_DIR.parent.parent
CULINKER = TOOL_DIR / "culinker.py"
MXA_DIR = REPO_ROOT / "other" / "MXA"

HELLO_C = """\
static volatile unsigned long counter;
const char message[] = "CuLinker";
void _start(void)
{
    counter = (unsigned long)message;
    for (;;) {
        counter++;
    }
}
"""

PIE_ASM = """\
BITS 64
section .text
global _start
_start:
    lea rax, [rel message]
    mov [rel counter], rax
    jmp _start
section .rodata
message: db "CuLinker", 0
section .data
counter: dq 0
pointer: dq message
"""


def find_tool(env_name: str, candidates: list[Path], name: str) -> Path:
    override = os.environ.get(env_name)
    if override:
        path = Path(override)
        if path.is_file():
            return path
        raise SystemExit(f"{env_name} points at a missing file: {path}")
    for candidate in candidates:
        if candidate.is_file():
            return candidate
    found = shutil.which(name)
    if found:
        return Path(found)
    raise SystemExit(f"required tool not found: {name} (set {env_name})")


def run(command: list[str]) -> None:
    print("  " + " ".join(command))
    subprocess.run(command, check=True)


def main() -> int:
    clang = find_tool(
        "CXX", [Path(r"F:\LLVM\bin\clang.exe")], "clang"
    )
    nasm = find_tool(
        "NASM",
        [REPO_ROOT / "tools" / "vendor" / "NASM" / "nasm.exe"],
        "nasm",
    )

    python = sys.executable
    with tempfile.TemporaryDirectory(prefix="culinker-selftest-") as temporary:
        work = Path(temporary)
        hello_c = work / "hello.c"
        hello_o = work / "hello.o"
        pie_asm = work / "pie.asm"
        pie_o = work / "pie.o"
        hello_c.write_text(HELLO_C, encoding="utf-8")
        pie_asm.write_text(PIE_ASM, encoding="utf-8")

        print("[selftest] building user-mode objects")
        run([
            str(clang),
            "--target=x86_64-unknown-none-elf",
            "-ffreestanding",
            "-fno-pic",
            "-fno-pie",
            "-fno-stack-protector",
            "-fno-builtin",
            "-O2",
            "-c",
            str(hello_c),
            "-o",
            str(hello_o),
        ])
        run([str(nasm), "-f", "elf64", str(pie_asm), "-o", str(pie_o)])

        hello_cuex = work / "hello.cuex"
        pie_cuex = work / "pie.cuex"
        tree = work / "hello.tree"

        print("[selftest] linking non-PIE CuEx")
        run([
            python,
            str(CULINKER),
            str(hello_o),
            "-o",
            str(hello_cuex),
            "--keep-tree",
            str(tree),
            "--quiet",
        ])
        if not (tree / "root" / "magic").is_file():
            raise SystemExit("missing root/magic in --keep-tree output")
        if not (tree / "seg" / "0").is_file():
            raise SystemExit("missing seg/0 in --keep-tree output")

        print("[selftest] linking PIE CuEx")
        run([
            python,
            str(CULINKER),
            str(pie_o),
            "-o",
            str(pie_cuex),
            "--pie",
            "--quiet",
        ])

        print("[selftest] verifying archives with mxa")
        sys.path.insert(0, str(MXA_DIR))
        from mxa import MxaReader

        for path in (hello_cuex, pie_cuex):
            with MxaReader(path) as archive:
                archive.verify()

        kernel_objects = sorted((REPO_ROOT / "build" / "obj").glob("*.o"))
        if kernel_objects:
            print("[selftest] linking build/obj at the kernel base")
            kernel_cuex = work / "CuKernel.cuex"
            run([
                python,
                str(CULINKER),
                str(REPO_ROOT / "build" / "obj"),
                "--entry",
                "kernel_entry",
                "--image-base",
                "0xFFFFFFFF80000000",
                "--allow-kernel-addresses",
                "-o",
                str(kernel_cuex),
                "--quiet",
            ])
            with MxaReader(kernel_cuex) as archive:
                archive.verify()
        else:
            print("[selftest] build/obj not present; skipping kernel-object link")

    print("[selftest] PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
