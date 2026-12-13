#pragma once

#include "AMD64/block.hpp"
#include "AMD64/types.hpp"
#include "fs.hpp"

namespace cu {
namespace fat32 {

constexpr usize MAX_NAME_LENGTH = fs::MAX_NAME_LENGTH;
constexpr u32 MAX_VOLUMES = fs::MAX_VOLUMES;

// The FAT32 backend shares the volume-neutral entry and callback types with
// the CuFS backend so the fs:: front end can dispatch without copying.
using Entry = fs::Entry;

// Where the short directory entry for an open file lives. Mutating operations
// need it so they can update the on-disk size and first-cluster fields.
struct Location {
    u32 parent_cluster;
    u32 ordinal;
    u32 lfn_count;
};

using ListCallback = fs::ListCallback;

// Mounts every non-boot block device that carries a FAT32 volume. Disk i is
// mounted at /disk<i+1>; blank or non-FAT32 disks stay unmounted.
bool initialize();
bool format(block::Device&);
bool format(block::Device&, u32 volume_index);
// Human-readable reason for the most recent format/mount failure.
const char* last_error();
bool mount(block::Device&);
bool mount(block::Device&, u32 volume_index);
void unmount();
void unmount(u32 volume_index);
bool mounted();
bool mounted(u32 volume_index);
const char* device_name();
const char* device_name(u32 volume_index);

bool list(const char*, ListCallback, void*);
bool lookup(const char*, Entry&, Location* = nullptr);

bool make_directory(const char*);
bool remove_directory(const char*);
bool create_file(const char*);
bool remove_file(const char*);

// Reads up to `bytes` from `offset` within a file. `read` receives the number
// of bytes copied. Used by the File object and the future binary loader.
bool read_at(const Entry&, usize, void*, usize, usize&);

// Writes `bytes` at `offset`, growing the cluster chain and the directory
// entry as needed. `written` receives the number of bytes stored. The entry
// and location must come from lookup().
bool write_at(Entry&, const Location&, usize, const void*, usize, usize&);

// Sets the file length, allocating or releasing clusters as needed. The
// directory entry is updated before clusters are released so a crash cannot
// leave the entry pointing into a freed chain.
bool truncate(Entry&, const Location&, usize);

// Writes the FSInfo free-cluster counters if they changed. Data and metadata
// writes go straight to the block device, so this is only advisory repair
// information; the FAT itself is always synchronised per changed sector.
bool synchronize();

} // namespace fat32
} // namespace cu
