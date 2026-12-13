#pragma once

#include "block.hpp"
#include "types.hpp"

// Volume-neutral filesystem front end.  Beta 1.1 mounted only FAT32; the
// CooperOS system volume is CuFS, so /disk1../disk4 can now be either a
// FAT32 volume or a native CuFS v1 volume.  Callers keep using the small
// path-based API that the FAT32 layer introduced.
namespace cu {
namespace fs {

constexpr usize MAX_NAME_LENGTH = 255;
constexpr u32 MAX_VOLUMES = 4;

struct Entry {
    char name[MAX_NAME_LENGTH + 1];
    bool directory;
    u32 size;
    u32 first_cluster; // FAT first cluster, or CuFS inode number.
    u32 volume;        // 0 = /disk1, 1 = /disk2, ...
};

// Backend-private handle used by write_at() and truncate().
struct Location {
    u32 first;
    u32 second;
    u32 third;
};

using ListCallback = bool (*)(const Entry&, void*);

enum class Format : u32 {
    None = 0,
    Fat32 = 1,
    CuFS = 2,
};

// Mounts every non-boot data device.  FAT32 is probed first, then CuFS.
bool initialize();

// Formats a data device and mounts it at `volume_index`.
bool format(block::Device&, u32 volume_index);
bool format_cufs(block::Device&, u32 volume_index);
const char* last_error();

bool mount(block::Device&, u32 volume_index);
bool mount_cufs(block::Device&, u32 volume_index);
void unmount();
void unmount(u32 volume_index);

bool mounted();
bool mounted(u32 volume_index);
const char* device_name();
const char* device_name(u32 volume_index);
Format format_of(u32 volume_index);

bool list(const char*, ListCallback, void*);
bool lookup(const char*, Entry&, Location* = nullptr);

bool make_directory(const char*);
bool remove_directory(const char*);
bool create_file(const char*);
bool remove_file(const char*);
bool rename(const char* from, const char* to);

bool read_at(const Entry&, usize, void*, usize, usize&);
bool write_at(Entry&, const Location&, usize, const void*, usize, usize&);
bool truncate(Entry&, const Location&, usize);

// Human-readable backend name for /diskN ("FAT32", "CuFS" or "none").
const char* format_name(u32 volume_index);

} // namespace fs
} // namespace cu
