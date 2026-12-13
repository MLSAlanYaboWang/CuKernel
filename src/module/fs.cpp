#include "fs.hpp"

#include "block.hpp"
#include "cufs.hpp"
#include "fat32.hpp"
#include "heap.hpp"
#include "lib.hpp"
#include "types.hpp"

namespace cu {
namespace fs {

namespace {

static_assert(sizeof(Location) == sizeof(fat32::Location),
              "fs::Location must match the FAT32 location layout");

bool volume_of(const char* path, u32& volume)
{
    volume = 0;
    if (path == nullptr || path[0] != '/') {
        return false;
    }
    if (memcmp(path, "/disk", 5) != 0) {
        return true;
    }
    u32 number = 0;
    usize index = 5;
    while (path[index] >= '0' && path[index] <= '9') {
        number = number * 10 + static_cast<u32>(path[index] - '0');
        ++index;
    }
    if (number == 0 || number > MAX_VOLUMES) {
        return false;
    }
    if (path[index] != '\0' && path[index] != '/') {
        return false;
    }
    volume = number - 1;
    return true;
}

fs::Location from_fat(const fat32::Location& location)
{
    fs::Location out;
    out.first = location.parent_cluster;
    out.second = location.ordinal;
    out.third = location.lfn_count;
    return out;
}

fat32::Location to_fat(const fs::Location& location)
{
    fat32::Location out;
    out.parent_cluster = location.first;
    out.ordinal = location.second;
    out.lfn_count = location.third;
    return out;
}

} // namespace

bool initialize()
{
    const bool fat_mounted = fat32::initialize();
    (void)cufs::initialize();
    bool any = fat_mounted;
    const u32 devices = block::data_device_count();
    for (u32 index = 0; index < MAX_VOLUMES && index < devices; ++index) {
        if (fat32::mounted(index)) {
            continue;
        }
        block::Device* device = block::data_device(index);
        if (device != nullptr && cufs::mount(*device, index)) {
            any = true;
        }
    }
    return any;
}

bool mount(block::Device& device, u32 volume_index)
{
    if (volume_index >= MAX_VOLUMES) {
        return false;
    }
    unmount(volume_index);
    if (fat32::mount(device, volume_index)) {
        return true;
    }
    return cufs::mount(device, volume_index);
}

bool mount_cufs(block::Device& device, u32 volume_index)
{
    if (volume_index >= MAX_VOLUMES) {
        return false;
    }
    unmount(volume_index);
    return cufs::mount(device, volume_index);
}

bool format(block::Device& device, u32 volume_index)
{
    if (volume_index >= MAX_VOLUMES) {
        return false;
    }
    unmount(volume_index);
    return fat32::format(device, volume_index);
}

bool format_cufs(block::Device& device, u32 volume_index)
{
    if (volume_index >= MAX_VOLUMES) {
        return false;
    }
    unmount(volume_index);
    return cufs::format(device, volume_index);
}

const char* last_error()
{
    for (u32 index = 0; index < MAX_VOLUMES; ++index) {
        if (cufs::mounted(index)) {
            return cufs::last_error();
        }
    }
    return fat32::last_error();
}

void unmount()
{
    fat32::unmount();
    for (u32 index = 0; index < MAX_VOLUMES; ++index) {
        cufs::unmount(index);
    }
}

void unmount(u32 volume_index)
{
    fat32::unmount(volume_index);
    cufs::unmount(volume_index);
}

bool mounted()
{
    return fat32::mounted() || cufs::mounted(0) || cufs::mounted(1) ||
           cufs::mounted(2) || cufs::mounted(3);
}

bool mounted(u32 volume_index)
{
    return fat32::mounted(volume_index) || cufs::mounted(volume_index);
}

const char* device_name()
{
    for (u32 index = 0; index < MAX_VOLUMES; ++index) {
        if (mounted(index)) {
            return device_name(index);
        }
    }
    return "none";
}

const char* device_name(u32 volume_index)
{
    if (fat32::mounted(volume_index)) {
        return fat32::device_name(volume_index);
    }
    if (cufs::mounted(volume_index)) {
        return cufs::device_name(volume_index);
    }
    return "none";
}

Format format_of(u32 volume_index)
{
    if (fat32::mounted(volume_index)) {
        return Format::Fat32;
    }
    if (cufs::mounted(volume_index)) {
        return Format::CuFS;
    }
    return Format::None;
}

const char* format_name(u32 volume_index)
{
    switch (format_of(volume_index)) {
    case Format::Fat32:
        return "FAT32";
    case Format::CuFS:
        return "CuFS";
    default:
        return "none";
    }
}

bool list(const char* path, ListCallback callback, void* context)
{
    u32 volume = 0;
    if (!volume_of(path, volume) || !mounted(volume)) {
        return false;
    }
    if (fat32::mounted(volume)) {
        return fat32::list(path, callback, context);
    }
    return cufs::list(path, callback, context);
}

bool lookup(const char* path, Entry& entry, Location* location)
{
    u32 volume = 0;
    if (!volume_of(path, volume) || !mounted(volume)) {
        return false;
    }
    if (fat32::mounted(volume)) {
        fat32::Location fat_location;
        fat32::Location* target = location != nullptr ? &fat_location : nullptr;
        if (!fat32::lookup(path, entry, target)) {
            return false;
        }
        if (location != nullptr) {
            *location = from_fat(fat_location);
        }
        return true;
    }
    return cufs::lookup(path, entry, location);
}

bool make_directory(const char* path)
{
    u32 volume = 0;
    if (!volume_of(path, volume) || !mounted(volume)) {
        return false;
    }
    if (fat32::mounted(volume)) {
        return fat32::make_directory(path);
    }
    return cufs::make_directory(path);
}

bool remove_directory(const char* path)
{
    u32 volume = 0;
    if (!volume_of(path, volume) || !mounted(volume)) {
        return false;
    }
    if (fat32::mounted(volume)) {
        return fat32::remove_directory(path);
    }
    return cufs::remove_directory(path);
}

bool create_file(const char* path)
{
    u32 volume = 0;
    if (!volume_of(path, volume) || !mounted(volume)) {
        return false;
    }
    if (fat32::mounted(volume)) {
        return fat32::create_file(path);
    }
    return cufs::create_file(path);
}

bool remove_file(const char* path)
{
    u32 volume = 0;
    if (!volume_of(path, volume) || !mounted(volume)) {
        return false;
    }
    if (fat32::mounted(volume)) {
        return fat32::remove_file(path);
    }
    return cufs::remove_file(path);
}

bool read_at(const Entry& entry, usize offset, void* buffer, usize bytes,
             usize& read)
{
    read = 0;
    if (entry.volume >= MAX_VOLUMES || !mounted(entry.volume)) {
        return false;
    }
    if (fat32::mounted(entry.volume)) {
        return fat32::read_at(entry, offset, buffer, bytes, read);
    }
    return cufs::read_at(entry, offset, buffer, bytes, read);
}

bool write_at(Entry& entry, const Location& location, usize offset,
              const void* buffer, usize bytes, usize& written)
{
    written = 0;
    if (entry.volume >= MAX_VOLUMES || !mounted(entry.volume)) {
        return false;
    }
    if (fat32::mounted(entry.volume)) {
        fat32::Location fat_location = to_fat(location);
        return fat32::write_at(entry, fat_location, offset, buffer, bytes,
                               written);
    }
    return cufs::write_at(entry, location, offset, buffer, bytes, written);
}

bool truncate(Entry& entry, const Location& location, usize size)
{
    if (entry.volume >= MAX_VOLUMES || !mounted(entry.volume)) {
        return false;
    }
    if (fat32::mounted(entry.volume)) {
        fat32::Location fat_location = to_fat(location);
        return fat32::truncate(entry, fat_location, size);
    }
    return cufs::truncate(entry, location, size);
}

bool rename(const char* from, const char* to)
{
    Entry source;
    Location source_location;
    if (!lookup(from, source, &source_location) || source.directory ||
        lookup(to, source, &source_location)) {
        return false;
    }
    if (!create_file(to)) {
        return false;
    }
    Entry target;
    Location target_location;
    if (!lookup(to, target, &target_location)) {
        return false;
    }
    u8* buffer = static_cast<u8*>(heap::allocate(4096));
    if (buffer == nullptr) {
        return false;
    }
    usize offset = 0;
    bool ok = true;
    while (offset < source.size) {
        usize read = 0;
        if (!read_at(source, offset, buffer, 4096, read) || read == 0) {
            ok = false;
            break;
        }
        usize written = 0;
        if (!write_at(target, target_location, offset, buffer, read, written) ||
            written != read) {
            ok = false;
            break;
        }
        offset += read;
    }
    heap::deallocate(buffer);
    if (!ok) {
        (void)remove_file(to);
        return false;
    }
    return remove_file(from);
}

} // namespace fs
} // namespace cu
