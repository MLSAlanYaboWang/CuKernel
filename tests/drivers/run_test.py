#!/usr/bin/env python3
"""Runtime test for the CuDv registry and load/unload shell commands.

Builds a minimal ``demo.cudv``, boots the BIOS kernel with it on the data
disk, and checks:

    drivers                 -> demo ... (package listed)
    loadDriver demo         -> driver loaded: demo
    drivers                 -> ... [loaded]
    unloadDriver demo       -> driver unloaded: demo
    unloadModule no.such    -> cannot unload module: no.such

Run from anywhere:

    python tests/drivers/run_test.py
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
KERNEL = Path(os.environ.get("CUKERNEL", REPO / "dist" / "BIOS" /
                             "CuKernel.img"))
sys.path.insert(0, str(REPO / "tools"))

from cuco.cudv import build_cudv  # noqa: E402


def find_qemu() -> Path:
    override = os.environ.get("QEMU")
    if override:
        return Path(override)
    candidate = REPO / "tools" / "vendor" / "QEMU" / "qemu-system-x86_64.exe"
    if candidate.is_file():
        return candidate
    found = shutil.which("qemu-system-x86_64")
    if found:
        return Path(found)
    raise SystemExit("QEMU not found; set QEMU or install qemu-system-x86_64")


def main() -> int:
    if not KERNEL.is_file():
        raise SystemExit(f"kernel image not found: {KERNEL}; run build.py")
    qemu = find_qemu()
    with tempfile.TemporaryDirectory(prefix="cudriver-test-") as temporary:
        work = Path(temporary)
        package = work / "demo.cudv"
        package.write_bytes(build_cudv(
            "demo", "Demo CuDv package",
            {"x86_64": b"x86-driver", "aarch64": b"arm-driver"},
            driver={"version": "0.1"}))
        image = work / "data.img"
        subprocess.run([
            sys.executable, str(REPO / "tools" / "images" / "fat32_put.py"),
            "--format", "--size-mib", "64", str(image), str(package),
            "--name", "demo.cudv",
        ], check=True, stdout=subprocess.DEVNULL)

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

        commands = [
            "drivers",
            "loadDriver demo",
            "drivers",
            "unloadDriver demo",
            "unloadModule no.such",
        ]
        try:
            for line in commands:
                for byte in (line + "\n").encode():
                    process.stdin.write(bytes([byte]))
                    process.stdin.flush()
                    time.sleep(0.015)
                time.sleep(1.2)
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
            "CuDv driver packages: 1",
            "demo 0.1",
            "driver loaded: demo",
            "[loaded]",
            "driver unloaded: demo",
            "cannot unload module: no.such",
        ]
        missing = [item for item in checks if item not in text]
        if missing:
            print("[drivers] FAIL; missing output:")
            for item in missing:
                print(f"  - {item}")
            print(text[-2000:])
            return 1
        print("[drivers] PASS: CuDv scan, LoadDriver, UnloadDriver, module errors")
        return 0


if __name__ == "__main__":
    raise SystemExit(main())
