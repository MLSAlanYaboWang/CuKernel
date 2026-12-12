# CuFS v1 — Cooper File System

CuFS is the native CooperOS filesystem for installer targets and system
volumes.  FAT32 remains supported for exchange media.

## On-disk layout

All integers are little-endian.  The block size is 4096 bytes.  Block 0 is
the superblock; blocks 1..n are the allocation bitmap; then the inode table;
then data blocks.  There is no MBR inside a CuFS volume; a partition table
may wrap it.

```
block 0                 superblock (4096 bytes, rest zero)
block 1..bitmap_blocks  allocation bitmap, 1 = free
inode_table_start       inode table, inode 1 = root directory
data_start              file and directory data
```

## Superblock

| Offset | Size | Field |
|--------|------|-------|
| 0 | 8 | magic `CuFS\0\0\0\0` |
| 8 | 2 | version = 1 |
| 10 | 2 | flags (bit 0 = clean) |
| 12 | 4 | block_size = 4096 |
| 16 | 8 | total_blocks |
| 24 | 8 | free_blocks |
| 32 | 8 | root_inode = 1 |
| 40 | 8 | inode_table_start |
| 48 | 8 | inode_count |
| 56 | 8 | data_start |
| 64 | 8 | bitmap_start = 1 |
| 72 | 8 | bitmap_blocks |
| 80 | 8 | mkfs_time (Unix seconds) |
| 88 | 8 | last_mount_time |
| 96 | 32 | volume label (UTF-8, NUL padded) |
| 128 | 32 | SHA-256 of bytes 0..127 |
| 160 | 3936 | reserved, zero |

## Inode (128 bytes)

| Offset | Size | Field |
|--------|------|-------|
| 0 | 2 | mode: type (1 file, 2 dir, 3 symlink) in bits 0..3, permissions in bits 4..15 |
| 2 | 2 | links |
| 4 | 4 | uid |
| 8 | 4 | gid |
| 12 | 4 | flags |
| 16 | 8 | size in bytes |
| 24 | 8 | direct[0..9] block numbers (80 bytes) |
| 104 | 8 | indirect block |
| 112 | 4 | ctime |
| 116 | 4 | mtime |
| 120 | 4 | atime |
| 124 | 4 | checksum (sum of the first 124 bytes, 32-bit) |

A directory's data is a sequence of 16-byte-aligned records:

| Offset | Size | Field |
|--------|------|-------|
| 0 | 1 | name_length (1..255) |
| 1 | 1 | type (1 file, 2 dir, 3 symlink) |
| 2 | 2 | reserved |
| 4 | 8 | inode |
| 12 | name_length | UTF-8 name |
| ... | pad | zero to 8-byte alignment |

`.` and `..` are real entries.  Names are case-sensitive, may not contain
`/`, `\`, NUL, or be `.`/`..` except as the two reserved entries.  The root
inode's `..` points to itself.

## Allocation

The bitmap covers `total_blocks` bits, LSB first, one bit per block.  Bit 0
(block 0) is always allocated.  A writer allocates contiguous runs when
possible, zeroes data blocks on allocation, and updates both `free_blocks`
and the bitmap before the inode that references them.  Deletion frees the
direct/indirect chain and truncates the bitmap tail.

## Limits

- maximum file size: 10 direct + 1024 indirect blocks (4 MiB + 40 KiB)
- maximum name: 255 bytes
- maximum volume: 2^63 blocks (practical limit is the block device)
- no journal in v1; `fsck` verifies bitmap/inode consistency

## Host tool

`tools/cufs/cufs.py` implements `format`, `stat`, `ls`, `mkdir`, `put`,
`get`, `rm`, `fsck`, and `tree`.  `python tools/cufs/selftest.py` formats an
image, exercises every operation, and re-checks it.
