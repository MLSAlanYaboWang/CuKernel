#include "cufs.hpp"

#include "block.hpp"
#include "heap.hpp"
#include "lib.hpp"
#include "sha256.hpp"
#include "types.hpp"

namespace cu {
namespace cufs {

namespace {

constexpr u32 MAX_PATH = 280;
constexpr u64 MAX_BITMAP_BYTES = 16ULL * 1024 * 1024;
constexpr u64 MAX_DIRECTORY_BYTES = 4ULL * 1024 * 1024;
constexpr u32 ROOT_INODE = 1;

struct Superblock {
    u64 total_blocks;
    u64 free_blocks;
    u64 root_inode;
    u64 inode_table_start;
    u64 inode_count;
    u64 data_start;
    u64 bitmap_start;
    u64 bitmap_blocks;
};

struct Inode {
    u32 mode;
    u32 links;
    u32 uid;
    u32 gid;
    u32 flags;
    u64 size;
    u64 direct[DIRECT_BLOCKS];
    u64 indirect;
    u32 ctime;
    u32 mtime;
    u32 atime;
};

struct Volume {
    bool used;
    bool writable;
    block::Device* device;
    char name[48];
    Superblock sb;
    u8* bitmap;
    usize bitmap_bytes;
    u64 allocation_hint;
};

Volume g_volumes[MAX_VOLUMES];
char g_error[96];

u16 load16(const u8* p)
{
    return static_cast<u16>(static_cast<u16>(p[0]) |
                            (static_cast<u16>(p[1]) << 8));
}

u32 load32(const u8* p)
{
    return static_cast<u32>(p[0]) | (static_cast<u32>(p[1]) << 8) |
           (static_cast<u32>(p[2]) << 16) | (static_cast<u32>(p[3]) << 24);
}

u64 load64(const u8* p)
{
    return static_cast<u64>(load32(p)) |
           (static_cast<u64>(load32(p + 4)) << 32);
}

void store16(u8* p, u16 value)
{
    p[0] = static_cast<u8>(value & 0xFF);
    p[1] = static_cast<u8>(value >> 8);
}

void store32(u8* p, u32 value)
{
    p[0] = static_cast<u8>(value & 0xFF);
    p[1] = static_cast<u8>((value >> 8) & 0xFF);
    p[2] = static_cast<u8>((value >> 16) & 0xFF);
    p[3] = static_cast<u8>(value >> 24);
}

void store64(u8* p, u64 value)
{
    store32(p, static_cast<u32>(value & 0xFFFFFFFFULL));
    store32(p + 4, static_cast<u32>(value >> 32));
}

void set_error(const char* text)
{
    usize index = 0;
    if (text != nullptr) {
        while (text[index] != '\0' && index + 1 < sizeof(g_error)) {
            g_error[index] = text[index];
            ++index;
        }
    }
    g_error[index] = '\0';
}

bool sectors_per_block(const Volume& volume, u32& count)
{
    const u32 sector_size =
        volume.device != nullptr ? volume.device->sector_size : 0;
    if (sector_size == 0 || BLOCK_SIZE % sector_size != 0) {
        return false;
    }
    count = BLOCK_SIZE / sector_size;
    return true;
}

bool read_block(Volume& volume, u64 block, void* buffer)
{
    u32 sectors = 0;
    if (buffer == nullptr || block >= volume.sb.total_blocks ||
        !sectors_per_block(volume, sectors)) {
        return false;
    }
    return block::read(*volume.device, block * sectors, sectors, buffer);
}

bool write_block(Volume& volume, u64 block, const void* buffer)
{
    u32 sectors = 0;
    if (!volume.writable || buffer == nullptr ||
        block >= volume.sb.total_blocks ||
        !sectors_per_block(volume, sectors)) {
        return false;
    }
    return block::write(*volume.device, block * sectors, sectors, buffer);
}

bool bitmap_bit(const Volume& volume, u64 block)
{
    if (block >= volume.sb.total_blocks ||
        block / 8 >= static_cast<u64>(volume.bitmap_bytes)) {
        return false;
    }
    return (volume.bitmap[block >> 3] &
            static_cast<u8>(1U << (block & 7))) != 0;
}

void set_bitmap_bit(Volume& volume, u64 block, bool free)
{
    if (block >= volume.sb.total_blocks ||
        block / 8 >= static_cast<u64>(volume.bitmap_bytes)) {
        return;
    }
    u8& byte = volume.bitmap[block >> 3];
    const u8 mask = static_cast<u8>(1U << (block & 7));
    if (free) {
        byte |= mask;
    } else {
        byte &= static_cast<u8>(~mask);
    }
}

bool flush_bitmap_block(Volume& volume, u64 block)
{
    const u64 byte_offset = block >> 3;
    const u64 bitmap_block =
        volume.sb.bitmap_start + byte_offset / BLOCK_SIZE;
    if (bitmap_block >= volume.sb.bitmap_start + volume.sb.bitmap_blocks) {
        return false;
    }
    return write_block(volume, bitmap_block,
                       volume.bitmap + (bitmap_block - volume.sb.bitmap_start) *
                                            BLOCK_SIZE);
}

bool write_superblock(Volume& volume)
{
    u8 block[BLOCK_SIZE];
    memset(block, 0, sizeof(block));
    memcpy(block, "CuFS\0\0\0\0", 8);
    store16(block + 8, 1);
    store16(block + 10, 1); // clean
    store32(block + 12, BLOCK_SIZE);
    store64(block + 16, volume.sb.total_blocks);
    store64(block + 24, volume.sb.free_blocks);
    store64(block + 32, volume.sb.root_inode);
    store64(block + 40, volume.sb.inode_table_start);
    store64(block + 48, volume.sb.inode_count);
    store64(block + 56, volume.sb.data_start);
    store64(block + 64, volume.sb.bitmap_start);
    store64(block + 72, volume.sb.bitmap_blocks);
    store64(block + 80, 0);
    store64(block + 88, 0);
    memcpy(block + 96, "CooperOS", 8);
    sha256::hash(block, 128, block + 128);
    return write_block(volume, 0, block);
}

bool parse_superblock(Volume& volume, const u8* raw)
{
    if (memcmp(raw, "CuFS\0\0\0\0", 8) != 0 || load16(raw + 8) != 1) {
        set_error("CuFS: bad superblock magic or version");
        return false;
    }
    if (load32(raw + 12) != BLOCK_SIZE) {
        set_error("CuFS: unsupported block size");
        return false;
    }
    u8 digest[sha256::DIGEST_SIZE];
    sha256::hash(raw, 128, digest);
    if (memcmp(digest, raw + 128, sha256::DIGEST_SIZE) != 0) {
        set_error("CuFS: superblock checksum mismatch");
        return false;
    }

    volume.sb.total_blocks = load64(raw + 16);
    volume.sb.free_blocks = load64(raw + 24);
    volume.sb.root_inode = load64(raw + 32);
    volume.sb.inode_table_start = load64(raw + 40);
    volume.sb.inode_count = load64(raw + 48);
    volume.sb.data_start = load64(raw + 56);
    volume.sb.bitmap_start = load64(raw + 64);
    volume.sb.bitmap_blocks = load64(raw + 72);

    if (volume.sb.root_inode != ROOT_INODE || volume.sb.inode_count == 0 ||
        volume.sb.bitmap_start != 1 || volume.sb.bitmap_blocks == 0 ||
        volume.sb.data_start <= volume.sb.inode_table_start ||
        volume.sb.data_start >= volume.sb.total_blocks) {
        set_error("CuFS: inconsistent superblock layout");
        return false;
    }
    return true;
}

void decode_inode(const u8* raw, Inode& inode)
{
    inode.mode = load16(raw + 0);
    inode.links = load16(raw + 2);
    inode.uid = load32(raw + 4);
    inode.gid = load32(raw + 8);
    inode.flags = load32(raw + 12);
    inode.size = load64(raw + 16);
    for (u32 index = 0; index < DIRECT_BLOCKS; ++index) {
        inode.direct[index] = load64(raw + 24 + index * 8);
    }
    inode.indirect = load64(raw + 104);
    inode.ctime = load32(raw + 112);
    inode.mtime = load32(raw + 116);
    inode.atime = load32(raw + 120);
}

void encode_inode(u8* raw, const Inode& inode)
{
    memset(raw, 0, INODE_SIZE);
    store16(raw + 0, static_cast<u16>(inode.mode));
    store16(raw + 2, static_cast<u16>(inode.links));
    store32(raw + 4, inode.uid);
    store32(raw + 8, inode.gid);
    store32(raw + 12, inode.flags);
    store64(raw + 16, inode.size);
    for (u32 index = 0; index < DIRECT_BLOCKS; ++index) {
        store64(raw + 24 + index * 8, inode.direct[index]);
    }
    store64(raw + 104, inode.indirect);
    store32(raw + 112, inode.ctime);
    store32(raw + 116, inode.mtime);
    store32(raw + 120, inode.atime);
    u32 sum = 0;
    for (u32 index = 0; index < 124; ++index) {
        sum += raw[index];
    }
    store32(raw + 124, sum);
}

u32 inode_type(const Inode& inode)
{
    return inode.mode & 0x0F;
}

bool read_inode(Volume& volume, u64 number, Inode& inode)
{
    if (number < ROOT_INODE || number > volume.sb.inode_count) {
        return false;
    }
    u8 block[BLOCK_SIZE];
    const u64 offset = volume.sb.inode_table_start * BLOCK_SIZE +
                       (number - ROOT_INODE) * INODE_SIZE;
    const u64 block_number = offset / BLOCK_SIZE;
    if (!read_block(volume, block_number, block)) {
        return false;
    }
    decode_inode(block + (offset % BLOCK_SIZE), inode);
    return true;
}

bool write_inode(Volume& volume, u64 number, const Inode& inode)
{
    if (!volume.writable || number < ROOT_INODE ||
        number > volume.sb.inode_count) {
        return false;
    }
    u8 block[BLOCK_SIZE];
    const u64 offset = volume.sb.inode_table_start * BLOCK_SIZE +
                       (number - ROOT_INODE) * INODE_SIZE;
    const u64 block_number = offset / BLOCK_SIZE;
    if (!read_block(volume, block_number, block)) {
        return false;
    }
    encode_inode(block + (offset % BLOCK_SIZE), inode);
    return write_block(volume, block_number, block);
}

u64 allocate_block(Volume& volume)
{
    if (!volume.writable || volume.sb.free_blocks == 0) {
        return 0;
    }
    u64 block = volume.allocation_hint;
    if (block < volume.sb.data_start || block >= volume.sb.total_blocks) {
        block = volume.sb.data_start;
    }
    for (u64 scanned = 0; scanned < volume.sb.total_blocks; ++scanned) {
        const u64 candidate =
            volume.sb.data_start +
            (block - volume.sb.data_start + scanned) %
                (volume.sb.total_blocks - volume.sb.data_start);
        if (bitmap_bit(volume, candidate)) {
            set_bitmap_bit(volume, candidate, false);
            --volume.sb.free_blocks;
            volume.allocation_hint = candidate + 1;
            if (!flush_bitmap_block(volume, candidate)) {
                set_bitmap_bit(volume, candidate, true);
                ++volume.sb.free_blocks;
                return 0;
            }
            u8 zero[BLOCK_SIZE];
            memset(zero, 0, sizeof(zero));
            if (!write_block(volume, candidate, zero)) {
                return 0;
            }
            return candidate;
        }
    }
    return 0;
}

void release_block(Volume& volume, u64 block)
{
    if (block < volume.sb.data_start || block >= volume.sb.total_blocks ||
        bitmap_bit(volume, block)) {
        return;
    }
    set_bitmap_bit(volume, block, true);
    ++volume.sb.free_blocks;
    (void)flush_bitmap_block(volume, block);
}

bool read_indirect(Volume& volume, u64 block, u32* table)
{
    u8 raw[BLOCK_SIZE];
    if (block == 0 || !read_block(volume, block, raw)) {
        return false;
    }
    for (u32 index = 0; index < INDIRECT_BLOCKS; ++index) {
        table[index] = load32(raw + index * 4);
    }
    return true;
}

bool write_indirect(Volume& volume, u64 block, const u32* table)
{
    u8 raw[BLOCK_SIZE];
    if (block == 0) {
        return false;
    }
    for (u32 index = 0; index < INDIRECT_BLOCKS; ++index) {
        store32(raw + index * 4, table[index]);
    }
    return write_block(volume, block, raw);
}

bool block_for_index(Volume& volume, Inode& inode, u32 index, bool allocate,
                     u64& block)
{
    block = 0;
    if (index < DIRECT_BLOCKS) {
        if (inode.direct[index] == 0 && allocate) {
            inode.direct[index] = allocate_block(volume);
        }
        block = inode.direct[index];
        return block != 0;
    }
    const u32 indirect_index = index - DIRECT_BLOCKS;
    if (indirect_index >= INDIRECT_BLOCKS) {
        return false;
    }
    if (inode.indirect == 0 && allocate) {
        inode.indirect = allocate_block(volume);
    }
    if (inode.indirect == 0) {
        return false;
    }
    u32 table[INDIRECT_BLOCKS];
    if (!read_indirect(volume, inode.indirect, table)) {
        return false;
    }
    if (table[indirect_index] == 0 && allocate) {
        const u64 allocated = allocate_block(volume);
        if (allocated == 0) {
            return false;
        }
        table[indirect_index] = static_cast<u32>(allocated);
        if (!write_indirect(volume, inode.indirect, table)) {
            release_block(volume, allocated);
            return false;
        }
    }
    block = table[indirect_index];
    return block != 0;
}

void free_inode_blocks(Volume& volume, Inode& inode)
{
    const u64 blocks =
        (inode.size + BLOCK_SIZE - 1) / BLOCK_SIZE;
    for (u64 index = 0; index < blocks; ++index) {
        u64 block = 0;
        if (block_for_index(volume, inode, static_cast<u32>(index), false,
                            block)) {
            release_block(volume, block);
        }
    }
    if (inode.indirect != 0) {
        release_block(volume, inode.indirect);
        inode.indirect = 0;
    }
    for (u32 index = 0; index < DIRECT_BLOCKS; ++index) {
        inode.direct[index] = 0;
    }
    inode.size = 0;
}

bool read_inode_data(Volume& volume, Inode& inode, u64 offset, u8* buffer,
                     usize bytes, usize& read)
{
    read = 0;
    if (offset >= inode.size || bytes == 0) {
        return offset <= inode.size;
    }
    u64 remaining = inode.size - offset;
    if (remaining < bytes) {
        bytes = static_cast<usize>(remaining);
    }
    while (read < bytes) {
        const u64 position = offset + read;
        const u32 index = static_cast<u32>(position / BLOCK_SIZE);
        const usize within = static_cast<usize>(position % BLOCK_SIZE);
        usize chunk = BLOCK_SIZE - within;
        if (chunk > bytes - read) {
            chunk = bytes - read;
        }
        u64 block = 0;
        if (!block_for_index(volume, inode, index, false, block)) {
            return false;
        }
        u8 raw[BLOCK_SIZE];
        if (!read_block(volume, block, raw)) {
            return false;
        }
        memcpy(buffer + read, raw + within, chunk);
        read += chunk;
    }
    return true;
}

bool write_inode_data(Volume& volume, u64 number, Inode& inode,
                      const u8* data, usize bytes)
{
    if (!volume.writable || bytes > MAX_DIRECTORY_BYTES) {
        return false;
    }
    const u64 needed = (bytes + BLOCK_SIZE - 1) / BLOCK_SIZE;
    const u64 old_blocks = (inode.size + BLOCK_SIZE - 1) / BLOCK_SIZE;
    for (u64 index = old_blocks; index < needed; ++index) {
        u64 block = 0;
        if (!block_for_index(volume, inode, static_cast<u32>(index), true,
                             block)) {
            return false;
        }
    }
    inode.size = bytes;
    for (u64 index = needed; index < old_blocks; ++index) {
        u64 block = 0;
        if (block_for_index(volume, inode, static_cast<u32>(index), false,
                            block)) {
            release_block(volume, block);
        }
        if (index < DIRECT_BLOCKS) {
            inode.direct[index] = 0;
        } else if (inode.indirect != 0) {
            u32 table[INDIRECT_BLOCKS];
            if (read_indirect(volume, inode.indirect, table)) {
                table[index - DIRECT_BLOCKS] = 0;
                (void)write_indirect(volume, inode.indirect, table);
            }
        }
    }
    if (needed == 0 && inode.indirect != 0) {
        release_block(volume, inode.indirect);
        inode.indirect = 0;
    }
    usize written = 0;
    while (written < bytes) {
        const u64 position = written;
        const u32 index = static_cast<u32>(position / BLOCK_SIZE);
        const usize within = static_cast<usize>(position % BLOCK_SIZE);
        usize chunk = BLOCK_SIZE - within;
        if (chunk > bytes - written) {
            chunk = bytes - written;
        }
        u64 block = 0;
        if (!block_for_index(volume, inode, index, true, block)) {
            return false;
        }
        u8 raw[BLOCK_SIZE];
        if (!read_block(volume, block, raw)) {
            return false;
        }
        memcpy(raw + within, data + written, chunk);
        if (!write_block(volume, block, raw)) {
            return false;
        }
        written += chunk;
    }
    return write_inode(volume, number, inode);
}

bool relative_path(const char* path, u32 volume_index, char* output,
                   usize capacity)
{
    if (path == nullptr || capacity < 2) {
        return false;
    }
    if (path[0] != '/') {
        usize length = strlen(path);
        if (length + 2 > capacity) {
            return false;
        }
        output[0] = '/';
        memcpy(output + 1, path, length + 1);
        return true;
    }
    if (memcmp(path, "/disk", 5) == 0) {
        u32 number = 0;
        usize index = 5;
        while (path[index] >= '0' && path[index] <= '9') {
            number = number * 10 + static_cast<u32>(path[index] - '0');
            ++index;
        }
        if (number != volume_index + 1 || number == 0) {
            return false;
        }
        if (path[index] == '\0') {
            memcpy(output, "/", 2);
            return true;
        }
        if (path[index] != '/') {
            return false;
        }
        usize length = strlen(path + index);
        if (length + 1 > capacity) {
            return false;
        }
        memcpy(output, path + index, length + 1);
        return true;
    }
    usize length = strlen(path);
    if (length + 1 > capacity) {
        return false;
    }
    memcpy(output, path, length + 1);
    return true;
}

bool next_component(const char*& cursor, char* name, usize capacity)
{
    if (*cursor == '/') {
        ++cursor;
    }
    if (*cursor == '\0') {
        return false;
    }
    usize length = 0;
    while (*cursor != '\0' && *cursor != '/') {
        if (length + 1 >= capacity) {
            return false;
        }
        name[length++] = *cursor++;
    }
    name[length] = '\0';
    return length != 0;
}

bool find_in_directory(Volume& volume, const Inode& directory, const char* name,
                       u64& inode_number, u32& type)
{
    if (inode_type(directory) != TYPE_DIR || directory.size == 0) {
        return false;
    }
    u8* data = static_cast<u8*>(heap::allocate(
        static_cast<usize>(directory.size)));
    if (data == nullptr) {
        return false;
    }
    usize read = 0;
    Inode copy = directory;
    bool ok = read_inode_data(volume, copy, 0, data,
                              static_cast<usize>(directory.size), read) &&
              read == directory.size;
    if (ok) {
        usize position = 0;
        while (position + 12 <= read) {
            const u8 name_length = data[position];
            if (name_length == 0) {
                break;
            }
            const usize record = (12 + name_length + 7) & ~static_cast<usize>(7);
            if (position + record > read || record < 12) {
                ok = false;
                break;
            }
            const char* entry_name =
                reinterpret_cast<const char*>(data + position + 12);
            usize index = 0;
            while (index < name_length && name[index] != '\0' &&
                   name[index] == entry_name[index]) {
                ++index;
            }
            if (index == name_length && name[index] == '\0') {
                inode_number = load64(data + position + 4);
                type = data[position + 1];
                heap::deallocate(data);
                return true;
            }
            position += record;
        }
    }
    heap::deallocate(data);
    return false;
}

bool lookup_inode(Volume& volume, const char* relative, u64& inode_number,
                  Inode& inode, char* leaf, usize leaf_capacity)
{
    inode_number = volume.sb.root_inode;
    if (!read_inode(volume, inode_number, inode)) {
        return false;
    }
    const char* cursor = relative;
    char name[256];
    bool first = true;
    while (next_component(cursor, name, sizeof(name))) {
        if (!first) {
            // The previous component must have been a directory.
            if (inode_type(inode) != TYPE_DIR) {
                return false;
            }
        }
        u64 child = 0;
        u32 type = 0;
        if (!find_in_directory(volume, inode, name, child, type)) {
            return false;
        }
        inode_number = child;
        if (!read_inode(volume, inode_number, inode)) {
            return false;
        }
        if (leaf != nullptr && leaf_capacity != 0) {
            usize length = strlen(name);
            if (length + 1 <= leaf_capacity) {
                memcpy(leaf, name, length + 1);
            }
        }
        first = false;
    }
    return true;
}

bool lookup_parent(Volume& volume, const char* relative, u64& parent_number,
                   Inode& parent, char* leaf, usize leaf_capacity)
{
    usize length = strlen(relative);
    if (length == 0 || length > MAX_PATH) {
        return false;
    }
    char copy[MAX_PATH];
    memcpy(copy, relative, length + 1);
    char* last = nullptr;
    for (usize index = 0; index < length; ++index) {
        if (copy[index] == '/') {
            last = copy + index;
        }
    }
    if (last == nullptr) {
        return false;
    }
    *last = '\0';
    const char* name = last + 1;
    if (name[0] == '\0' || strlen(name) + 1 > leaf_capacity) {
        return false;
    }
    memcpy(leaf, name, strlen(name) + 1);
    char parent_path[MAX_PATH];
    if (copy[0] == '\0') {
        parent_path[0] = '/';
        parent_path[1] = '\0';
    } else {
        usize parent_length = strlen(copy);
        memcpy(parent_path, copy, parent_length + 1);
    }
    Inode scratch;
    u64 ignored = 0;
    if (!lookup_inode(volume, parent_path, parent_number, parent, nullptr, 0)) {
        (void)scratch;
        (void)ignored;
        return false;
    }
    return inode_type(parent) == TYPE_DIR;
}

bool append_directory_entry(Volume& volume, u64 directory_number,
                            Inode& directory, const char* name, u32 type,
                            u64 inode_number)
{
    const usize name_length = strlen(name);
    if (name_length == 0 || name_length > 255) {
        return false;
    }
    const usize record = (12 + name_length + 7) & ~static_cast<usize>(7);
    const usize old_size = directory.size == 0
                               ? 0
                               : static_cast<usize>(directory.size);
    const usize new_size = old_size + record;
    if (new_size > MAX_DIRECTORY_BYTES) {
        return false;
    }
    u8* data = static_cast<u8*>(heap::allocate(new_size));
    if (data == nullptr) {
        return false;
    }
    memset(data, 0, new_size);
    u8* old = old_size == 0
                  ? nullptr
                  : static_cast<u8*>(heap::allocate(old_size));
    if (old_size != 0) {
        if (old == nullptr) {
            heap::deallocate(data);
            return false;
        }
        usize read = 0;
        Inode copy = directory;
        if (!read_inode_data(volume, copy, 0, old, old_size, read) ||
            read != old_size) {
            heap::deallocate(old);
            heap::deallocate(data);
            return false;
        }
        memcpy(data, old, old_size);
        heap::deallocate(old);
    }
    u8* entry = data + old_size;
    entry[0] = static_cast<u8>(name_length);
    entry[1] = static_cast<u8>(type);
    store16(entry + 2, 0);
    store64(entry + 4, inode_number);
    memcpy(entry + 12, name, name_length);
    const bool ok = write_inode_data(volume, directory_number, directory, data,
                                     new_size);
    heap::deallocate(data);
    return ok;
}

bool remove_directory_entry(Volume& volume, u64 directory_number,
                            Inode& directory, const char* name)
{
    const usize size = static_cast<usize>(directory.size);
    if (size == 0) {
        return false;
    }
    u8* data = static_cast<u8*>(heap::allocate(size));
    if (data == nullptr) {
        return false;
    }
    usize read = 0;
    Inode copy = directory;
    if (!read_inode_data(volume, copy, 0, data, size, read) || read != size) {
        heap::deallocate(data);
        return false;
    }
    usize position = 0;
    usize found = 0;
    usize found_size = 0;
    while (position + 12 <= size) {
        const u8 name_length = data[position];
        if (name_length == 0) {
            break;
        }
        const usize record = (12 + name_length + 7) & ~static_cast<usize>(7);
        if (position + record > size) {
            break;
        }
        const char* entry_name =
            reinterpret_cast<const char*>(data + position + 12);
        usize index = 0;
        while (index < name_length && name[index] != '\0' &&
               name[index] == entry_name[index]) {
            ++index;
        }
        if (index == name_length && name[index] == '\0') {
            found = position;
            found_size = record;
            break;
        }
        position += record;
    }
    if (found_size == 0) {
        heap::deallocate(data);
        return false;
    }
    if (found + found_size < size) {
        memmove(data + found, data + found + found_size,
                size - found - found_size);
    }
    const usize new_size = size - found_size;
    const bool ok = write_inode_data(volume, directory_number, directory, data,
                                     new_size);
    heap::deallocate(data);
    return ok;
}

u64 allocate_inode(Volume& volume)
{
    for (u64 number = ROOT_INODE + 1; number <= volume.sb.inode_count;
         ++number) {
        u8 block[BLOCK_SIZE];
        const u64 offset = volume.sb.inode_table_start * BLOCK_SIZE +
                           (number - ROOT_INODE) * INODE_SIZE;
        const u64 block_number = offset / BLOCK_SIZE;
        if (!read_block(volume, block_number, block)) {
            return 0;
        }
        const u8* record = block + (offset % BLOCK_SIZE);
        bool empty = true;
        for (u32 index = 0; index < INODE_SIZE; ++index) {
            if (record[index] != 0) {
                empty = false;
                break;
            }
        }
        if (empty) {
            return number;
        }
    }
    return 0;
}

bool format_entry(u32 volume_index, block::Device& device, const char* label)
{
    u32 sectors = 0;
    if (device.sector_count == 0 || device.sector_size == 0 ||
        BLOCK_SIZE % device.sector_size != 0) {
        set_error("CuFS: device sector size is not compatible");
        return false;
    }
    sectors = BLOCK_SIZE / device.sector_size;
    const u64 total_blocks = device.sector_count / sectors;
    if (total_blocks < 32) {
        set_error("CuFS: device is too small");
        return false;
    }

    Volume volume{};
    volume.device = &device;
    volume.writable = true;
    volume.sb.total_blocks = total_blocks;
    volume.sb.bitmap_start = 1;
    volume.sb.bitmap_blocks =
        ((total_blocks + 7) / 8 + BLOCK_SIZE - 1) / BLOCK_SIZE;
    volume.sb.inode_table_start = 1 + volume.sb.bitmap_blocks;
    volume.sb.inode_count = total_blocks / 16;
    if (volume.sb.inode_count < 256) {
        volume.sb.inode_count = 256;
    }
    volume.sb.inode_count =
        ((volume.sb.inode_count + BLOCK_SIZE / INODE_SIZE - 1) /
         (BLOCK_SIZE / INODE_SIZE)) *
        (BLOCK_SIZE / INODE_SIZE);
    const u64 table_blocks =
        (volume.sb.inode_count * INODE_SIZE + BLOCK_SIZE - 1) / BLOCK_SIZE;
    volume.sb.data_start = volume.sb.inode_table_start + table_blocks;
    if (volume.sb.data_start >= total_blocks) {
        set_error("CuFS: device has no data area");
        return false;
    }
    volume.sb.root_inode = ROOT_INODE;
    volume.sb.free_blocks = total_blocks - volume.sb.data_start;
    volume.bitmap_bytes =
        static_cast<usize>(volume.sb.bitmap_blocks * BLOCK_SIZE);
    volume.bitmap = static_cast<u8*>(heap::allocate(volume.bitmap_bytes));
    if (volume.bitmap == nullptr) {
        set_error("CuFS: out of memory for the bitmap");
        return false;
    }
    memset(volume.bitmap, 0xFF, volume.bitmap_bytes);
    for (u64 block = 0; block < volume.sb.data_start; ++block) {
        set_bitmap_bit(volume, block, false);
    }
    for (u64 bit = total_blocks; bit < volume.bitmap_bytes * 8; ++bit) {
        volume.bitmap[bit >> 3] &=
            static_cast<u8>(~(1U << (bit & 7)));
    }

    u8 zero[BLOCK_SIZE];
    memset(zero, 0, sizeof(zero));
    for (u64 block = volume.sb.bitmap_start;
         block < volume.sb.bitmap_start + volume.sb.bitmap_blocks; ++block) {
        if (!write_block(volume, block,
                         volume.bitmap +
                             (block - volume.sb.bitmap_start) * BLOCK_SIZE)) {
            heap::deallocate(volume.bitmap);
            set_error("CuFS: bitmap write failed");
            return false;
        }
    }
    for (u64 block = volume.sb.inode_table_start;
         block < volume.sb.data_start; ++block) {
        if (!write_block(volume, block, zero)) {
            heap::deallocate(volume.bitmap);
            set_error("CuFS: inode table write failed");
            return false;
        }
    }

    Inode root{};
    root.mode = (TYPE_DIR & 0x0F) | (0755 << 4);
    root.links = 2;
    root.size = 32;
    const u64 root_block = volume.sb.data_start;
    set_bitmap_bit(volume, root_block, false);
    if (volume.sb.free_blocks != 0) {
        --volume.sb.free_blocks;
    }
    root.direct[0] = root_block;
    u8 root_data[BLOCK_SIZE];
    memset(root_data, 0, sizeof(root_data));
    root_data[0] = 1;
    root_data[1] = TYPE_DIR;
    store64(root_data + 4, ROOT_INODE);
    root_data[12] = '.';
    root_data[16] = 2;
    root_data[17] = TYPE_DIR;
    store64(root_data + 20, ROOT_INODE);
    root_data[28] = '.';
    root_data[29] = '.';
    if (!write_block(volume, root_block, root_data) ||
        !write_inode(volume, ROOT_INODE, root) ||
        !write_superblock(volume)) {
        heap::deallocate(volume.bitmap);
        set_error("CuFS: metadata write failed");
        return false;
    }

    if (volume_index < MAX_VOLUMES) {
        g_volumes[volume_index] = volume;
        g_volumes[volume_index].used = true;
        usize name_length = device.name != nullptr ? strlen(device.name) : 0;
        if (name_length >= sizeof(g_volumes[volume_index].name)) {
            name_length = sizeof(g_volumes[volume_index].name) - 1;
        }
        if (name_length != 0) {
            memcpy(g_volumes[volume_index].name, device.name, name_length);
        }
        g_volumes[volume_index].name[name_length] = '\0';
        (void)label;
    } else {
        heap::deallocate(volume.bitmap);
    }
    return true;
}

} // namespace

bool initialize()
{
    for (u32 index = 0; index < MAX_VOLUMES; ++index) {
        if (!g_volumes[index].used) {
            continue;
        }
        if (g_volumes[index].bitmap != nullptr) {
            heap::deallocate(g_volumes[index].bitmap);
        }
        g_volumes[index] = Volume{};
    }
    g_error[0] = '\0';
    return true;
}

bool mount(block::Device& device, u32 volume_index)
{
    if (volume_index >= MAX_VOLUMES) {
        return false;
    }
    if (g_volumes[volume_index].used) {
        unmount(volume_index);
    }
    Volume volume{};
    volume.device = &device;
    volume.writable = device.writable;
    u8 raw[BLOCK_SIZE];
    u32 sectors = 0;
    if (device.sector_size == 0 ||
        BLOCK_SIZE % device.sector_size != 0) {
        return false;
    }
    sectors = BLOCK_SIZE / device.sector_size;
    if (device.sector_count < sectors ||
        !block::read(device, 0, sectors, raw) ||
        !parse_superblock(volume, raw)) {
        return false;
    }
    if (volume.sb.total_blocks > device.sector_count / sectors) {
        set_error("CuFS: volume is larger than the device");
        return false;
    }
    volume.bitmap_bytes =
        static_cast<usize>(volume.sb.bitmap_blocks * BLOCK_SIZE);
    if (volume.bitmap_bytes == 0 || volume.bitmap_bytes > MAX_BITMAP_BYTES) {
        set_error("CuFS: bitmap size is not supported");
        return false;
    }
    volume.bitmap = static_cast<u8*>(heap::allocate(volume.bitmap_bytes));
    if (volume.bitmap == nullptr) {
        set_error("CuFS: out of memory for the bitmap");
        return false;
    }
    for (u64 block = 0; block < volume.sb.bitmap_blocks; ++block) {
        if (!block::read(device, (volume.sb.bitmap_start + block) * sectors,
                         sectors,
                         volume.bitmap + block * BLOCK_SIZE)) {
            heap::deallocate(volume.bitmap);
            set_error("CuFS: bitmap read failed");
            return false;
        }
    }
    Inode root{};
    if (!read_inode(volume, ROOT_INODE, root) ||
        inode_type(root) != TYPE_DIR) {
        heap::deallocate(volume.bitmap);
        set_error("CuFS: root inode is not a directory");
        return false;
    }
    // The bitmap read path above uses read_inode(), which expects
    // volume.sb to be populated; it is, so only the slot remains.
    g_volumes[volume_index] = volume;
    g_volumes[volume_index].used = true;
    g_volumes[volume_index].allocation_hint = volume.sb.data_start;
    usize name_length = device.name != nullptr ? strlen(device.name) : 0;
    if (name_length >= sizeof(g_volumes[volume_index].name)) {
        name_length = sizeof(g_volumes[volume_index].name) - 1;
    }
    if (name_length != 0) {
        memcpy(g_volumes[volume_index].name, device.name, name_length);
    }
    g_volumes[volume_index].name[name_length] = '\0';
    return true;
}

void unmount(u32 volume_index)
{
    if (volume_index >= MAX_VOLUMES) {
        return;
    }
    if (g_volumes[volume_index].bitmap != nullptr) {
        heap::deallocate(g_volumes[volume_index].bitmap);
    }
    g_volumes[volume_index] = Volume{};
}

bool volume_writable(u32 volume_index)
{
    return volume_index < MAX_VOLUMES && g_volumes[volume_index].used &&
           g_volumes[volume_index].writable;
}

bool mounted(u32 volume_index)
{
    return volume_index < MAX_VOLUMES && g_volumes[volume_index].used;
}

const char* device_name(u32 volume_index)
{
    if (!mounted(volume_index)) {
        return "none";
    }
    return g_volumes[volume_index].name;
}

bool format(block::Device& device, u32 volume_index)
{
    return format_entry(volume_index, device, "CooperOS");
}

const char* last_error()
{
    return g_error[0] != '\0' ? g_error : "CuFS: operation failed";
}

bool list(const char* path, fs::ListCallback callback, void* context)
{
    if (path == nullptr || callback == nullptr) {
        return false;
    }
    char relative[MAX_PATH];
    for (u32 index = 0; index < MAX_VOLUMES; ++index) {
        if (!mounted(index) || !relative_path(path, index, relative,
                                              sizeof(relative))) {
            continue;
        }
        Volume& volume = g_volumes[index];
        u64 inode_number = 0;
        Inode inode{};
        if (!lookup_inode(volume, relative, inode_number, inode, nullptr, 0) ||
            inode_type(inode) != TYPE_DIR) {
            return false;
        }
        if (inode.size == 0) {
            return true;
        }
        if (inode.size > MAX_DIRECTORY_BYTES) {
            return false;
        }
        u8* data = static_cast<u8*>(heap::allocate(
            static_cast<usize>(inode.size)));
        if (data == nullptr) {
            return false;
        }
        usize read = 0;
        Inode copy = inode;
        if (!read_inode_data(volume, copy, 0, data,
                             static_cast<usize>(inode.size), read) ||
            read != inode.size) {
            heap::deallocate(data);
            return false;
        }
        usize position = 0;
        while (position + 12 <= read) {
            const u8 name_length = data[position];
            if (name_length == 0) {
                break;
            }
            const usize record = (12 + name_length + 7) & ~static_cast<usize>(7);
            if (name_length > fs::MAX_NAME_LENGTH ||
                position + record > read) {
                break;
            }
            const char* name =
                reinterpret_cast<const char*>(data + position + 12);
            if (!(name_length == 1 && name[0] == '.') &&
                !(name_length == 2 && name[0] == '.' && name[1] == '.')) {
                fs::Entry entry{};
                memcpy(entry.name, name, name_length);
                entry.name[name_length] = '\0';
                entry.directory = data[position + 1] == TYPE_DIR;
                entry.first_cluster =
                    static_cast<u32>(load64(data + position + 4));
                entry.volume = index;
                if (!entry.directory) {
                    Inode child{};
                    if (read_inode(volume, entry.first_cluster, child)) {
                        entry.size = static_cast<u32>(child.size);
                    }
                }
                if (!callback(entry, context)) {
                    heap::deallocate(data);
                    return true;
                }
            }
            position += record;
        }
        heap::deallocate(data);
        return true;
    }
    return false;
}

bool lookup(const char* path, fs::Entry& entry, fs::Location* location)
{
    if (path == nullptr) {
        return false;
    }
    char relative[MAX_PATH];
    for (u32 index = 0; index < MAX_VOLUMES; ++index) {
        if (!mounted(index) || !relative_path(path, index, relative,
                                              sizeof(relative))) {
            continue;
        }
        Volume& volume = g_volumes[index];
        u64 inode_number = 0;
        Inode inode{};
        char leaf[256];
        leaf[0] = '\0';
        if (!lookup_inode(volume, relative, inode_number, inode, leaf,
                          sizeof(leaf))) {
            return false;
        }
        usize leaf_length = strlen(leaf);
        if (leaf_length == 0) {
            memcpy(leaf, "disk", 5);
            leaf_length = 4;
        }
        memset(&entry, 0, sizeof(entry));
        memcpy(entry.name, leaf, leaf_length + 1);
        entry.directory = inode_type(inode) == TYPE_DIR;
        entry.size = entry.directory ? 0 : static_cast<u32>(inode.size);
        entry.first_cluster = static_cast<u32>(inode_number);
        entry.volume = index;
        if (location != nullptr) {
            location->first = static_cast<u32>(inode_number);
            location->second = 0;
            location->third = 0;
        }
        return true;
    }
    return false;
}

bool read_at(const fs::Entry& entry, usize offset, void* buffer, usize bytes,
             usize& read)
{
    read = 0;
    if (buffer == nullptr || entry.volume >= MAX_VOLUMES ||
        !mounted(entry.volume)) {
        return false;
    }
    Volume& volume = g_volumes[entry.volume];
    Inode inode{};
    if (!read_inode(volume, entry.first_cluster, inode)) {
        return false;
    }
    return read_inode_data(volume, inode, offset, static_cast<u8*>(buffer),
                           bytes, read);
}

bool store_inode_range(Volume& volume, Inode& inode, u64 offset,
                          const u8* data, usize bytes)
{
    usize done = 0;
    while (done < bytes) {
        const u64 position = offset + done;
        const u32 index = static_cast<u32>(position / BLOCK_SIZE);
        const usize within = static_cast<usize>(position % BLOCK_SIZE);
        usize chunk = BLOCK_SIZE - within;
        if (chunk > bytes - done) {
            chunk = bytes - done;
        }
        u64 block = 0;
        if (!block_for_index(volume, inode, index, true, block)) {
            return false;
        }
        u8 raw[BLOCK_SIZE];
        if (!read_block(volume, block, raw)) {
            return false;
        }
        memcpy(raw + within, data + done, chunk);
        if (!write_block(volume, block, raw)) {
            return false;
        }
        done += chunk;
    }
    return true;
}

bool zero_inode_range(Volume& volume, Inode& inode, u64 begin, u64 end)
{
    u8 zeros[256];
    memset(zeros, 0, sizeof(zeros));
    u64 position = begin;
    while (position < end) {
        u64 chunk = end - position;
        if (chunk > sizeof(zeros)) {
            chunk = sizeof(zeros);
        }
        if (!store_inode_range(volume, inode, position, zeros,
                              static_cast<usize>(chunk))) {
            return false;
        }
        position += chunk;
    }
    return true;
}

bool write_at(fs::Entry& entry, const fs::Location& location, usize offset,
              const void* buffer, usize bytes, usize& written)
{
    written = 0;
    if (!volume_writable(entry.volume) || buffer == nullptr) {
        return false;
    }
    Volume& volume = g_volumes[entry.volume];
    Inode inode{};
    if (!read_inode(volume, location.first, inode) ||
        inode_type(inode) != TYPE_FILE) {
        return false;
    }
    const u64 required = static_cast<u64>(offset) + bytes;
    if (required > (DIRECT_BLOCKS + INDIRECT_BLOCKS) * static_cast<u64>(
                       BLOCK_SIZE)) {
        return false;
    }
    const u64 old_size = inode.size;
    if (required > inode.size) {
        inode.size = required;
        for (u64 index = (old_size + BLOCK_SIZE - 1) / BLOCK_SIZE;
             index < (required + BLOCK_SIZE - 1) / BLOCK_SIZE; ++index) {
            u64 block = 0;
            if (!block_for_index(volume, inode, static_cast<u32>(index), true,
                                 block)) {
                inode.size = old_size;
                return false;
            }
        }
    }
    if (offset > old_size && !zero_inode_range(volume, inode, old_size,
                                               offset)) {
        return false;
    }
    if (!store_inode_range(volume, inode, offset,
                           static_cast<const u8*>(buffer), bytes)) {
        return false;
    }
    const usize done = bytes;
    inode.mtime += 1;
    if (!write_inode(volume, location.first, inode) ||
        !write_superblock(volume)) {
        return false;
    }
    entry.size = static_cast<u32>(inode.size);
    written = done;
    return true;
}

bool truncate(fs::Entry& entry, const fs::Location& location, usize size)
{
    if (!volume_writable(entry.volume)) {
        return false;
    }
    Volume& volume = g_volumes[entry.volume];
    Inode inode{};
    if (!read_inode(volume, location.first, inode) ||
        inode_type(inode) != TYPE_FILE) {
        return false;
    }
    if (size > inode.size) {
        const u64 old_size = inode.size;
        inode.size = size;
        for (u64 index = (old_size + BLOCK_SIZE - 1) / BLOCK_SIZE;
             index < (static_cast<u64>(size) + BLOCK_SIZE - 1) / BLOCK_SIZE;
             ++index) {
            u64 block = 0;
            if (!block_for_index(volume, inode, static_cast<u32>(index), true,
                                 block)) {
                inode.size = old_size;
                return false;
            }
        }
        if (!zero_inode_range(volume, inode, old_size, size)) {
            inode.size = old_size;
            return false;
        }
    } else if (size < inode.size) {
        const u64 old_blocks = (inode.size + BLOCK_SIZE - 1) / BLOCK_SIZE;
        const u64 new_blocks = (static_cast<u64>(size) + BLOCK_SIZE - 1) /
                               BLOCK_SIZE;
        for (u64 index = new_blocks; index < old_blocks; ++index) {
            u64 block = 0;
            if (block_for_index(volume, inode, static_cast<u32>(index), false,
                                block)) {
                release_block(volume, block);
            }
            if (index < DIRECT_BLOCKS) {
                inode.direct[index] = 0;
            } else if (inode.indirect != 0) {
                u32 table[INDIRECT_BLOCKS];
                if (read_indirect(volume, inode.indirect, table)) {
                    table[index - DIRECT_BLOCKS] = 0;
                    (void)write_indirect(volume, inode.indirect, table);
                }
            }
        }
        inode.size = size;
    }
    if (!write_inode(volume, location.first, inode) ||
        !write_superblock(volume)) {
        return false;
    }
    entry.size = static_cast<u32>(inode.size);
    return true;
}

bool create_file(const char* path)
{
    if (path == nullptr) {
        return false;
    }
    char relative[MAX_PATH];
    for (u32 index = 0; index < MAX_VOLUMES; ++index) {
        if (!mounted(index) ||
            !relative_path(path, index, relative, sizeof(relative))) {
            continue;
        }
        Volume& volume = g_volumes[index];
        u64 parent_number = 0;
        Inode parent{};
        char leaf[256];
        if (!lookup_parent(volume, relative, parent_number, parent, leaf,
                           sizeof(leaf))) {
            return false;
        }
        u64 existing = 0;
        u32 existing_type = 0;
        if (find_in_directory(volume, parent, leaf, existing, existing_type)) {
            return false;
        }
        const u64 number = allocate_inode(volume);
        if (number == 0) {
            return false;
        }
        Inode inode{};
        inode.mode = TYPE_FILE | (0644 << 4);
        inode.links = 1;
        inode.ctime = 1;
        inode.mtime = 1;
        inode.atime = 1;
        if (!write_inode(volume, number, inode) ||
            !append_directory_entry(volume, parent_number, parent, leaf,
                                    TYPE_FILE, number)) {
            Inode empty{};
            (void)write_inode(volume, number, empty);
            return false;
        }
        (void)write_superblock(volume);
        return true;
    }
    return false;
}

bool make_directory(const char* path)
{
    if (path == nullptr) {
        return false;
    }
    char relative[MAX_PATH];
    for (u32 index = 0; index < MAX_VOLUMES; ++index) {
        if (!mounted(index) ||
            !relative_path(path, index, relative, sizeof(relative))) {
            continue;
        }
        Volume& volume = g_volumes[index];
        u64 parent_number = 0;
        Inode parent{};
        char leaf[256];
        if (!lookup_parent(volume, relative, parent_number, parent, leaf,
                           sizeof(leaf))) {
            return false;
        }
        u64 existing = 0;
        u32 existing_type = 0;
        if (find_in_directory(volume, parent, leaf, existing, existing_type)) {
            return false;
        }
        const u64 number = allocate_inode(volume);
        if (number == 0) {
            return false;
        }

        u8 entries[32];
        memset(entries, 0, sizeof(entries));
        entries[0] = 1;
        entries[1] = TYPE_DIR;
        store64(entries + 4, number);
        entries[12] = '.';
        entries[16] = 2;
        entries[17] = TYPE_DIR;
        store64(entries + 20, parent_number);
        memcpy(entries + 28, "..", 2);

        Inode inode{};
        inode.mode = TYPE_DIR | (0755 << 4);
        inode.links = 2;
        inode.ctime = 1;
        inode.mtime = 1;
        inode.atime = 1;
        if (!write_inode(volume, number, inode) ||
            !write_inode_data(volume, number, inode, entries,
                              sizeof(entries))) {
            Inode empty{};
            (void)write_inode(volume, number, empty);
            return false;
        }
        if (!append_directory_entry(volume, parent_number, parent, leaf,
                                    TYPE_DIR, number)) {
            Inode empty{};
            free_inode_blocks(volume, inode);
            (void)write_inode(volume, number, empty);
            return false;
        }
        ++parent.links;
        (void)write_inode(volume, parent_number, parent);
        (void)write_superblock(volume);
        return true;
    }
    return false;
}

bool remove_generic(const char* path, bool directory)
{
    if (path == nullptr) {
        return false;
    }
    char relative[MAX_PATH];
    for (u32 index = 0; index < MAX_VOLUMES; ++index) {
        if (!mounted(index) ||
            !relative_path(path, index, relative, sizeof(relative))) {
            continue;
        }
        Volume& volume = g_volumes[index];
        if (!volume.writable) {
            return false;
        }
        u64 parent_number = 0;
        Inode parent{};
        char leaf[256];
        if (!lookup_parent(volume, relative, parent_number, parent, leaf,
                           sizeof(leaf))) {
            return false;
        }
        u64 number = 0;
        u32 type = 0;
        if (!find_in_directory(volume, parent, leaf, number, type)) {
            return false;
        }
        Inode inode{};
        if (!read_inode(volume, number, inode)) {
            return false;
        }
        const bool is_directory = inode_type(inode) == TYPE_DIR;
        if (is_directory != directory) {
            return false;
        }
        if (is_directory) {
            if (inode.size > MAX_DIRECTORY_BYTES) {
                return false;
            }
            if (inode.size != 0) {
                u8* data = static_cast<u8*>(heap::allocate(
                    static_cast<usize>(inode.size)));
                if (data == nullptr) {
                    return false;
                }
                usize read = 0;
                Inode copy = inode;
                if (!read_inode_data(volume, copy, 0, data,
                                     static_cast<usize>(inode.size), read) ||
                    read != inode.size) {
                    heap::deallocate(data);
                    return false;
                }
                usize position = 0;
                while (position + 12 <= read) {
                    const u8 name_length = data[position];
                    if (name_length == 0) {
                        break;
                    }
                    const usize record =
                        (12 + name_length + 7) & ~static_cast<usize>(7);
                    if (position + record > read) {
                        break;
                    }
                    const char* name =
                        reinterpret_cast<const char*>(data + position + 12);
                    const bool dot =
                        name_length == 1 && name[0] == '.';
                    const bool dotdot =
                        name_length == 2 && name[0] == '.' &&
                        name[1] == '.';
                    if (!dot && !dotdot) {
                        heap::deallocate(data);
                        set_error("CuFS: directory is not empty");
                        return false;
                    }
                    position += record;
                }
                heap::deallocate(data);
            }
        }
        if (!remove_directory_entry(volume, parent_number, parent, leaf)) {
            return false;
        }
        if (is_directory && parent.links != 0) {
            --parent.links;
            (void)write_inode(volume, parent_number, parent);
        }
        free_inode_blocks(volume, inode);
        Inode empty{};
        (void)write_inode(volume, number, empty);
        (void)write_superblock(volume);
        return true;
    }
    return false;
}

bool remove_file(const char* path)
{
    return remove_generic(path, false);
}

bool remove_directory(const char* path)
{
    return remove_generic(path, true);
}

bool rename(const char* from, const char* to)
{
    (void)from;
    (void)to;
    // Renaming across CuFS directories requires moving the directory entry
    // and updating '..'; the shell's Copy+Remove path already provides the
    // same result, so the driver keeps rename conservative.
    set_error("CuFS: rename is not supported");
    return false;
}

} // namespace cufs
} // namespace cu
