#!/usr/bin/env python3
"""Create or update a CuKernel FAT32 data image from the host.

CuKernel mounts the first non-boot disk at ``/disk1``.  This tool creates a
FAT32 image with the same MBR/FAT layout as ``fat32::format``, then injects
host files into the root directory (or an existing subdirectory).  The kernel
can then read them with ``ls`` / ``cat`` and, once a loader exists, ``run``
them.

Examples:

    # Fresh 64 MiB image with one file in /disk1
    python DevTools/fat32_put.py --format build/data.img CuExTest/Cpp/build/main.cuex

    # Add a file to an image the kernel already formatted
    python DevTools/fat32_put.py build/data.img CuExTest/Cpp/build/main.cuex

    # Put a library into an existing /disk1/lib directory
    python DevTools/fat32_put.py build/data.img libfoo.cudl --path /lib

The tool refuses to overwrite an existing name.  Remove it in the kernel with
``rmfile /disk1/NAME`` first, or inject under a different name.
"""

from __future__ import annotations

import argparse
import os
import struct
import sys
import tempfile
from dataclasses import dataclass
from pathlib import Path

SECTOR = 512
FAT_EOC = 0x0FFFFFFF
FAT_BAD = 0x0FFFFFF7
FAT_FREE = 0
RESERVED_SECTORS = 32
FAT_COUNT = 2
PARTITION_START_LBA = 2048
PARTITION_TYPE = 0x0C
MAX_CLUSTER_BYTES = 32768
MAX_LFN_ENTRIES = 20
LFN_CHARS = 13
ATTR_VOLUME_ID = 0x08
ATTR_DIRECTORY = 0x10
ATTR_ARCHIVE = 0x20
ATTR_LFN = 0x0F


class FatError(Exception):
    pass


def u16(data: bytes | bytearray, offset: int) -> int:
    return struct.unpack_from("<H", data, offset)[0]


def u32(data: bytes | bytearray, offset: int) -> int:
    return struct.unpack_from("<I", data, offset)[0]


def put_u32(data: bytearray, offset: int, value: int) -> None:
    struct.pack_into("<I", data, offset, value & 0xFFFFFFFF)


def align_up(value: int, alignment: int) -> int:
    return (value + alignment - 1) & ~(alignment - 1)


def valid_fat32_boot(boot: bytes | bytearray) -> bool:
    if len(boot) < SECTOR:
        return False
    jump_ok = (boot[0] == 0xEB and boot[2] == 0x90) or boot[0] == 0xE9
    media_ok = (boot[21] & 0xF0) == 0xF0
    return (
        jump_ok
        and u16(boot, 11) == SECTOR
        and boot[16] != 0
        and u16(boot, 17) == 0
        and media_ok
        and u32(boot, 36) != 0
        and boot[82:87] == b"FAT32"
    )


# ---------------------------------------------------------------------------
# Formatting
# ---------------------------------------------------------------------------


def choose_geometry(partition_sectors: int) -> tuple[int, int]:
    """Return (sectors_per_cluster, fat_sectors), matching fat32::format."""
    sectors_per_cluster = 1
    while sectors_per_cluster <= 64:
        fat_size = 1
        for _ in range(32):
            if partition_sectors <= RESERVED_SECTORS + FAT_COUNT * fat_size:
                fat_size = 0
                break
            data_sectors = (
                partition_sectors - RESERVED_SECTORS - FAT_COUNT * fat_size
            )
            clusters = data_sectors // sectors_per_cluster
            needed = (clusters * 4 + 2 * 4 + SECTOR - 1) // SECTOR
            if needed <= fat_size:
                return sectors_per_cluster, fat_size
            fat_size = needed
        sectors_per_cluster *= 2
    raise FatError("volume is too small or too large for FAT32")


def format_fat32(size_bytes: int) -> bytearray:
    if size_bytes % SECTOR != 0:
        raise FatError("image size must be a multiple of 512 bytes")
    total_sectors = size_bytes // SECTOR
    if total_sectors <= PARTITION_START_LBA + 4:
        raise FatError("image is too small")
    partition_sectors = total_sectors - PARTITION_START_LBA
    if partition_sectors < 65525:
        raise FatError("image is too small for FAT32 (needs at least ~33 MiB)")

    sectors_per_cluster, fat_size = choose_geometry(partition_sectors)
    if fat_size * SECTOR > 8 * 1024 * 1024:
        raise FatError("FAT table exceeds the CuKernel 8 MiB heap budget")
    cluster_count = (
        partition_sectors - RESERVED_SECTORS - FAT_COUNT * fat_size
    ) // sectors_per_cluster
    if cluster_count < 65525:
        raise FatError("too few FAT32 clusters")

    raw = bytearray(size_bytes)

    # MBR partition entry 0.
    entry = 446
    raw[entry + 0] = 0x00
    raw[entry + 4] = PARTITION_TYPE
    struct.pack_into("<I", raw, entry + 8, PARTITION_START_LBA)
    struct.pack_into("<I", raw, entry + 12, partition_sectors)
    raw[510:512] = b"\x55\xAA"

    boot = bytearray(SECTOR)
    boot[0:3] = b"\xEB\x3C\x90"
    boot[3:11] = b"CUKERNEL"
    struct.pack_into("<H", boot, 11, SECTOR)
    boot[13] = sectors_per_cluster
    struct.pack_into("<H", boot, 14, RESERVED_SECTORS)
    boot[16] = FAT_COUNT
    struct.pack_into("<H", boot, 17, 0)
    struct.pack_into("<H", boot, 19, 0)
    boot[21] = 0xF8
    struct.pack_into("<H", boot, 22, 0)
    struct.pack_into("<H", boot, 24, 0)
    struct.pack_into("<H", boot, 26, 0)
    struct.pack_into("<I", boot, 28, 0)
    struct.pack_into("<I", boot, 32, partition_sectors)
    struct.pack_into("<I", boot, 36, fat_size)
    struct.pack_into("<H", boot, 40, 0)
    struct.pack_into("<H", boot, 42, 0)
    struct.pack_into("<I", boot, 44, 2)  # root directory cluster
    struct.pack_into("<H", boot, 48, 1)  # FSInfo sector
    struct.pack_into("<H", boot, 50, 6)  # backup boot sector
    boot[64] = 0x80
    boot[66] = 0x29
    boot[67:71] = b"1KUC"
    boot[71:82] = b"CUKERNEL   "
    boot[82:90] = b"FAT32   "
    boot[510:512] = b"\x55\xAA"

    boot_lba = PARTITION_START_LBA
    raw[boot_lba * SECTOR:(boot_lba + 1) * SECTOR] = boot
    raw[(boot_lba + 6) * SECTOR:(boot_lba + 7) * SECTOR] = boot

    fsinfo = bytearray(SECTOR)
    fsinfo[0:4] = b"RRaA"
    fsinfo[484:488] = b"rrAa"
    put_u32(fsinfo, 488, cluster_count - 1)  # root cluster is allocated
    put_u32(fsinfo, 492, 3)
    fsinfo[510:512] = b"\x55\xAA"
    raw[(boot_lba + 1) * SECTOR:(boot_lba + 2) * SECTOR] = fsinfo
    raw[(boot_lba + 7) * SECTOR:(boot_lba + 8) * SECTOR] = fsinfo

    fat = bytearray(fat_size * SECTOR)
    put_u32(fat, 0, 0x0FFFFFF8)
    put_u32(fat, 4, FAT_EOC)
    put_u32(fat, 8, FAT_EOC)
    for copy in range(FAT_COUNT):
        offset = (boot_lba + RESERVED_SECTORS + copy * fat_size) * SECTOR
        raw[offset:offset + len(fat)] = fat

    # The data region (including root cluster 2) is already zero-filled.
    return raw


# ---------------------------------------------------------------------------
# Existing volume
# ---------------------------------------------------------------------------


@dataclass
class DirEntry:
    ordinal: int
    short_name: bytes
    long_name: str | None
    attr: int
    first_cluster: int
    size: int


class Volume:
    def __init__(self, raw: bytearray) -> None:
        self.raw = raw
        if len(raw) < SECTOR:
            raise FatError("image is too small")

        partition_lba = 0
        if raw[510:512] == b"\x55\xAA":
            found = None
            for index in range(4):
                entry = 446 + index * 16
                if raw[entry + 4] in (0x0B, 0x0C):
                    found = u32(raw, entry + 8)
                    break
            if found is not None:
                partition_lba = found
            elif not valid_fat32_boot(raw[0:SECTOR]):
                raise FatError("no FAT32 partition found in the MBR")

        boot_offset = partition_lba * SECTOR
        boot = raw[boot_offset:boot_offset + SECTOR]
        if not valid_fat32_boot(boot):
            raise FatError("partition does not start with a FAT32 boot sector")

        self.partition_lba = partition_lba
        self.bytes_per_sector = u16(boot, 11)
        self.sectors_per_cluster = boot[13]
        if self.sectors_per_cluster == 0:
            raise FatError("boot sector has zero sectors per cluster")
        self.bytes_per_cluster = self.sectors_per_cluster * self.bytes_per_sector
        if self.bytes_per_cluster > MAX_CLUSTER_BYTES:
            raise FatError("cluster size exceeds the kernel maximum")
        self.reserved = u16(boot, 14)
        self.fat_count = boot[16]
        self.fat_size = u32(boot, 36)
        self.total_sectors = u16(boot, 19) or u32(boot, 32)
        self.root_cluster = u32(boot, 44)
        self.fsinfo_sector = u16(boot, 48)
        self.backup_boot_sector = u16(boot, 50)

        self.fat_lba = self.partition_lba + self.reserved
        self.data_lba = self.fat_lba + self.fat_count * self.fat_size
        if self.data_lba <= self.partition_lba:
            raise FatError("invalid FAT layout")
        self.cluster_count = (
            self.total_sectors - (self.data_lba - self.partition_lba)
        ) // self.sectors_per_cluster
        if self.cluster_count < 65525:
            raise FatError("volume has too few clusters for FAT32")
        if self.fat_lba + self.fat_count * self.fat_size > len(raw) // SECTOR:
            raise FatError("FAT extends past the end of the image")
        if self.root_cluster < 2 or self.root_cluster > self.cluster_count + 1:
            raise FatError("invalid root directory cluster")

        self.fat = bytearray(
            raw[self.fat_lba * SECTOR:
                (self.fat_lba + self.fat_size) * SECTOR]
        )
        media = self.fat[0]
        if media != boot[21] or not self.is_eoc(self.fat_get(1)):
            raise FatError("FAT does not look like a formatted FAT32 table")

    def is_eoc(self, value: int) -> bool:
        return (value & 0x0FFFFFFF) >= 0x0FFFFFF8

    def fat_get(self, cluster: int) -> int:
        offset = cluster * 4
        if offset + 4 > len(self.fat):
            raise FatError(f"FAT index {cluster} is out of bounds")
        return u32(self.fat, offset) & 0x0FFFFFFF

    def fat_set(self, cluster: int, value: int) -> None:
        offset = cluster * 4
        if offset + 4 > len(self.fat):
            raise FatError(f"FAT index {cluster} is out of bounds")
        put_u32(self.fat, offset, value)

    def cluster_offset(self, cluster: int) -> int:
        if cluster < 2 or cluster > self.cluster_count + 1:
            raise FatError(f"cluster {cluster} is out of range")
        return (self.data_lba * SECTOR
                + (cluster - 2) * self.bytes_per_cluster)

    def read_cluster(self, cluster: int) -> bytes:
        offset = self.cluster_offset(cluster)
        return bytes(self.raw[offset:offset + self.bytes_per_cluster])

    def write_cluster(self, cluster: int, data: bytes) -> None:
        if len(data) > self.bytes_per_cluster:
            raise FatError("cluster write is too large")
        offset = self.cluster_offset(cluster)
        self.raw[offset:offset + self.bytes_per_cluster] = data.ljust(
            self.bytes_per_cluster, b"\x00"
        )

    def chain(self, start: int) -> list[int]:
        clusters: list[int] = []
        seen: set[int] = set()
        cluster = start
        while True:
            if cluster < 2 or cluster > self.cluster_count + 1:
                raise FatError(f"cluster chain leaves the volume at {cluster}")
            if cluster in seen:
                raise FatError("cluster chain contains a loop")
            seen.add(cluster)
            clusters.append(cluster)
            next_cluster = self.fat_get(cluster)
            if self.is_eoc(next_cluster):
                return clusters
            if next_cluster == FAT_FREE or next_cluster == FAT_BAD:
                raise FatError("cluster chain is broken")
            cluster = next_cluster
            if len(clusters) > self.cluster_count:
                raise FatError("cluster chain is too long")

    def allocate(self, count: int) -> list[int]:
        if count == 0:
            return []
        found: list[int] = []
        for cluster in range(2, self.cluster_count + 2):
            if self.fat_get(cluster) == FAT_FREE:
                found.append(cluster)
                if len(found) == count:
                    break
        if len(found) != count:
            raise FatError(f"not enough free clusters (need {count})")
        for index, cluster in enumerate(found):
            next_cluster = found[index + 1] if index + 1 < len(found) else FAT_EOC
            self.fat_set(cluster, next_cluster)
            self.write_cluster(cluster, b"")
        return found

    def flush_fat(self) -> None:
        for copy in range(self.fat_count):
            offset = (self.fat_lba + copy * self.fat_size) * SECTOR
            self.raw[offset:offset + len(self.fat)] = self.fat

    def free_cluster_count(self) -> int:
        free = 0
        for cluster in range(2, self.cluster_count + 2):
            if self.fat_get(cluster) == FAT_FREE:
                free += 1
        return free

    def first_free_cluster(self) -> int:
        for cluster in range(2, self.cluster_count + 2):
            if self.fat_get(cluster) == FAT_FREE:
                return cluster
        return 0xFFFFFFFF


# ---------------------------------------------------------------------------
# Directory parsing and name handling
# ---------------------------------------------------------------------------


def short_name_checksum(name: bytes) -> int:
    checksum = 0
    for value in name[:11]:
        checksum = ((0x80 if checksum & 1 else 0) + (checksum >> 1) + value) & 0xFF
    return checksum


def short_name_display(name: bytes) -> str:
    base = name[0:8].decode("ascii", "replace").rstrip(" ")
    extension = name[8:11].decode("ascii", "replace").rstrip(" ")
    return f"{base}.{extension}" if extension else base


def _first_cluster(entry: bytes) -> int:
    return ((u16(entry, 20) << 16) | u16(entry, 26))


def _set_first_cluster(entry: bytearray, cluster: int) -> None:
    entry[20] = (cluster >> 16) & 0xFF
    entry[21] = (cluster >> 24) & 0xFF
    entry[26] = cluster & 0xFF
    entry[27] = (cluster >> 8) & 0xFF


def parse_directory(data: bytes | bytearray) -> list[DirEntry]:
    entries: list[DirEntry] = []
    lfn_active = False
    lfn_next = 0
    lfn_checksum = 0
    lfn_chars: list[int] = []

    for ordinal in range(len(data) // 32):
        entry = data[ordinal * 32:(ordinal + 1) * 32]
        first = entry[0]
        if first == 0x00:
            break
        if first == 0xE5:
            lfn_active = False
            continue
        attr = entry[11]
        if (attr & 0x3F) == ATTR_LFN:
            sequence = first & 0x1F
            if sequence == 0 or sequence > MAX_LFN_ENTRIES:
                lfn_active = False
                continue
            if first & 0x40:
                lfn_active = True
                lfn_next = sequence - 1
                lfn_checksum = entry[13]
                lfn_chars = [0xFFFF] * (MAX_LFN_ENTRIES * LFN_CHARS)
            else:
                if (not lfn_active or sequence != lfn_next
                        or entry[13] != lfn_checksum):
                    lfn_active = False
                    continue
                lfn_next = sequence - 1
            base = (sequence - 1) * LFN_CHARS
            for character in range(LFN_CHARS):
                if character < 5:
                    offset = 1 + character * 2
                elif character < 11:
                    offset = 14 + (character - 5) * 2
                else:
                    offset = 28 + (character - 11) * 2
                lfn_chars[base + character] = (
                    entry[offset] | (entry[offset + 1] << 8)
                )
            continue

        short_name = bytes(entry[0:11])
        long_name = None
        if lfn_active and lfn_next == 0 and short_name_checksum(short_name) == lfn_checksum:
            characters: list[str] = []
            for value in lfn_chars:
                if value == 0x0000:
                    break
                if value == 0xFFFF:
                    continue
                characters.append(chr(value) if value < 0x80 else "?")
            if characters:
                long_name = "".join(characters)
        entries.append(DirEntry(
            ordinal=ordinal,
            short_name=short_name,
            long_name=long_name,
            attr=attr,
            first_cluster=_first_cluster(entry),
            size=u32(entry, 28),
        ))
        lfn_active = False
    return entries


def names_match(entry: DirEntry, name: str) -> bool:
    candidates = [short_name_display(entry.short_name)]
    if entry.long_name:
        candidates.append(entry.long_name)
    return any(candidate.upper() == name.upper() for candidate in candidates)


def make_short_name(name: str, existing: set[bytes]) -> bytes:
    dot = name.rfind(".")
    base_source = name if dot < 0 else name[:dot]
    extension_source = "" if dot < 0 else name[dot + 1:]

    def sanitize(text: str, limit: int) -> str:
        allowed = set("$%'-_@~`!(){}^#&")
        output = []
        for character in text.upper():
            if character.isalnum() or character in allowed:
                output.append(character)
            if len(output) == limit:
                break
        return "".join(output)

    base = sanitize(base_source, 8) or "FILE"
    extension = sanitize(extension_source, 3)

    def candidates():
        if (len(base_source) <= 8 and len(extension_source) <= 3
                and base == base_source.upper()
                and extension == extension_source.upper()):
            direct = (base.ljust(8) + extension.ljust(3)).encode("ascii")
            if direct not in existing:
                yield direct
        for number in range(1, 1000):
            suffix = f"~{number}"
            stem = base[:max(0, 8 - len(suffix))] + suffix
            candidate = (stem.ljust(8) + extension.ljust(3)).encode("ascii")
            if candidate not in existing:
                yield candidate

    for candidate in candidates():
        return candidate
    raise FatError(f"cannot create a unique short name for {name!r}")


def lfn_needed(name: str, short_name: bytes) -> bool:
    return short_name_display(short_name) != name


def build_lfn_entries(name: str, short_name: bytes) -> list[bytes]:
    encoded = name.encode("ascii", "replace")
    length = len(encoded)
    count = (length + 1 + LFN_CHARS - 1) // LFN_CHARS
    if count == 0 or count > MAX_LFN_ENTRIES:
        raise FatError("name is too long for VFAT")
    checksum = short_name_checksum(short_name)
    entries: list[bytes] = []
    for entry_index in range(count):
        entry = bytearray(32)
        sequence = count - entry_index
        entry[0] = (sequence | (0x40 if entry_index == 0 else 0)) & 0xFF
        entry[11] = ATTR_LFN
        entry[12] = 0
        entry[13] = checksum
        char_start = (sequence - 1) * LFN_CHARS
        for character in range(LFN_CHARS):
            source = char_start + character
            if source < length:
                value = encoded[source]
            elif source == length:
                value = 0
            else:
                value = 0xFFFF
            if character < 5:
                offset = 1 + character * 2
            elif character < 11:
                offset = 14 + (character - 5) * 2
            else:
                offset = 28 + (character - 11) * 2
            entry[offset] = value & 0xFF
            entry[offset + 1] = (value >> 8) & 0xFF
        entries.append(bytes(entry))
    return entries


def build_short_entry(short_name: bytes, first_cluster: int,
                      size: int) -> bytes:
    entry = bytearray(32)
    entry[0:11] = short_name
    entry[11] = ATTR_ARCHIVE
    _set_first_cluster(entry, first_cluster)
    put_u32(entry, 28, size)
    return bytes(entry)


def find_free_run(data: bytes | bytearray, needed: int) -> int | None:
    start = None
    run = 0
    for ordinal in range(len(data) // 32):
        if data[ordinal * 32] in (0x00, 0xE5):
            if start is None:
                start = ordinal
            run += 1
            if run >= needed:
                return start
        else:
            start = None
            run = 0
    return None


def read_directory(volume: Volume, start: int) -> tuple[list[int], bytearray]:
    clusters = volume.chain(start)
    data = bytearray()
    for cluster in clusters:
        data += volume.read_cluster(cluster)
    return clusters, data


def resolve_directory(volume: Volume, path: str) -> int:
    components = [part for part in path.split("/") if part]
    current = volume.root_cluster
    for component in components:
        _, data = read_directory(volume, current)
        match = None
        for entry in parse_directory(data):
            if not (entry.attr & ATTR_DIRECTORY):
                continue
            if names_match(entry, component):
                match = entry
                break
        if match is None:
            raise FatError(f"directory component not found: {component}")
        if match.first_cluster < 2:
            raise FatError(f"directory {component} has an invalid cluster")
        current = match.first_cluster
    return current


def update_fsinfo(volume: Volume) -> None:
    if volume.fsinfo_sector == 0:
        return
    primary = (volume.partition_lba + volume.fsinfo_sector) * SECTOR
    if primary + SECTOR > len(volume.raw):
        return
    sector = bytearray(volume.raw[primary:primary + SECTOR])
    if sector[0:4] != b"RRaA" or sector[484:488] != b"rrAa":
        return
    put_u32(sector, 488, volume.free_cluster_count())
    put_u32(sector, 492, volume.first_free_cluster())
    sector[510:512] = b"\x55\xAA"
    volume.raw[primary:primary + SECTOR] = sector

    if volume.backup_boot_sector:
        backup_boot = (volume.partition_lba
                       + volume.backup_boot_sector) * SECTOR
        if (backup_boot + SECTOR <= len(volume.raw)
                and valid_fat32_boot(
                    volume.raw[backup_boot:backup_boot + SECTOR])):
            backup = backup_boot + SECTOR
            volume.raw[backup:backup + SECTOR] = sector


# ---------------------------------------------------------------------------
# Injection
# ---------------------------------------------------------------------------


def inject_file(volume: Volume, directory: int, host_path: Path,
                name: str) -> tuple[int, list[int]]:
    payload = host_path.read_bytes()
    clusters_needed = (
        (len(payload) + volume.bytes_per_cluster - 1)
        // volume.bytes_per_cluster
    )

    dir_clusters, dir_data = read_directory(volume, directory)
    entries = parse_directory(dir_data)
    for entry in entries:
        if names_match(entry, name):
            raise FatError(f"{name!r} already exists in the destination")
    existing_shorts = {
        entry.short_name for entry in entries
        if not (entry.attr & ATTR_VOLUME_ID)
    }

    short_name = make_short_name(name, existing_shorts)
    lfn_entries = (
        build_lfn_entries(name, short_name)
        if lfn_needed(name, short_name) else []
    )
    needed_slots = len(lfn_entries) + 1
    slot = find_free_run(dir_data, needed_slots)
    if slot is None:
        new_cluster = volume.allocate(1)[0]
        volume.fat_set(dir_clusters[-1], new_cluster)
        volume.fat_set(new_cluster, FAT_EOC)
        volume.write_cluster(new_cluster, b"")
        dir_clusters.append(new_cluster)
        dir_data += bytes(volume.bytes_per_cluster)
        slot = find_free_run(dir_data, needed_slots)
        if slot is None:
            raise FatError("could not grow the destination directory")

    file_clusters = volume.allocate(clusters_needed)
    for index, cluster in enumerate(file_clusters):
        chunk = payload[
            index * volume.bytes_per_cluster:
            (index + 1) * volume.bytes_per_cluster
        ]
        volume.write_cluster(cluster, chunk)

    first_cluster = file_clusters[0] if file_clusters else 0
    for offset, entry in enumerate(lfn_entries):
        start = (slot + offset) * 32
        dir_data[start:start + 32] = entry
    short_entry = build_short_entry(short_name, first_cluster, len(payload))
    start = (slot + len(lfn_entries)) * 32
    dir_data[start:start + 32] = short_entry

    for index, cluster in enumerate(dir_clusters):
        chunk = dir_data[
            index * volume.bytes_per_cluster:
            (index + 1) * volume.bytes_per_cluster
        ]
        volume.write_cluster(cluster, chunk)

    volume.flush_fat()
    update_fsinfo(volume)
    return first_cluster, file_clusters


def save_image(path: Path, raw: bytearray) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    descriptor, temporary = tempfile.mkstemp(
        prefix=".fat32-", suffix=".tmp", dir=str(path.parent)
    )
    temp_path = Path(temporary)
    try:
        with os.fdopen(descriptor, "wb") as stream:
            stream.write(raw)
            stream.flush()
            os.fsync(stream.fileno())
        os.replace(temp_path, path)
    except BaseException:
        try:
            temp_path.unlink()
        except OSError:
            pass
        raise


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description="Create/update a CuKernel FAT32 data image."
    )
    parser.add_argument("image", type=Path, help="FAT32 image to create or update")
    parser.add_argument(
        "files", nargs="+", type=Path, metavar="HOST_FILE",
        help="host file(s) to inject",
    )
    parser.add_argument(
        "--format", action="store_true",
        help="format IMAGE as a fresh FAT32 volume before injecting",
    )
    parser.add_argument(
        "--size-mib", type=int, default=64,
        help="size for --format (default: 64 MiB)",
    )
    parser.add_argument(
        "--path", default="/", metavar="DIR",
        help="existing destination directory inside the image (default: /)",
    )
    parser.add_argument(
        "--name", default=None,
        help="destination name (only with a single host file)",
    )
    args = parser.parse_args(argv)

    try:
        if args.name is not None and len(args.files) != 1:
            raise FatError("--name requires exactly one host file")
        for host_file in args.files:
            if not host_file.is_file():
                raise FatError(f"host file does not exist: {host_file}")

        if args.format:
            size_bytes = args.size_mib * 1024 * 1024
            raw = format_fat32(size_bytes)
            print(f"formatted {args.image} as FAT32 ({args.size_mib} MiB)")
        else:
            if not args.image.is_file():
                raise FatError(f"image does not exist: {args.image}")
            raw = bytearray(args.image.read_bytes())

        volume = Volume(raw)
        destination = resolve_directory(volume, args.path)
        print(
            f"volume: partition LBA {volume.partition_lba}, "
            f"{volume.bytes_per_cluster}-byte clusters, "
            f"{volume.cluster_count} clusters"
        )

        for index, host_file in enumerate(args.files):
            name = args.name if args.name is not None else host_file.name
            first_cluster, clusters = inject_file(
                volume, destination, host_file, name
            )
            target = args.path.rstrip("/") + "/" + name
            print(
                f"added {target}: {host_file.stat().st_size} bytes, "
                f"cluster {first_cluster} "
                f"({len(clusters)} cluster(s))"
            )

        save_image(args.image, volume.raw)
        print(
            f"wrote {args.image} "
            f"({volume.free_cluster_count()} free clusters)"
        )
        return 0
    except FatError as exc:
        print(f"fat32_put: error: {exc}", file=sys.stderr)
        return 2
    except OSError as exc:
        print(f"fat32_put: error: {exc}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
