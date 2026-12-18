#!/usr/bin/env python3
"""Boot the PIE + CuDL fixture and check argv, imports, and exit status.

This is the runtime half of the dynamic-loader test.  It builds the fixture
with ``build.cmd`` when needed, creates a FAT32 data image containing
``app.cuex`` and ``libtest.cudl``, boots the BIOS kernel image, and expects:

    dynamic: argc=3 argv[0]=/disk1/app.cuex argv[1]=alpha argv[2]=beta
    dynamic: lib value=47
    run: program exited with code 47

Run from anywhere::

    python tests/dynamic/run_test.py

Environment overrides: ``QEMU``, ``CUKERNEL`` (kernel image path).
"""

from __future__ import annotations

import os
import re
import shutil
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parent.parent
BUILD = HERE / "build"
APP = BUILD / "app.cuex"
LIB = BUILD / "libtest.cudl"
KERNEL = Path(os.environ.get("CUKERNEL", REPO / "dist" / "BIOS" /
                             "CuKernel.img"))


def find_qemu() -> Path:
    override = os.environ.get("QEMU")
    if override:
        return Path(override)
    for candidate in (
        REPO / "tools" / "vendor" / "QEMU" / "qemu-system-x86_64.exe",
        Path("qemu-system-x86_64"),
    ):
        if candidate.is_file():
            return candidate
    found = shutil.which("qemu-system-x86_64")
    if found:
        return Path(found)
    raise SystemExit("QEMU not found; set QEMU or install qemu-system-x86_64")


def build_fixture() -> None:
    if APP.is_file() and LIB.is_file():
        return
    build_cmd = HERE / "build.cmd"
    if not build_cmd.is_file():
        raise SystemExit("missing build.cmd; cannot build fixture")
    print("[dynamic] building fixture")
    subprocess.run(["cmd", "/c", str(build_cmd)], check=True)


def make_image(path: Path) -> None:
    tool = REPO / "tools" / "images" / "fat32_put.py"
    subprocess.run([
        sys.executable, str(tool), "--format", "--size-mib", "64",
        str(path), str(APP), str(LIB),
    ], check=True, stdout=subprocess.DEVNULL)


def main() -> int:
    build_fixture()
    if not KERNEL.is_file():
        raise SystemExit(f"kernel image not found: {KERNEL}")
    qemu = find_qemu()
    with tempfile.TemporaryDirectory(prefix="cudyn-test-") as temporary:
        image = Path(temporary) / "data.img"
        make_image(image)
        command = [
            str(qemu), "-machine", "pc", "-m", "256M",
            "-drive", f"file={KERNEL},format=raw,if=ide",
            "-drive", f"file={image},format=raw,if=ide,index=1",
            "-display", "none", "-serial", "stdio", "-monitor", "none",
            "-no-reboot",
        ]
        process = subprocess.Popen(
            command, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT)
        assert process.stdin is not None and process.stdout is not None
        output = bytearray()

        def reader() -> None:
            while True:
                chunk = process.stdout.read(1)
                if not chunk:
                    break
                output.extend(chunk)

        thread = threading.Thread(target=reader, daemon=True)
        thread.start()

        deadline = time.time() + 90
        while time.time() < deadline and process.poll() is None:
            if b"AutoStartup" in output:
                break
            time.sleep(0.1)
        time.sleep(3)

        try:
            for byte in b"Run /disk1/app.cuex alpha beta\n":
                process.stdin.write(bytes([byte]))
                process.stdin.flush()
                time.sleep(0.015)
            deadline = time.time() + 20
            while time.time() < deadline:
                text = output.decode("utf-8", "replace")
                if "program exited with code 47" in text:
                    break
                time.sleep(0.1)
        finally:
            process.terminate()
            try:
                process.wait(timeout=5)
            except subprocess.TimeoutExpired:
                process.kill()
            thread.join(timeout=2)

        text = re.sub(r"\x1b\[[0-9;]*[A-Za-z]", "",
                      output.decode("utf-8", "replace"))
        checks = [
            "dynamic: argc=3",
            "argv[0]=/disk1/app.cuex",
            "argv[1]=alpha",
            "argv[2]=beta",
            "dynamic: lib value=47",
            "run: program exited with code 47",
        ]
        missing = [item for item in checks if item not in text]
        if missing:
            print("[dynamic] FAIL; missing output:")
            for item in missing:
                print(f"  - {item}")
            print(text[-2000:])
            return 1
        print("[dynamic] PASS: argc/argv, CuDL dependency, import binding")
        return 0


if __name__ == "__main__":
    raise SystemExit(main())
