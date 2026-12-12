# CuFS v1 host tool

Dependency-free Python 3 formatter, reader, writer and checker for the CuFS v1
on-disk format specified in [`docs/formats/CUFS.md`](../../docs/formats/CUFS.md).

The package is `tools/cufs/`:

- `cufs.py` — implementation and command-line interface
- `__init__.py` — exports `CuFS`, `format_image`, `CuFSError`
- `selftest.py` — `unittest` coverage for the format and API
- `README.md` — this file

## Quick start

```python
from cufs import CuFS, format_image

format_image("disk.img", 64 * 1024 * 1024, label="CooperOS")
with CuFS().mount("disk.img", writable=True) as fs:
    fs.mkdir("/system")
    fs.write_file("/system/hello.txt", b"hello\n")
    print(fs.listdir("/system"))
    print(fs.fsck())          # [] means clean
```

All CuFS paths are absolute and use `/`. Empty components, `.` and `..` path
components, relative paths and trailing slashes are rejected. Names are
case-sensitive UTF-8, 1–255 bytes, and may not contain `/`, `\` or NUL.

`stat()` returns the raw 16-bit on-disk `mode` (type in bits 0–3, permissions
in bits 4–15), plus `size`, `links`, `uid`, `gid`, `btime`, `mtime` and
`inode`.  CuFS v1 stores ctime/mtime/atime and has no separate birth time, so
`btime` reports ctime.  `listdir()` omits the reserved `.` and `..` entries;
their types and inode numbers are still stored on disk.

## On-disk layout

The formatter uses 4096-byte blocks, little-endian integers, and this
deterministic layout:

```
block 0                       superblock (SHA-256 over bytes 0..127)
block 1 .. bitmap_blocks      allocation bitmap, one bit per block,
                              1 = free, LSB first
inode_table_start ..          inode table, 128-byte records,
                              inode 1 = root directory
data_start .. total_blocks-1  file and directory data
```

`inode_count` is `max(256, total_blocks / 16)` rounded up to a multiple of 32
(one inode per 64 KiB of volume).  `data_start` follows the inode table; the
root directory's first data block is allocated at `data_start` and contains
its `.` and `..` records.

Each inode holds 10 direct block numbers and one indirect block.  The
specification's maximum is **10 direct + 1024 indirect blocks = 4 MiB +
40 KiB**.  A 4096-byte indirect block therefore stores 1024 32-bit
little-endian block numbers; this gives volumes a practical address limit of
2^32 blocks (16 TiB with 4 KiB blocks).  Direct pointers in inodes remain
64-bit.

An inode checksum is the 32-bit sum of its first 124 bytes.  A superblock
checksum is the SHA-256 of bytes 0..127.  Directory records are 8-byte
aligned, with a 12-byte header (`name_length`, `type`, reserved, inode) and a
zero-padded UTF-8 name.  `.` and `..` are real records; the root's `..`
points at itself.

## Write ordering

There is no journal.  Normal file/directory replacement is copy-on-write:

1. allocate all new blocks, updating the bitmap and `free_blocks` first and
   zeroing the new blocks;
2. write file data and any indirect block;
3. commit the new pointers and size to the inode;
4. free the old chain last.

Allocation failure leaves an existing file untouched.  Directory shrink
operations may reuse an existing chain in place so that deleting an entry
still works on a completely full volume.  A writable mount clears the
superblock clean flag and `close()` sets it again after syncing.

## CLI

```text
python tools/cufs/cufs.py format IMAGE --size-mib N [--label LABEL]
python tools/cufs/cufs.py info   IMAGE
python tools/cufs/cufs.py stat   IMAGE PATH
python tools/cufs/cufs.py ls     IMAGE [PATH]
python tools/cufs/cufs.py tree   IMAGE [PATH]
python tools/cufs/cufs.py mkdir  IMAGE PATH [--mode OCTAL]
python tools/cufs/cufs.py put    IMAGE LOCAL REMOTE [--mode OCTAL]
python tools/cufs/cufs.py get    IMAGE REMOTE LOCAL
python tools/cufs/cufs.py rm     IMAGE PATH
python tools/cufs/cufs.py rename IMAGE OLD NEW
python tools/cufs/cufs.py fsck   IMAGE
```

`fsck` prints `clean` and exits 0, or lists every structural problem and
exits 1.  It verifies the superblock checksum and layout, inode checksums,
bitmap/free-count agreement, block ownership and duplicate references,
directory records and reserved entries, link counts, `..` parents and
reachability from the root, and reports leaked allocations.

From Git Bash on Windows, disable MSYS path conversion for the in-image path
arguments, for example:

```sh
MSYS_NO_PATHCONV=1 python tools/cufs/cufs.py ls disk.img /
```

## API summary

```python
fs.mount(path, writable=False)
fs.close()                              # also a context manager
fs.stat(path)                           # dict
fs.listdir(path)                        # [{'name', 'inode', 'type'}]
fs.read_file(path)                      # bytes
fs.write_file(path, data, mode=0o644)
fs.mkdir(path, mode=0o755)
fs.remove(path)                         # files and empty directories
fs.rename(old, new)                     # replaces same-type targets
fs.truncate(path, size)
fs.tree(path="/")                       # indented string
fs.fsck()                               # [] when clean
fs.free_blocks                          # property
fs.total_blocks                         # property
```

`type` is 1 for a file, 2 for a directory and 3 for a symlink (the reader
understands symlink inodes; v1's host API does not create them).

## Limits

| Limit | Value |
|-------|-------|
| Block size | 4096 bytes (fixed) |
| Maximum name | 255 UTF-8 bytes |
| Direct data blocks | 10 |
| Indirect data blocks | 1024 |
| Maximum file size | 4 MiB + 40 KiB (4,235,264 bytes) |
| Indirect address width | 32-bit block numbers |
| Maximum volume | 2^32 − 1 blocks practical (16 TiB at 4 KiB) |
| Journal | none in v1 |
| Inodes | `max(256, total_blocks/16)`, rounded to 32 |

## Tests

```sh
python tools/cufs/selftest.py
```

The suite formats 16 MiB and 64 MiB images and covers empty and nested
directories, 255-byte and illegal names, 1-byte/4 KiB/3 MiB files, truncation
and extension, removal and renaming, indirect allocation, the exact file-size
limit, full-disk errors, free-block accounting, fsck, and reopening images.
