#pragma once

#include "block.hpp"
#include "fs.hpp"
#include "types.hpp"

// CuFS v1 kernel driver.  The on-disk layout is documented in
// docs/formats/CUFS.md.  One volume is mounted per non-boot data device; the
// front end in fs.cpp dispatches /diskN paths here when FAT32 did not claim
// the device.
namespace cu {
namespace cufs {

constexpr u32 BLOCK_SIZE = 4096;
constexpr u32 INODE_SIZE = 128;
constexpr u32 DIRECT_BLOCKS = 10;
constexpr u32 INDIRECT_BLOCKS = 1024;
constexpr u32 MAX_VOLUMES = fs::MAX_VOLUMES;

constexpr u32 TYPE_FILE = 1;
constexpr u32 TYPE_DIR = 2;
constexpr u32 TYPE_SYMLINK = 3;

bool initialize();
bool mount(block::Device&, u32 volume_index);
void unmount(u32 volume_index);
bool mounted(u32 volume_index);
const char* device_name(u32 volume_index);

bool list(const char*, fs::ListCallback, void*);
bool lookup(const char*, fs::Entry&, fs::Location* = nullptr);
bool read_at(const fs::Entry&, usize offset, void* buffer, usize bytes,
             usize& read);
bool write_at(fs::Entry&, const fs::Location&, usize offset, const void*,
              usize bytes, usize& written);
bool truncate(fs::Entry&, const fs::Location&, usize size);

bool make_directory(const char*);
bool remove_directory(const char*);
bool create_file(const char*);
bool remove_file(const char*);
bool rename(const char* from, const char* to);

bool format(block::Device&, u32 volume_index);
const char* last_error();

} // namespace cufs
} // namespace cu
