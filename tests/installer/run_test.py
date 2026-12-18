#!/usr/bin/env python3
"""Runtime test for CuInstaller loaded by name.

Expected flow:

    loadModule CuInstaller
    ... lists disks, asks for a target ...
    2
    ... asks for confirmation ...
    YES
    Install complete. Remove the installer media and reboot.

The source volume carries ``CuInstaller.cukm`` plus a small file; the target
is a blank 64 MiB disk.  After the install the test lists the target volume.

Run from anywhere:

    python tests/installer/run_test.py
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
INSTALLER = REPO / "dist" / "installer" / "CuInstaller.cukm"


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
    if not KERNEL.is_file() or not INSTALLER.is_file():
        raise SystemExit("build the kernel and CuInstaller first")
    qemu = find_qemu()
    with tempfile.TemporaryDirectory(prefix="cuinstaller-test-") as temporary:
        work = Path(temporary)
        source = work / "source.img"
        target = work / "target.img"
        note = work / "readme.txt"
        note.write_text("CuInstaller source media\n", encoding="utf-8")
        subprocess.run([
            sys.executable, str(REPO / "tools" / "images" / "fat32_put.py"),
            "--format", "--size-mib", "64", str(source), str(INSTALLER),
            str(note),
        ], check=True, stdout=subprocess.DEVNULL)
        target.write_bytes(b"")
        with target.open("wb") as handle:
            handle.truncate(64 * 1024 * 1024)

        command = [
            str(qemu), "-machine", "pc", "-m", "256M",
            "-drive", f"file={KERNEL},format=raw,if=ide",
            "-drive", f"file={source},format=raw,if=ide,index=1",
            "-drive", f"file={target},format=raw,if=ide,index=2",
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

        def wait_for(text: str, timeout: float) -> bool:
            deadline = time.time() + timeout
            while time.time() < deadline:
                if text.encode() in output:
                    return True
                if process.poll() is not None:
                    return False
                time.sleep(0.1)
            return False

        def send(line: str) -> None:
            assert process.stdin is not None
            for byte in (line + "\n").encode():
                process.stdin.write(bytes([byte]))
                process.stdin.flush()
                time.sleep(0.035)

        try:
            if not wait_for("CuShell ready", 90):
                print("[installer] FAIL: shell did not start")
                return 1
            time.sleep(10)
            send("LoadModule CuInstaller")
            if not wait_for("Target disk index", 25):
                print("[installer] FAIL: installer did not take over")
                return 1
            send("2")
            if not wait_for("Type YES", 25):
                print("[installer] FAIL: confirmation prompt missing")
                return 1
            send("YES")
            if not wait_for("Install complete", 60):
                print("[installer] FAIL: install did not complete")
                return 1
            send("ListFiles /disk2")
            time.sleep(3)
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
            "CuInstaller 1.2.0",
            "Formatting target...",
            "Copying /disk1 -> target...",
            "Install complete. Remove the installer media and reboot.",
            "CuInstaller.cukm",
        ]
        missing = [item for item in checks if item not in text]
        if missing:
            print("[installer] FAIL; missing output:")
            for item in missing:
                print(f"  - {item}")
            print(text[-2500:])
            return 1
        print("[installer] PASS: loadModule by name, takeover, CuFS install")
        return 0


if __name__ == "__main__":
    raise SystemExit(main())
