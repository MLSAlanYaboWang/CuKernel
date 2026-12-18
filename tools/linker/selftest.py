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
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

TOOL_DIR = Path(__file__).resolve().parent
REPO_ROOT = TOOL_DIR.parent.parent
CULINKER = TOOL_DIR / "culinker.py"
MXA_DIR = REPO_ROOT / "tools" / "mxa"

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

DYN_LIB_C = """\
int lib_value(void)
{
    return 42;
}
int lib_add(int left, int right)
{
    return left + right;
}
"""

DYN_APP_C = """\
extern int lib_value(void);
extern int lib_add(int left, int right);
void _start(void)
{
    volatile int result = lib_value() + lib_add(2, 3);
    (void)result;
    for (;;) {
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

        print("[selftest] linking dynamic CuDL and importing CuEx")
        lib_c = work / "lib.c"
        lib_o = work / "lib.o"
        app_c = work / "app.c"
        app_o = work / "app.o"
        lib_c.write_text(DYN_LIB_C, encoding="utf-8")
        app_c.write_text(DYN_APP_C, encoding="utf-8")
        for source, output in ((lib_c, lib_o), (app_c, app_o)):
            run([
                str(clang), "--target=x86_64-unknown-none-elf",
                "-ffreestanding", "-fno-pic", "-fno-pie",
                "-fno-stack-protector", "-fno-builtin", "-O2", "-c",
                str(source), "-o", str(output),
            ])
        cuex_lib = work / "libtest.cudl"
        cuex_app = work / "app.cuex"
        run([python, str(CULINKER), str(lib_o), "-o", str(cuex_lib),
             "--dynamic", "--soname", "libtest.cudl", "--quiet"])
        run([python, str(CULINKER), str(app_o), "-o", str(cuex_app),
             "--pie", "--needed", "libtest.cudl", "--quiet"])

        with MxaReader(cuex_lib) as archive:
            archive.verify()
            magic = archive.read_member("root/magic", verify=False)
            assert magic[:8] == b"CUDL\x00\x00\x00\x00", magic[:8]
        with MxaReader(cuex_app) as archive:
            archive.verify()
            manifest = archive.read_member("root/manifest", verify=False)
            strings = archive.read_member("root/strings", verify=False)
            values = struct.unpack_from("<IHH" + "I" * 17 + "4xQII",
                                        manifest, 0)
            dep_count, dep_table = values[16], values[17]
            assert dep_count == 1, dep_count
            name_offset = struct.unpack_from("<I", manifest,
                                             dep_table)[0]
            name = strings[name_offset:strings.index(b"\x00", name_offset)]
            assert name == b"libtest.cudl", name
            assert values[12] == 2, values[12]  # import_count
            assert values[10] > 0, values[10]   # reloc_count

        kernel_dir = REPO_ROOT / "build" / "obj-amd64"
        if not kernel_dir.is_dir():
            kernel_dir = REPO_ROOT / "build" / "obj"
        kernel_objects = sorted(kernel_dir.glob("*.o")) if kernel_dir.is_dir() else []
        if kernel_objects:
            print(f"[selftest] linking {kernel_dir.name} at the kernel base")
            kernel_cuex = work / "CuKernel.cuex"
            run([
                python,
                str(CULINKER),
                str(kernel_dir),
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
