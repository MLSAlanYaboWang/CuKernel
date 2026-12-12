"""One-off check: leave a file on the data disk and confirm it reached the host image."""

import pathlib
import subprocess
import sys
import threading
import time

ROOT = pathlib.Path(__file__).resolve().parent.parent
QEMU = ROOT / "tools" / "vendor" / "QEMU" / "qemu-system-x86_64.exe"
IMAGE = ROOT / "binary" / "BIOS" / "CuKernel.img"
DATA = ROOT / "build" / "data.img"
MARKER = b"persist-marker-12345"
PROMPT = b"cukernel> "

if not QEMU.exists() or not IMAGE.exists():
    sys.exit("missing QEMU or kernel image; build first")

with open(DATA, "wb") as handle:
    handle.truncate(64 * 1024 * 1024)

command = [
    str(QEMU), "-machine", "pc", "-accel", "tcg,thread=single", "-m", "256M",
    "-drive", f"file={IMAGE},format=raw,if=ide",
    "-drive", f"file={DATA},format=raw,if=ide,index=1,cache=writethrough",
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


def send(line: str, timeout: float = 60.0) -> bool:
    with lock:
        start = len(output)
    # The shell polls the 16550 without RX interrupts, so pace input bytes to
    # avoid overrunning the 16-byte FIFO (the smoke harness does the same).
    for byte in line.encode():
        process.stdin.write(bytes([byte]))
        process.stdin.flush()
        time.sleep(0.003)
    return wait_for(PROMPT, start, timeout)


failure = ""
try:
    if not wait_for(PROMPT, 0, 20.0):
        failure = "shell prompt not reached"
    else:
        for line in (
            "format disk1\n",
            f"write /disk1/persist.txt {MARKER.decode()}\n",
            "cat /disk1/persist.txt\n",
        ):
            if not send(line):
                failure = f"no prompt after {line.strip()}"
                break
finally:
    process.terminate()
    try:
        process.wait(timeout=10)
    except subprocess.TimeoutExpired:
        process.kill()
        process.wait(timeout=10)

with lock:
    text = bytes(output).decode("utf-8", errors="replace")
print(text[-1200:])
if failure:
    print(f"FAIL: {failure}")
    sys.exit(1)

raw = DATA.read_bytes()
offset = raw.find(MARKER)
if offset < 0:
    print("FAIL: marker not found in the host disk image")
    sys.exit(1)

entry = raw.find(b"PERSIST TXT")
if entry < 0:
    print("FAIL: short directory entry not found")
    sys.exit(1)
on_disk_size = int.from_bytes(raw[entry + 28 : entry + 32], "little")
first_cluster = (
    int.from_bytes(raw[entry + 20 : entry + 22], "little") << 16
) | int.from_bytes(raw[entry + 26 : entry + 28], "little")

partition_lba = int.from_bytes(raw[446 + 8 : 446 + 12], "little")
boot = raw[partition_lba * 512 : (partition_lba + 1) * 512]
reserved = int.from_bytes(boot[14:16], "little")
fat_count = boot[16]
fat_sectors = int.from_bytes(boot[36:40], "little")
data_lba = partition_lba + reserved + fat_count * fat_sectors
data_sector = offset // 512
expected_cluster = data_sector - data_lba + 2

print(f"PASS: marker at image offset 0x{offset:x} (sector {data_sector})")
print(f"      directory entry size {on_disk_size}, first cluster {first_cluster}")
if (
    on_disk_size != len(MARKER)
    or first_cluster != expected_cluster
    or data_sector - data_lba + 2 != first_cluster
):
    print(
        f"FAIL: entry does not describe the data "
        f"(expected size {len(MARKER)}, cluster {expected_cluster}, "
        f"data_lba {data_lba})"
    )
    sys.exit(1)
print("      directory entry matches the written data")
