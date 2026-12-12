"""Format and self-test a large (default 8 GiB) data disk over AHCI.

This reproduces the VMware configuration: the kernel boots from a CD/ISO-like
image and the only non-boot disk is a multi-gigabyte SATA disk. It checks that
the formatter picks a cluster size whose FAT fits the kernel heap and that
writes survive an unmount/remount cycle.
"""

import argparse
import pathlib
import subprocess
import sys
import threading
import time

ROOT = pathlib.Path(__file__).resolve().parent.parent
QEMU = ROOT / "tools" / "vendor" / "QEMU" / "qemu-system-x86_64.exe"
IMAGE = ROOT / "binary" / "BIOS" / "CuKernel.img"
DATA = ROOT / "build" / "data-large.img"
PROMPT = b"cukernel> "

parser = argparse.ArgumentParser()
parser.add_argument("--size-mib", type=int, default=8192)
args = parser.parse_args()

if not QEMU.exists() or not IMAGE.exists():
    sys.exit("missing QEMU or kernel image; build first")

with open(DATA, "wb") as handle:
    handle.truncate(args.size_mib * 1024 * 1024)

command = [
    str(QEMU), "-machine", "q35", "-accel", "tcg,thread=single", "-m", "512M",
    "-drive", f"file={IMAGE},format=raw,if=ide",
    "-drive", f"file={DATA},format=raw,if=ide,index=1",
    "-boot", "order=c", "-net", "none",
    "-serial", "stdio", "-monitor", "none", "-display", "none", "-no-reboot",
]
process = subprocess.Popen(
    command, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
    stderr=subprocess.STDOUT,
)
assert process.stdin is not None and process.stdout is not None
output = bytearray()
lock = threading.Lock()


def reader() -> None:
    while True:
        chunk = process.stdout.read(1)
        if not chunk:
            return
        with lock:
            output.extend(chunk)


threading.Thread(target=reader, daemon=True).start()


def wait_for(marker: bytes, start: int, timeout: float) -> bool:
    deadline = time.time() + timeout
    while time.time() < deadline:
        with lock:
            if bytes(output[start:]).find(marker) >= 0:
                return True
        if process.poll() is not None:
            with lock:
                return bytes(output[start:]).find(marker) >= 0
        time.sleep(0.01)
    return False


def send(line: str, timeout: float = 240.0) -> bool:
    with lock:
        start = len(output)
    for byte in line.encode():
        process.stdin.write(bytes([byte]))
        process.stdin.flush()
        time.sleep(0.003)
    return wait_for(PROMPT, start, timeout)


failure = ""
try:
    if not wait_for(PROMPT, 0, 30.0):
        failure = "shell prompt not reached"
    else:
        for line in (
            "disks\n",
            "format disk1\n",
            "ListDirectories /disk1\n",
            "ListFiles /disk1\n",
            "disktest\n",
            "ListDirectories /disk1\n",
            "ListFiles /disk1\n",
        ):
            if not send(line):
                failure = f"no prompt after {line.strip()}"
                break
finally:
    process.terminate()
    try:
        process.wait(timeout=15)
    except subprocess.TimeoutExpired:
        process.kill()
        process.wait(timeout=15)

with lock:
    text = bytes(output).decode("utf-8", errors="replace")
print(text[-2500:])

required = [
    f"{args.size_mib} MiB",
    "formatted and mounted /disk1",
    "disk self-test: remount read-back verified",
    "disk self-test: truncate verified",
    "disk self-test: extend verified",
    "disk self-test: PASS",
]
missing = [item for item in required if item not in text]
if failure or missing:
    print(f"FAIL: {failure or 'missing: ' + ', '.join(missing)}")
    sys.exit(1)
print(f"PASS: {args.size_mib} MiB disk formatted, written, remounted, and verified")
