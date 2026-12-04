#include "fat32.hpp"
#include "heap.hpp"
#include "lib.hpp"
#include "types.hpp"

namespace cu {
namespace fat32 {

namespace {

constexpr u32 MAX_CLUSTER_BYTES = 32768;
// The driver keeps the entire FAT in the kernel heap, so the formatter must
// not produce a FAT larger than this. Without it, a multi-gigabyte disk picks
// 512-byte clusters and needs a FAT larger than the 64 MiB heap itself. At the
// maximum 32 KiB cluster size this budget supports volumes up to ~64 GiB.
constexpr u64 FAT_ALLOCATION_LIMIT = 8ULL * 1024 * 1024;
constexpr u32 DIR_ENTRY_SIZE = 32;
constexpr u32 MAX_LFN_ENTRIES = 20;
constexpr u32 LFN_CHARS = 13;
constexpr u32 ATTR_VOLUME_ID = 0x08;
constexpr u32 ATTR_DIRECTORY = 0x10;
constexpr u32 ATTR_ARCHIVE = 0x20;
constexpr u32 ATTR_LFN = 0x0F;
constexpr u32 FAT_END_OF_CHAIN = 0x0FFFFFFF;
constexpr u32 FAT_END_OF_CHAIN_MIN = 0x0FFFFFF8;
constexpr u32 FAT_BAD_CLUSTER = 0x0FFFFFF7;
constexpr u32 FAT_FREE = 0;
constexpr u32 PARTITION_START_LBA = 2048;
constexpr u32 RESERVED_SECTORS = 32;
constexpr u32 FAT_COUNT = 2;

struct Volume {
    block::Device* device;
    u32 partition_lba;
    u32 total_sectors;
    u32 sectors_per_cluster;
    u32 bytes_per_cluster;
    u32 reserved_sectors;
    u32 fat_count;
    u32 fat_size;
    u32 fat_lba;
    u32 data_lba;
    u32 root_cluster;
    u32 cluster_count;
    u32* fat;
    u32 fat_entries;
    u32 free_clusters;
    u32 next_free;
    bool fsinfo_present;
    bool fsinfo_dirty;
    bool active;
};

Volume g_volumes[MAX_VOLUMES];
Volume* g_volume_ptr = nullptr;
u32 g_current_volume = 0;
// The driver is single-threaded; path parsing and Entry.volume select the
// active slot and the existing helpers operate on it.
#define g_volume (*g_volume_ptr)

u8 g_cluster[MAX_CLUSTER_BYTES];
u8 g_sector[block::SECTOR_SIZE];

const char* g_error = "no error";

bool focus_volume(u32 index)
{
    if (index >= MAX_VOLUMES) {
        return false;
    }
    g_current_volume = index;
    g_volume_ptr = &g_volumes[index];
    return true;
}

bool select_volume(u32 index)
{
    return focus_volume(index) && g_volumes[index].active;
}

void unmount_current()
{
    if (g_volume.fat != nullptr) {
        heap::deallocate(g_volume.fat);
    }
    g_volume.fat = nullptr;
    g_volume.device = nullptr;
    g_volume.free_clusters = 0;
    g_volume.next_free = 0;
    g_volume.fsinfo_present = false;
    g_volume.fsinfo_dirty = false;
    g_volume.active = false;
}

bool fail(const char* reason)
{
    g_error = reason;
    return false;
}

struct WalkEntry {
    u8 data[DIR_ENTRY_SIZE];
    u32 ordinal;
    char name[MAX_NAME_LENGTH + 1];
    bool has_lfn;
    u8 lfn_count;
    u8 short_name[11];
};

struct LfnState {
    bool active;
    u8 next_sequence;
    u8 count;
    u8 checksum;
    u16 chars[MAX_LFN_ENTRIES * LFN_CHARS];
};

struct EntryLocation {
    u32 ordinal;
    u8 lfn_count;
};

char upper_ascii(char value)
{
    if (value >= 'a' && value <= 'z') {
        return static_cast<char>(value - ('a' - 'A'));
    }
    return value;
}

bool names_equal(const char* left, const char* right)
{
    while (*left != '\0' && *right != '\0') {
        if (upper_ascii(*left) != upper_ascii(*right)) {
            return false;
        }
        ++left;
        ++right;
    }
    return *left == '\0' && *right == '\0';
}

bool parse_disk_path(const char* path, const char*& remainder)
{
    if (path == nullptr) {
        return false;
    }
    const char* cursor = path;
    while (*cursor == '/') {
        ++cursor;
    }
    const char* prefix = "DISK";
    for (usize index = 0; index < 4; ++index) {
        if (cursor[index] == '\0' ||
            upper_ascii(cursor[index]) != prefix[index]) {
            return false;
        }
    }
    cursor += 4;
    if (*cursor < '0' || *cursor > '9') {
        return false;
    }
    u32 number = 0;
    while (*cursor >= '0' && *cursor <= '9') {
        number = number * 10 + static_cast<u32>(*cursor - '0');
        if (number > MAX_VOLUMES) {
            return false;
        }
        ++cursor;
    }
    if (number == 0 || (*cursor != '\0' && *cursor != '/')) {
        return false;
    }
    if (!select_volume(number - 1)) {
        return false;
    }
    while (*cursor == '/') {
        ++cursor;
    }
    remainder = cursor;
    return true;
}

bool valid_cluster(u32 cluster)
{
    return g_volume.active && cluster >= 2 &&
           cluster < g_volume.cluster_count + 2;
}

u32 cluster_lba(u32 cluster)
{
    return g_volume.data_lba +
           (cluster - 2) * g_volume.sectors_per_cluster;
}

bool read_cluster(u32 cluster, void* buffer)
{
    if (!valid_cluster(cluster)) {
        return false;
    }
    return block::read(*g_volume.device, cluster_lba(cluster),
                       g_volume.sectors_per_cluster, buffer);
}

bool write_cluster(u32 cluster, const void* buffer)
{
    if (!valid_cluster(cluster)) {
        return false;
    }
    return block::write(*g_volume.device, cluster_lba(cluster),
                        g_volume.sectors_per_cluster, buffer);
}

u32 fat_get(u32 cluster)
{
    if (cluster >= g_volume.fat_entries) {
        return FAT_END_OF_CHAIN;
    }
    return g_volume.fat[cluster] & 0x0FFFFFFF;
}

bool fat_set(u32 cluster, u32 value)
{
    if (cluster >= g_volume.fat_entries) {
        return false;
    }
    g_volume.fat[cluster] =
        (g_volume.fat[cluster] & 0xF0000000U) | (value & 0x0FFFFFFF);
    const u32 sector_index = cluster / 128;
    const u8* sector_data =
        reinterpret_cast<const u8*>(g_volume.fat) + sector_index * 512;
    for (u32 copy = 0; copy < g_volume.fat_count; ++copy) {
        if (!block::write(*g_volume.device,
                          g_volume.fat_lba + copy * g_volume.fat_size +
                              sector_index,
                          1, sector_data)) {
            return false;
        }
    }
    return true;
}

bool is_end_of_chain(u32 value)
{
    return value >= FAT_END_OF_CHAIN_MIN;
}

bool next_cluster(u32 cluster, u32& next)
{
    next = fat_get(cluster);
    if (next == FAT_FREE || next == FAT_BAD_CLUSTER ||
        next > g_volume.cluster_count + 1) {
        return false;
    }
    return true;
}

bool zero_cluster(u32 cluster)
{
    memset(g_cluster, 0, g_volume.bytes_per_cluster);
    return write_cluster(cluster, g_cluster);
}

bool allocate_cluster(u32& cluster)
{
    for (u32 candidate = 2; candidate < g_volume.cluster_count + 2;
         ++candidate) {
        if (fat_get(candidate) == FAT_FREE) {
            if (!fat_set(candidate, FAT_END_OF_CHAIN)) {
                return false;
            }
            if (!zero_cluster(candidate)) {
                return false;
            }
            if (g_volume.free_clusters != 0) {
                --g_volume.free_clusters;
            }
            g_volume.next_free = candidate + 1;
            g_volume.fsinfo_dirty = true;
            cluster = candidate;
            return true;
        }
    }
    return false;
}

bool free_chain(u32 cluster)
{
    u32 guard = 0;
    while (valid_cluster(cluster) && guard++ <= g_volume.cluster_count) {
        const u32 next = fat_get(cluster);
        if (!fat_set(cluster, FAT_FREE)) {
            return false;
        }
        ++g_volume.free_clusters;
        if (g_volume.next_free == 0 || cluster < g_volume.next_free) {
            g_volume.next_free = cluster;
        }
        g_volume.fsinfo_dirty = true;
        if (is_end_of_chain(next)) {
            return true;
        }
        cluster = next;
    }
    return false;
}

bool valid_fat32_boot(const u8* boot);

bool has_fsinfo_signatures(const u8* sector)
{
    return sector[0] == 0x52 && sector[1] == 0x52 && sector[2] == 0x61 &&
           sector[3] == 0x41 && sector[484] == 0x72 && sector[485] == 0x72 &&
           sector[486] == 0x41 && sector[487] == 0x61;
}

bool write_fsinfo()
{
    if (!g_volume.active) {
        return false;
    }
    if (!g_volume.fsinfo_present) {
        return true;
    }
    u8 fsinfo[block::SECTOR_SIZE];
    memset(fsinfo, 0, sizeof(fsinfo));
    fsinfo[0] = 0x52; // 'R'
    fsinfo[1] = 0x52; // 'R'
    fsinfo[2] = 0x61; // 'a'
    fsinfo[3] = 0x41; // 'A'
    fsinfo[484] = 0x72;
    fsinfo[485] = 0x72;
    fsinfo[486] = 0x41;
    fsinfo[487] = 0x61;
    const u32 free_count = g_volume.free_clusters;
    const u32 next_free = g_volume.next_free;
    fsinfo[488] = static_cast<u8>(free_count & 0xFF);
    fsinfo[489] = static_cast<u8>((free_count >> 8) & 0xFF);
    fsinfo[490] = static_cast<u8>((free_count >> 16) & 0xFF);
    fsinfo[491] = static_cast<u8>((free_count >> 24) & 0xFF);
    fsinfo[492] = static_cast<u8>(next_free & 0xFF);
    fsinfo[493] = static_cast<u8>((next_free >> 8) & 0xFF);
    fsinfo[494] = static_cast<u8>((next_free >> 16) & 0xFF);
    fsinfo[495] = static_cast<u8>((next_free >> 24) & 0xFF);
    fsinfo[510] = 0x55;
    fsinfo[511] = 0xAA;
    if (!block::write(*g_volume.device, g_volume.partition_lba + 1, 1,
                      fsinfo)) {
        return false;
    }
    // The backup FSInfo lives at sector 7 only when a backup boot sector is
    // present at sector 6; do not create one on a volume that lacks it.
    u8 backup_boot[block::SECTOR_SIZE];
    if (block::read(*g_volume.device, g_volume.partition_lba + 6, 1,
                    backup_boot) &&
        valid_fat32_boot(backup_boot)) {
        if (!block::write(*g_volume.device, g_volume.partition_lba + 7, 1,
                          fsinfo)) {
            return false;
        }
    }
    return true;
}

u8 short_name_checksum(const u8* name)
{
    u8 sum = 0;
    for (u32 index = 0; index < 11; ++index) {
        sum = static_cast<u8>(((sum & 1U) != 0 ? 0x80U : 0U) +
                              (sum >> 1) + name[index]);
    }
    return sum;
}

void short_name_display(const u8* name, char* output)
{
    usize length = 0;
    for (u32 index = 0; index < 8; ++index) {
        if (name[index] == ' ') {
            break;
        }
        output[length++] = static_cast<char>(name[index]);
    }
    bool has_extension = false;
    for (u32 index = 8; index < 11; ++index) {
        if (name[index] != ' ') {
            has_extension = true;
            break;
        }
    }
    if (has_extension) {
        output[length++] = '.';
        for (u32 index = 8; index < 11; ++index) {
            if (name[index] == ' ') {
                break;
            }
            output[length++] = static_cast<char>(name[index]);
        }
    }
    output[length] = '\0';
}

bool valid_short_character(u8 value)
{
    if (value >= 'A' && value <= 'Z') {
        return true;
    }
    if (value >= '0' && value <= '9') {
        return true;
    }
    const char* extra = "$%'-_@~`!(){}^#&";
    for (const char* cursor = extra; *cursor != '\0'; ++cursor) {
        if (value == static_cast<u8>(*cursor)) {
            return true;
        }
    }
    return false;
}

bool short_exists(u32 directory_cluster, const u8* short_name);

bool make_short_name(u32 directory_cluster, const char* name, u8* output)
{
    char base[9];
    char extension[4];
    usize base_length = 0;
    usize extension_length = 0;
    const char* dot = nullptr;
    for (const char* cursor = name; *cursor != '\0'; ++cursor) {
        if (*cursor == '.') {
            dot = cursor;
        }
    }

    const usize name_length = strlen(name);
    const usize base_source_length =
        dot == nullptr ? name_length
                       : static_cast<usize>(dot - name);
    for (usize index = 0;
         index < base_source_length && base_length < 8; ++index) {
        const u8 value = static_cast<u8>(upper_ascii(name[index]));
        if (valid_short_character(value)) {
            base[base_length++] = static_cast<char>(value);
        }
    }
    base[base_length] = '\0';

    if (dot != nullptr) {
        for (const char* cursor = dot + 1; *cursor != '\0' &&
                                           extension_length < 3;
             ++cursor) {
            const u8 value = static_cast<u8>(upper_ascii(*cursor));
            if (valid_short_character(value)) {
                extension[extension_length++] = static_cast<char>(value);
            }
        }
    }
    extension[extension_length] = '\0';

    if (base_length == 0) {
        base[base_length++] = 'F';
        base[base_length++] = 'I';
        base[base_length++] = 'L';
        base[base_length++] = 'E';
        base[base_length] = '\0';
    }

    const bool direct_short =
        base_source_length <= 8 && extension_length <= 3 &&
        base_length == base_source_length &&
        extension_length == (dot == nullptr ? 0 : strlen(dot + 1));

    auto build = [&](char* target, bool with_suffix, u32 number) {
        memset(target, ' ', 11);
        usize index = 0;
        const usize keep = with_suffix && base_length > 6 ? 6 : base_length;
        for (usize source = 0; source < keep && index < 8; ++source) {
            target[index++] = base[source];
        }
        if (with_suffix) {
            target[index++] = '~';
            char digits[10];
            usize digit_count = 0;
            u32 value = number;
            do {
                digits[digit_count++] =
                    static_cast<char>('0' + value % 10);
                value /= 10;
            } while (value != 0 && digit_count < 10);
            while (digit_count != 0 && index < 8) {
                target[index++] = digits[--digit_count];
            }
        }
        for (usize source = 0; source < extension_length && index < 11;
             ++source) {
            target[8 + source] = extension[source];
        }
    };

    if (direct_short) {
        char direct[11];
        build(direct, false, 0);
        if (!short_exists(directory_cluster,
                          reinterpret_cast<const u8*>(direct))) {
            memcpy(output, direct, 11);
            return true;
        }
    }

    for (u32 number = 1; number < 1000; ++number) {
        char candidate[11];
        build(candidate, true, number);
        if (!short_exists(directory_cluster,
                          reinterpret_cast<const u8*>(candidate))) {
            memcpy(output, candidate, 11);
            return true;
        }
    }
    return false;
}

bool lfn_needed(const char* name, const u8* short_name)
{
    char display[MAX_NAME_LENGTH + 1];
    short_name_display(short_name, display);
    return strcmp(display, name) != 0;
}

usize build_lfn_entries(const char* name, const u8* short_name, u8* output,
                        usize capacity)
{
    const usize length = strlen(name);
    if (length > MAX_NAME_LENGTH) {
        return 0;
    }
    const usize count = (length + 1 + LFN_CHARS - 1) / LFN_CHARS;
    if (count == 0 || count > MAX_LFN_ENTRIES || count + 1 > capacity) {
        return 0;
    }
    const u8 checksum = short_name_checksum(short_name);
    memset(output, 0, count * DIR_ENTRY_SIZE);

    for (usize entry_index = 0; entry_index < count; ++entry_index) {
        u8* entry = output + entry_index * DIR_ENTRY_SIZE;
        const usize sequence = count - entry_index;
        entry[0] = static_cast<u8>(sequence |
                                   (entry_index == 0 ? 0x40 : 0));
        entry[11] = ATTR_LFN;
        entry[12] = 0;
        entry[13] = checksum;
        entry[26] = 0;
        entry[27] = 0;

        const usize char_start = (sequence - 1) * LFN_CHARS;
        for (usize character = 0; character < LFN_CHARS; ++character) {
            const usize source = char_start + character;
            u16 value = 0xFFFF;
            if (source < length) {
                value = static_cast<u8>(name[source]);
            } else if (source == length) {
                value = 0x0000;
            }

            usize offset = 0;
            if (character < 5) {
                offset = 1 + character * 2;
            } else if (character < 11) {
                offset = 14 + (character - 5) * 2;
            } else {
                offset = 28 + (character - 11) * 2;
            }
            entry[offset] = static_cast<u8>(value & 0xFF);
            entry[offset + 1] = static_cast<u8>(value >> 8);
        }
    }
    return count;
}

void reset_lfn(LfnState& state)
{
    state.active = false;
    state.next_sequence = 0;
    state.count = 0;
    state.checksum = 0;
}

bool consume_lfn(const u8* entry, LfnState& state)
{
    const u8 sequence = entry[0] & 0x1F;
    if (sequence == 0 || sequence > MAX_LFN_ENTRIES) {
        reset_lfn(state);
        return false;
    }

    if ((entry[0] & 0x40) != 0) {
        state.active = true;
        state.count = sequence;
        state.next_sequence = static_cast<u8>(sequence - 1);
        state.checksum = entry[13];
        for (usize index = 0; index < MAX_LFN_ENTRIES * LFN_CHARS; ++index) {
            state.chars[index] = 0xFFFF;
        }
    } else {
        if (!state.active || sequence != state.next_sequence ||
            entry[13] != state.checksum) {
            reset_lfn(state);
            return false;
        }
        state.next_sequence = static_cast<u8>(sequence - 1);
    }

    const usize base = (sequence - 1) * LFN_CHARS;
    for (usize character = 0; character < LFN_CHARS; ++character) {
        usize offset = 0;
        if (character < 5) {
            offset = 1 + character * 2;
        } else if (character < 11) {
            offset = 14 + (character - 5) * 2;
        } else {
            offset = 28 + (character - 11) * 2;
        }
        state.chars[base + character] =
            static_cast<u16>(entry[offset]) |
            (static_cast<u16>(entry[offset + 1]) << 8);
    }
    return true;
}

bool build_lfn_string(const LfnState& state, char* output)
{
    if (!state.active || state.next_sequence != 0) {
        return false;
    }
    usize length = 0;
    for (usize index = 0; index < MAX_LFN_ENTRIES * LFN_CHARS; ++index) {
        const u16 value = state.chars[index];
        if (value == 0x0000) {
            break;
        }
        if (value == 0xFFFF) {
            continue;
        }
        if (length >= MAX_NAME_LENGTH) {
            return false;
        }
        output[length++] = value < 0x80 ? static_cast<char>(value) : '?';
    }
    output[length] = '\0';
    return length != 0;
}

u32 entry_first_cluster(const u8* data)
{
    return ((static_cast<u32>(data[20]) |
             (static_cast<u32>(data[21]) << 8))
            << 16) |
           static_cast<u32>(data[26]) |
           (static_cast<u32>(data[27]) << 8);
}

void set_entry_first_cluster(u8* data, u32 cluster)
{
    data[20] = static_cast<u8>(cluster >> 16);
    data[21] = static_cast<u8>(cluster >> 24);
    data[26] = static_cast<u8>(cluster & 0xFF);
    data[27] = static_cast<u8>((cluster >> 8) & 0xFF);
}

using WalkCallback = bool (*)(const WalkEntry&, void*);

bool walk_directory(u32 directory_cluster, WalkCallback callback,
                    void* context)
{
    if (!valid_cluster(directory_cluster)) {
        return false;
    }

    LfnState lfn;
    reset_lfn(lfn);
    u32 cluster = directory_cluster;
    u32 ordinal = 0;
    const u32 entries_per_cluster =
        g_volume.bytes_per_cluster / DIR_ENTRY_SIZE;

    for (u32 depth = 0; depth <= g_volume.cluster_count; ++depth) {
        if (!read_cluster(cluster, g_cluster)) {
            return false;
        }
        for (u32 index = 0; index < entries_per_cluster; ++index) {
            const u8* data = g_cluster + index * DIR_ENTRY_SIZE;
            if (data[0] == 0x00) {
                return true;
            }
            if (data[0] == 0xE5) {
                reset_lfn(lfn);
                ++ordinal;
                continue;
            }

            const u8 attributes = data[11];
            if ((attributes & 0x3F) == ATTR_LFN) {
                consume_lfn(data, lfn);
                ++ordinal;
                continue;
            }
            if ((attributes & ATTR_VOLUME_ID) != 0) {
                reset_lfn(lfn);
                ++ordinal;
                continue;
            }

            WalkEntry entry;
            memcpy(entry.data, data, DIR_ENTRY_SIZE);
            entry.ordinal = ordinal;
            entry.has_lfn = false;
            entry.lfn_count = 0;
            memcpy(entry.short_name, data, 11);

            char short_display[MAX_NAME_LENGTH + 1];
            short_name_display(data, short_display);
            memcpy(entry.name, short_display, strlen(short_display) + 1);

            const u8 checksum = short_name_checksum(data);
            if (lfn.active && lfn.next_sequence == 0 &&
                lfn.checksum == checksum) {
                char long_name[MAX_NAME_LENGTH + 1];
                if (build_lfn_string(lfn, long_name)) {
                    memcpy(entry.name, long_name, strlen(long_name) + 1);
                    entry.has_lfn = true;
                    entry.lfn_count = lfn.count;
                }
            }

            if (!callback(entry, context)) {
                return true;
            }
            reset_lfn(lfn);
            ++ordinal;
        }

        const u32 next = fat_get(cluster);
        if (is_end_of_chain(next)) {
            return true;
        }
        if (next == FAT_FREE || next == FAT_BAD_CLUSTER ||
            next > g_volume.cluster_count + 1) {
            return false;
        }
        cluster = next;
    }
    return false;
}

struct LookupContext {
    const char* name;
    Entry* entry;
    EntryLocation* location;
    bool found;
};

bool lookup_callback(const WalkEntry& candidate, void* raw_context)
{
    auto& context = *static_cast<LookupContext*>(raw_context);
    if (!names_equal(candidate.name,
                     context.name)) {
        return true;
    }
    Entry& entry = *context.entry;
    memcpy(entry.name, candidate.name, strlen(candidate.name) + 1);
    entry.directory =
        (candidate.data[11] & ATTR_DIRECTORY) != 0;
    entry.size = static_cast<u32>(candidate.data[28]) |
                 (static_cast<u32>(candidate.data[29]) << 8) |
                 (static_cast<u32>(candidate.data[30]) << 16) |
                 (static_cast<u32>(candidate.data[31]) << 24);
    entry.first_cluster = entry_first_cluster(candidate.data);
    if (context.location != nullptr) {
        context.location->ordinal = candidate.ordinal;
        context.location->lfn_count = candidate.lfn_count;
    }
    context.found = true;
    return false;
}

bool lookup_in_directory(u32 directory_cluster, const char* name,
                         Entry& entry, EntryLocation* location = nullptr)
{
    LookupContext context;
    context.name = name;
    context.entry = &entry;
    context.location = location;
    context.found = false;
    walk_directory(directory_cluster, lookup_callback, &context);
    return context.found;
}

struct ShortExistsContext {
    const u8* short_name;
    bool found;
};

bool short_exists_callback(const WalkEntry& entry, void* raw_context)
{
    auto& context = *static_cast<ShortExistsContext*>(raw_context);
    if (memcmp(entry.short_name, context.short_name, 11) == 0) {
        context.found = true;
        return false;
    }
    return true;
}

bool short_exists(u32 directory_cluster, const u8* short_name)
{
    ShortExistsContext context;
    context.short_name = short_name;
    context.found = false;
    walk_directory(directory_cluster, short_exists_callback, &context);
    return context.found;
}

bool read_entry_at(u32 directory_cluster, u32 ordinal, u8* output)
{
    const u32 entries_per_cluster =
        g_volume.bytes_per_cluster / DIR_ENTRY_SIZE;
    const u32 cluster_index = ordinal / entries_per_cluster;
    const u32 offset = (ordinal % entries_per_cluster) * DIR_ENTRY_SIZE;

    u32 cluster = directory_cluster;
    for (u32 index = 0; index < cluster_index; ++index) {
        const u32 next = fat_get(cluster);
        if (is_end_of_chain(next) || next == FAT_FREE ||
            next == FAT_BAD_CLUSTER ||
            next > g_volume.cluster_count + 1) {
            return false;
        }
        cluster = next;
    }
    if (!read_cluster(cluster, g_cluster)) {
        return false;
    }
    memcpy(output, g_cluster + offset, DIR_ENTRY_SIZE);
    return true;
}

bool write_entry_at(u32 directory_cluster, u32 ordinal, const u8* input)
{
    const u32 entries_per_cluster =
        g_volume.bytes_per_cluster / DIR_ENTRY_SIZE;
    const u32 cluster_index = ordinal / entries_per_cluster;
    const u32 offset = (ordinal % entries_per_cluster) * DIR_ENTRY_SIZE;

    u32 cluster = directory_cluster;
    for (u32 index = 0; index < cluster_index; ++index) {
        const u32 next = fat_get(cluster);
        if (is_end_of_chain(next) || next == FAT_FREE ||
            next == FAT_BAD_CLUSTER ||
            next > g_volume.cluster_count + 1) {
            return false;
        }
        cluster = next;
    }
    if (!read_cluster(cluster, g_cluster)) {
        return false;
    }
    memcpy(g_cluster + offset, input, DIR_ENTRY_SIZE);
    return write_cluster(cluster, g_cluster);
}

bool mark_deleted(u32 directory_cluster, u32 ordinal)
{
    u8 entry[DIR_ENTRY_SIZE];
    if (!read_entry_at(directory_cluster, ordinal, entry)) {
        return false;
    }
    entry[0] = 0xE5;
    return write_entry_at(directory_cluster, ordinal, entry);
}

u32 last_cluster(u32 directory_cluster)
{
    u32 cluster = directory_cluster;
    for (u32 depth = 0; depth <= g_volume.cluster_count; ++depth) {
        const u32 next = fat_get(cluster);
        if (is_end_of_chain(next)) {
            return cluster;
        }
        if (next == FAT_FREE || next == FAT_BAD_CLUSTER ||
            next > g_volume.cluster_count + 1) {
            return 0;
        }
        cluster = next;
    }
    return 0;
}

bool extend_directory(u32 directory_cluster)
{
    const u32 last = last_cluster(directory_cluster);
    if (last == 0) {
        return false;
    }
    u32 fresh = 0;
    if (!allocate_cluster(fresh)) {
        return false;
    }
    if (!fat_set(last, fresh)) {
        return false;
    }
    return zero_cluster(fresh);
}

bool find_free_slots(u32 directory_cluster, u32 needed, u32& first_ordinal)
{
    for (u32 attempt = 0; attempt < 4; ++attempt) {
        u32 cluster = directory_cluster;
        u32 ordinal = 0;
        u32 run = 0;
        u32 run_start = 0;
        const u32 entries_per_cluster =
            g_volume.bytes_per_cluster / DIR_ENTRY_SIZE;

        for (u32 depth = 0; depth <= g_volume.cluster_count; ++depth) {
            if (!read_cluster(cluster, g_cluster)) {
                return false;
            }
            for (u32 index = 0; index < entries_per_cluster; ++index) {
                const u8* data = g_cluster + index * DIR_ENTRY_SIZE;
                const bool free = data[0] == 0x00 || data[0] == 0xE5;
                if (free) {
                    if (run == 0) {
                        run_start = ordinal;
                    }
                    ++run;
                    if (run >= needed) {
                        first_ordinal = run_start;
                        return true;
                    }
                } else {
                    run = 0;
                }
                ++ordinal;
            }
            const u32 next = fat_get(cluster);
            if (is_end_of_chain(next)) {
                break;
            }
            if (next == FAT_FREE || next == FAT_BAD_CLUSTER ||
                next > g_volume.cluster_count + 1) {
                return false;
            }
            cluster = next;
        }

        if (!extend_directory(directory_cluster)) {
            return false;
        }
    }
    return false;
}

bool write_short_entry(u32 directory_cluster, u32 ordinal, const u8* short_name,
                       u32 attributes, u32 first_cluster, u32 size)
{
    u8 entry[DIR_ENTRY_SIZE];
    memset(entry, 0, sizeof(entry));
    memcpy(entry, short_name, 11);
    entry[11] = static_cast<u8>(attributes);
    set_entry_first_cluster(entry, first_cluster);
    entry[28] = static_cast<u8>(size & 0xFF);
    entry[29] = static_cast<u8>((size >> 8) & 0xFF);
    entry[30] = static_cast<u8>((size >> 16) & 0xFF);
    entry[31] = static_cast<u8>((size >> 24) & 0xFF);
    return write_entry_at(directory_cluster, ordinal, entry);
}

bool update_short_entry(u32 parent_cluster, u32 ordinal, u32 first_cluster,
                        u32 size)
{
    u8 entry[DIR_ENTRY_SIZE];
    if (!read_entry_at(parent_cluster, ordinal, entry)) {
        return false;
    }
    set_entry_first_cluster(entry, first_cluster);
    entry[28] = static_cast<u8>(size & 0xFF);
    entry[29] = static_cast<u8>((size >> 8) & 0xFF);
    entry[30] = static_cast<u8>((size >> 16) & 0xFF);
    entry[31] = static_cast<u8>((size >> 24) & 0xFF);
    return write_entry_at(parent_cluster, ordinal, entry);
}

bool chain_clusters(u32 first, u32& count, u32& last)
{
    count = 0;
    last = first;
    u32 cluster = first;
    while (valid_cluster(cluster)) {
        ++count;
        last = cluster;
        const u32 next = fat_get(cluster);
        if (is_end_of_chain(next)) {
            return true;
        }
        if (next == FAT_FREE || next == FAT_BAD_CLUSTER ||
            next > g_volume.cluster_count + 1) {
            return false;
        }
        cluster = next;
        if (count > g_volume.cluster_count) {
            return false;
        }
    }
    return false;
}

// Grows the chain that starts at `first` until it holds at least `needed`
// clusters.  New clusters are zero-filled by allocate_cluster.
bool reserve_clusters(u32 first, u32 needed, u32& last)
{
    u32 count = 0;
    u32 cluster = first;
    for (;;) {
        ++count;
        last = cluster;
        const u32 next = fat_get(cluster);
        if (is_end_of_chain(next)) {
            break;
        }
        if (next == FAT_FREE || next == FAT_BAD_CLUSTER ||
            next > g_volume.cluster_count + 1) {
            return false;
        }
        cluster = next;
        if (count > g_volume.cluster_count) {
            return false;
        }
    }
    while (count < needed) {
        u32 fresh = 0;
        if (!allocate_cluster(fresh)) {
            return false;
        }
        if (!fat_set(last, fresh)) {
            return false;
        }
        last = fresh;
        ++count;
    }
    return true;
}

// Zero-fills [from, to) within a chain, creating no clusters (the caller has
// already reserved them). Used to give a write-beyond-EOF hole POSIX zero
// semantics instead of exposing stale cluster bytes.
bool zero_range(u32 first, usize from, usize to)
{
    if (from >= to) {
        return true;
    }
    const usize cluster_bytes = g_volume.bytes_per_cluster;
    u32 cluster = first;
    usize skip = from;
    while (skip >= cluster_bytes) {
        u32 next = 0;
        if (!next_cluster(cluster, next)) {
            return false;
        }
        cluster = next;
        skip -= cluster_bytes;
    }
    usize done = from;
    while (done < to) {
        usize take = to - done;
        const usize room = cluster_bytes - skip;
        if (take > room) {
            take = room;
        }
        if (skip == 0 && take == cluster_bytes) {
            memset(g_cluster, 0, cluster_bytes);
            if (!write_cluster(cluster, g_cluster)) {
                return false;
            }
        } else {
            if (!read_cluster(cluster, g_cluster)) {
                return false;
            }
            memset(g_cluster + skip, 0, take);
            if (!write_cluster(cluster, g_cluster)) {
                return false;
            }
        }
        done += take;
        skip = 0;
        if (done < to) {
            u32 next = 0;
            if (!next_cluster(cluster, next)) {
                return false;
            }
            cluster = next;
        }
    }
    return true;
}

// Keeps the first `keep` clusters of a chain and frees the rest.
bool trim_chain(u32 first, u32 keep)
{
    if (keep == 0) {
        return free_chain(first);
    }
    u32 cluster = first;
    for (u32 index = 1; index < keep; ++index) {
        const u32 next = fat_get(cluster);
        if (is_end_of_chain(next)) {
            return true;
        }
        if (next == FAT_FREE || next == FAT_BAD_CLUSTER ||
            next > g_volume.cluster_count + 1) {
            return false;
        }
        cluster = next;
    }
    const u32 next = fat_get(cluster);
    if (is_end_of_chain(next)) {
        return true;
    }
    if (!fat_set(cluster, FAT_END_OF_CHAIN)) {
        return false;
    }
    return free_chain(next);
}

bool create_entry(u32 directory_cluster, const char* name, u32 attributes,
                  u32 first_cluster)
{
    u8 short_name[11];
    if (!make_short_name(directory_cluster, name, short_name)) {
        return false;
    }

    u8 lfn_buffer[(MAX_LFN_ENTRIES + 1) * DIR_ENTRY_SIZE];
    usize lfn_count = 0;
    if (lfn_needed(name, short_name)) {
        lfn_count = build_lfn_entries(name, short_name, lfn_buffer,
                                      MAX_LFN_ENTRIES + 1);
        if (lfn_count == 0) {
            return false;
        }
    }

    u32 first = 0;
    if (!find_free_slots(directory_cluster,
                         static_cast<u32>(lfn_count) + 1, first)) {
        return false;
    }
    for (usize index = 0; index < lfn_count; ++index) {
        if (!write_entry_at(directory_cluster,
                            first + static_cast<u32>(index),
                            lfn_buffer + index * DIR_ENTRY_SIZE)) {
            return false;
        }
    }
    return write_short_entry(directory_cluster,
                             first + static_cast<u32>(lfn_count), short_name,
                             attributes, first_cluster, 0);
}

bool resolve_parent(const char* path, u32& parent_cluster,
                    char* component)
{
    const char* remainder = nullptr;
    if (!parse_disk_path(path, remainder) || *remainder == '\0') {
        return false;
    }

    u32 current = g_volume.root_cluster;
    while (*remainder != '\0') {
        char part[MAX_NAME_LENGTH + 1];
        usize length = 0;
        while (remainder[length] != '\0' && remainder[length] != '/') {
            if (length >= MAX_NAME_LENGTH) {
                return false;
            }
            part[length] = remainder[length];
            ++length;
        }
        part[length] = '\0';
        const char* next = remainder + length;
        while (*next == '/') {
            ++next;
        }

        if (*next == '\0') {
            memcpy(component, part, length + 1);
            parent_cluster = current;
            return true;
        }

        Entry entry;
        if (!lookup_in_directory(current, part, entry) ||
            !entry.directory) {
            return false;
        }
        current = entry.first_cluster;
        remainder = next;
    }
    return false;
}

bool path_is_root(const char* path)
{
    const char* remainder = nullptr;
    return parse_disk_path(path, remainder) && *remainder == '\0';
}

void make_volume_name(char* output, u32 volume_index)
{
    const char* prefix = "disk";
    usize position = 0;
    while (prefix[position] != '\0') {
        output[position] = prefix[position];
        ++position;
    }
    u32 number = volume_index + 1;
    char digits[8];
    usize count = 0;
    do {
        digits[count++] = static_cast<char>('0' + (number % 10));
        number /= 10;
    } while (number != 0);
    while (count != 0) {
        output[position++] = digits[--count];
    }
    output[position] = '\0';
}

bool lookup_entry(const char* path, Entry& entry, EntryLocation* location,
                  u32* parent_out)
{
    if (path_is_root(path)) {
        make_volume_name(entry.name, g_current_volume);
        entry.directory = true;
        entry.size = 0;
        entry.first_cluster = g_volume.root_cluster;
        entry.volume = g_current_volume;
        if (parent_out != nullptr) {
            *parent_out = g_volume.root_cluster;
        }
        return true;
    }

    u32 parent = 0;
    char component[MAX_NAME_LENGTH + 1];
    if (!resolve_parent(path, parent, component)) {
        return false;
    }
    if (!lookup_in_directory(parent, component, entry, location)) {
        return false;
    }
    entry.volume = g_current_volume;
    if (parent_out != nullptr) {
        *parent_out = parent;
    }
    return true;
}

struct ListContext {
    ListCallback callback;
    void* context;
    bool failed;
};

bool list_callback(const WalkEntry& candidate, void* raw_context)
{
    auto& context = *static_cast<ListContext*>(raw_context);
    if (strcmp(candidate.name, ".") == 0 ||
        strcmp(candidate.name, "..") == 0) {
        return true;
    }
    Entry entry;
    memcpy(entry.name, candidate.name, strlen(candidate.name) + 1);
    entry.directory = (candidate.data[11] & ATTR_DIRECTORY) != 0;
    entry.size = static_cast<u32>(candidate.data[28]) |
                 (static_cast<u32>(candidate.data[29]) << 8) |
                 (static_cast<u32>(candidate.data[30]) << 16) |
                 (static_cast<u32>(candidate.data[31]) << 24);
    entry.first_cluster = entry_first_cluster(candidate.data);
    entry.volume = g_current_volume;
    if (!context.callback(entry, context.context)) {
        context.failed = true;
        return false;
    }
    return true;
}

struct EmptyContext {
    bool empty;
};

bool empty_callback(const WalkEntry& candidate, void* raw_context)
{
    auto& context = *static_cast<EmptyContext*>(raw_context);
    if (strcmp(candidate.name, ".") == 0 ||
        strcmp(candidate.name, "..") == 0) {
        return true;
    }
    context.empty = false;
    return false;
}

bool is_blank(const u8* sector)
{
    for (usize index = 0; index < block::SECTOR_SIZE; ++index) {
        if (sector[index] != 0) {
            return false;
        }
    }
    return true;
}

u32 read_sector_count(const u8* boot)
{
    const u32 total16 = static_cast<u32>(boot[19]) |
                        (static_cast<u32>(boot[20]) << 8);
    const u32 total32 = static_cast<u32>(boot[32]) |
                        (static_cast<u32>(boot[33]) << 8) |
                        (static_cast<u32>(boot[34]) << 16) |
                        (static_cast<u32>(boot[35]) << 24);
    return total16 != 0 ? total16 : total32;
}

bool valid_fat32_boot(const u8* boot)
{
    // BPB_JumpBoot is either EB xx 90 or E9 xx xx, and the media descriptor
    // may be F0 or F8..FF.  Accept both so images produced by other tools
    // (mkfs.fat, QEMU vvfat) mount as well as the kernel's own formatter.
    const bool jump_ok =
        (boot[0] == 0xEB && boot[2] == 0x90) || boot[0] == 0xE9;
    const bool media_ok = (boot[21] & 0xF0) == 0xF0;
    return jump_ok && boot[11] == 0x00 && boot[12] == 0x02 &&
           boot[16] != 0 && boot[17] == 0 && media_ok &&
           boot[36] != 0 && boot[82] == 'F' && boot[83] == 'A' &&
           boot[84] == 'T' && boot[85] == '3' && boot[86] == '2';
}

} // namespace

bool initialize()
{
    for (u32 index = 0; index < MAX_VOLUMES; ++index) {
        memset(&g_volumes[index], 0, sizeof(Volume));
        g_volumes[index].active = false;
    }
    focus_volume(0);

    bool any = false;
    const u32 count = block::data_device_count();
    for (u32 index = 0; index < count && index < MAX_VOLUMES; ++index) {
        block::Device* device = block::data_device(index);
        if (device == nullptr) {
            continue;
        }
        if (mount(*device, index)) {
            any = true;
        }
    }
    focus_volume(0);
    return any;
}

bool format(block::Device& device, u32 volume_index)
{
    g_error = "no error";
    if (!focus_volume(volume_index)) {
        return fail("invalid volume index");
    }
    if (device.boot) {
        return fail("refusing to format the boot device");
    }
    if (device.sector_count <= PARTITION_START_LBA + 4) {
        return fail("device is too small");
    }
    const u64 available_sectors = device.sector_count - PARTITION_START_LBA;
    if (available_sectors > 0xFFFFFFFFULL) {
        return fail("volume is larger than FAT32 supports");
    }
    const u32 partition_sectors = static_cast<u32>(available_sectors);
    if (partition_sectors < 65525) {
        return fail("volume is too small for FAT32 (needs at least ~33 MiB)");
    }

    u32 sectors_per_cluster = 1;
    u32 fat_size = 0;
    u32 cluster_count = 0;
    for (; sectors_per_cluster <= 64; sectors_per_cluster *= 2) {
        u64 size = 1;
        for (u32 iteration = 0; iteration < 32; ++iteration) {
            if (static_cast<u64>(partition_sectors) <=
                RESERVED_SECTORS + static_cast<u64>(FAT_COUNT) * size) {
                size = 0;
                break;
            }
            const u64 data_sectors =
                static_cast<u64>(partition_sectors) - RESERVED_SECTORS -
                static_cast<u64>(FAT_COUNT) * size;
            const u64 clusters = data_sectors / sectors_per_cluster;
            const u64 needed =
                (clusters * 4 + 2 * 4 + block::SECTOR_SIZE - 1) /
                block::SECTOR_SIZE;
            if (needed <= size) {
                break;
            }
            size = needed;
        }
        if (size == 0) {
            continue;
        }
        const u64 data_sectors =
            static_cast<u64>(partition_sectors) - RESERVED_SECTORS -
            static_cast<u64>(FAT_COUNT) * size;
        const u64 clusters = data_sectors / sectors_per_cluster;
        if (clusters >= 65525 && clusters <= 0x0FFFFFF5ULL &&
            size * block::SECTOR_SIZE <= FAT_ALLOCATION_LIMIT) {
            fat_size = static_cast<u32>(size);
            cluster_count = static_cast<u32>(clusters);
            break;
        }
    }
    if (fat_size == 0) {
        return fail("no FAT32 geometry fits the kernel heap (volume too large)");
    }

    u8 mbr[block::SECTOR_SIZE];
    memset(mbr, 0, sizeof(mbr));
    u8* partition = mbr + 446;
    partition[0] = 0x00;
    partition[1] = 0xFE;
    partition[2] = 0xFF;
    partition[3] = 0xFF;
    partition[4] = 0x0C;
    partition[5] = 0xFE;
    partition[6] = 0xFF;
    partition[7] = 0xFF;
    partition[8] = static_cast<u8>(PARTITION_START_LBA & 0xFF);
    partition[9] = static_cast<u8>((PARTITION_START_LBA >> 8) & 0xFF);
    partition[10] = static_cast<u8>((PARTITION_START_LBA >> 16) & 0xFF);
    partition[11] = static_cast<u8>((PARTITION_START_LBA >> 24) & 0xFF);
    partition[12] = static_cast<u8>(partition_sectors & 0xFF);
    partition[13] = static_cast<u8>((partition_sectors >> 8) & 0xFF);
    partition[14] = static_cast<u8>((partition_sectors >> 16) & 0xFF);
    partition[15] = static_cast<u8>((partition_sectors >> 24) & 0xFF);
    mbr[510] = 0x55;
    mbr[511] = 0xAA;
    if (!block::write(device, 0, 1, mbr)) {
        return fail("cannot write the MBR");
    }

    u8 boot[block::SECTOR_SIZE];
    memset(boot, 0, sizeof(boot));
    boot[0] = 0xEB;
    boot[1] = 0x3C;
    boot[2] = 0x90;
    memcpy(boot + 3, "CUKERNEL", 8);
    boot[11] = 0x00;
    boot[12] = 0x02;
    boot[13] = static_cast<u8>(sectors_per_cluster);
    boot[14] = static_cast<u8>(RESERVED_SECTORS & 0xFF);
    boot[15] = static_cast<u8>(RESERVED_SECTORS >> 8);
    boot[16] = FAT_COUNT;
    boot[17] = 0;
    boot[18] = 0;
    boot[19] = 0;
    boot[20] = 0;
    boot[21] = 0xF8;
    boot[22] = 0;
    boot[23] = 0;
    boot[24] = 63;
    boot[25] = 0;
    boot[26] = 0xFF;
    boot[27] = 0;
    boot[28] = static_cast<u8>(PARTITION_START_LBA & 0xFF);
    boot[29] = static_cast<u8>((PARTITION_START_LBA >> 8) & 0xFF);
    boot[30] = static_cast<u8>((PARTITION_START_LBA >> 16) & 0xFF);
    boot[31] = static_cast<u8>((PARTITION_START_LBA >> 24) & 0xFF);
    boot[32] = static_cast<u8>(partition_sectors & 0xFF);
    boot[33] = static_cast<u8>((partition_sectors >> 8) & 0xFF);
    boot[34] = static_cast<u8>((partition_sectors >> 16) & 0xFF);
    boot[35] = static_cast<u8>((partition_sectors >> 24) & 0xFF);
    boot[36] = static_cast<u8>(fat_size & 0xFF);
    boot[37] = static_cast<u8>((fat_size >> 8) & 0xFF);
    boot[38] = static_cast<u8>((fat_size >> 16) & 0xFF);
    boot[39] = static_cast<u8>((fat_size >> 24) & 0xFF);
    boot[44] = 0x02;
    boot[45] = 0;
    boot[46] = 0;
    boot[47] = 0;
    boot[48] = 0x01;
    boot[49] = 0;
    boot[50] = 0x06;
    boot[51] = 0;
    boot[64] = 0x80;
    boot[66] = 0x29;
    boot[67] = 0x31;
    boot[68] = 0x4B;
    boot[69] = 0x55;
    boot[70] = 0x43;
    memcpy(boot + 71, "CUKERNEL   ", 11);
    memcpy(boot + 82, "FAT32   ", 8);
    boot[510] = 0x55;
    boot[511] = 0xAA;
    if (!block::write(device, PARTITION_START_LBA, 1, boot)) {
        return fail("cannot write the FAT32 boot sector");
    }
    if (!block::write(device, PARTITION_START_LBA + 6, 1, boot)) {
        return fail("cannot write the backup boot sector");
    }

    u8 fsinfo[block::SECTOR_SIZE];
    memset(fsinfo, 0, sizeof(fsinfo));
    const u32 free_count = cluster_count - 1;
    const u32 next_free = 3;
    fsinfo[0] = 0x52;
    fsinfo[1] = 0x52;
    fsinfo[2] = 0x61;
    fsinfo[3] = 0x41;
    fsinfo[484] = 0x72;
    fsinfo[485] = 0x72;
    fsinfo[486] = 0x41;
    fsinfo[487] = 0x61;
    fsinfo[488] = static_cast<u8>(free_count & 0xFF);
    fsinfo[489] = static_cast<u8>((free_count >> 8) & 0xFF);
    fsinfo[490] = static_cast<u8>((free_count >> 16) & 0xFF);
    fsinfo[491] = static_cast<u8>((free_count >> 24) & 0xFF);
    fsinfo[492] = static_cast<u8>(next_free & 0xFF);
    fsinfo[493] = static_cast<u8>((next_free >> 8) & 0xFF);
    fsinfo[494] = static_cast<u8>((next_free >> 16) & 0xFF);
    fsinfo[495] = static_cast<u8>((next_free >> 24) & 0xFF);
    fsinfo[508] = 0x00;
    fsinfo[509] = 0x00;
    fsinfo[510] = 0x55;
    fsinfo[511] = 0xAA;
    if (!block::write(device, PARTITION_START_LBA + 1, 1, fsinfo) ||
        !block::write(device, PARTITION_START_LBA + 7, 1, fsinfo)) {
        return fail("cannot write the FSInfo sector");
    }

    const u32 fat_bytes = fat_size * block::SECTOR_SIZE;
    u8* fat = static_cast<u8*>(heap::allocate(fat_bytes));
    if (fat == nullptr) {
        return fail("not enough kernel heap for the FAT table");
    }
    memset(fat, 0, fat_bytes);
    u32* entries = reinterpret_cast<u32*>(fat);
    entries[0] = 0x0FFFFFF8;
    entries[1] = FAT_END_OF_CHAIN;
    entries[2] = FAT_END_OF_CHAIN;

    bool ok = true;
    for (u32 copy = 0; copy < FAT_COUNT && ok; ++copy) {
        ok = block::write(device,
                          PARTITION_START_LBA + RESERVED_SECTORS +
                              copy * fat_size,
                          fat_size, fat);
    }
    heap::deallocate(fat);
    if (!ok) {
        return fail("cannot write the FAT");
    }

    const u32 data_lba = PARTITION_START_LBA + RESERVED_SECTORS +
                         FAT_COUNT * fat_size;
    memset(g_cluster, 0, sectors_per_cluster * block::SECTOR_SIZE);
    if (!block::write(device, data_lba, sectors_per_cluster, g_cluster)) {
        return fail("cannot write the root directory cluster");
    }

    if (g_volume.active) {
        unmount_current();
    }
    if (!mount(device, volume_index)) {
        if (strcmp(g_error, "no error") == 0) {
            return fail("format succeeded but the volume would not mount");
        }
        return false;
    }
    return true;
}

bool format(block::Device& device)
{
    const u32 count = block::data_device_count();
    for (u32 index = 0; index < count && index < MAX_VOLUMES; ++index) {
        if (block::data_device(index) == &device) {
            return format(device, index);
        }
    }
    return format(device, 0);
}

bool mount(block::Device& device, u32 volume_index)
{
    if (!focus_volume(volume_index)) {
        return fail("invalid volume index");
    }
    if (g_volume.active) {
        unmount_current();
    }
    if (!block::read(device, 0, 1, g_sector)) {
        return false;
    }

    u32 partition_lba = 0;
    if (g_sector[510] == 0x55 && g_sector[511] == 0xAA) {
        for (u32 index = 0; index < 4; ++index) {
            const u8* entry = g_sector + 446 + index * 16;
            const u8 type = entry[4];
            if (type == 0x0B || type == 0x0C) {
                partition_lba = static_cast<u32>(entry[8]) |
                                (static_cast<u32>(entry[9]) << 8) |
                                (static_cast<u32>(entry[10]) << 16) |
                                (static_cast<u32>(entry[11]) << 24);
                break;
            }
        }
    }
    if (partition_lba == 0 && !is_blank(g_sector)) {
        if (valid_fat32_boot(g_sector)) {
            partition_lba = 0;
        } else {
            return false;
        }
    }

    if (partition_lba >= device.sector_count) {
        return false;
    }
    u8 boot[block::SECTOR_SIZE];
    if (!block::read(device, partition_lba, 1, boot) ||
        !valid_fat32_boot(boot)) {
        return false;
    }

    u8 fsinfo_sector[block::SECTOR_SIZE];
    const bool fsinfo_present =
        (boot[40] & 0x01) == 0 &&
        block::read(device, static_cast<u64>(partition_lba) + 1, 1,
                    fsinfo_sector) &&
        has_fsinfo_signatures(fsinfo_sector);

    const u32 bytes_per_sector =
        static_cast<u32>(boot[11]) | (static_cast<u32>(boot[12]) << 8);
    if (bytes_per_sector != block::SECTOR_SIZE) {
        return false;
    }
    const u32 sectors_per_cluster = boot[13];
    if (sectors_per_cluster == 0 ||
        sectors_per_cluster * bytes_per_sector > MAX_CLUSTER_BYTES) {
        return false;
    }
    const u32 reserved = static_cast<u32>(boot[14]) |
                         (static_cast<u32>(boot[15]) << 8);
    const u32 fat_count = boot[16];
    const u32 total_sectors = read_sector_count(boot);
    if (total_sectors == 0 ||
        total_sectors > device.sector_count - partition_lba) {
        return false;
    }
    u32 fat_size = static_cast<u32>(boot[36]) |
                   (static_cast<u32>(boot[37]) << 8) |
                   (static_cast<u32>(boot[38]) << 16) |
                   (static_cast<u32>(boot[39]) << 24);
    if (fat_size == 0) {
        return false;
    }
    const u32 root_cluster = static_cast<u32>(boot[44]) |
                             (static_cast<u32>(boot[45]) << 8) |
                             (static_cast<u32>(boot[46]) << 16) |
                             (static_cast<u32>(boot[47]) << 24);
    if (root_cluster < 2 || fat_count == 0) {
        return false;
    }

    const u64 fat_lba_wide = static_cast<u64>(partition_lba) + reserved;
    const u64 data_lba_wide =
        fat_lba_wide + static_cast<u64>(fat_count) * fat_size;
    const u64 partition_end =
        static_cast<u64>(partition_lba) + total_sectors;
    if (fat_lba_wide > 0xFFFFFFFFULL || data_lba_wide > 0xFFFFFFFFULL ||
        data_lba_wide >= partition_end) {
        return fail("invalid FAT layout in the boot sector");
    }
    const u32 fat_lba = static_cast<u32>(fat_lba_wide);
    const u32 data_lba = static_cast<u32>(data_lba_wide);
    const u32 data_sectors =
        total_sectors - (data_lba - partition_lba);
    const u32 cluster_count = data_sectors / sectors_per_cluster;
    if (cluster_count < 65525) {
        return fail("volume has too few clusters for FAT32");
    }

    const u64 fat_bytes_wide =
        static_cast<u64>(fat_size) * block::SECTOR_SIZE;
    if (fat_bytes_wide > FAT_ALLOCATION_LIMIT) {
        return fail("FAT table is too large for the kernel heap");
    }
    const u32 fat_bytes = static_cast<u32>(fat_bytes_wide);
    u8* fat = static_cast<u8*>(heap::allocate(fat_bytes));
    if (fat == nullptr) {
        return fail("not enough kernel heap for the FAT table");
    }
    if (!block::read(device, fat_lba, fat_size, fat)) {
        heap::deallocate(fat);
        return false;
    }

    // A formatted FAT32 starts with the media descriptor in FAT[0] and an
    // end-of-chain marker in FAT[1]. Rejecting anything else catches blank or
    // half-written volumes before they look like an empty filesystem.
    const u32* fat_entries = reinterpret_cast<const u32*>(fat);
    const u32 media = fat_entries[0] & 0xFF;
    if (media != boot[21] || media < 0xF0 ||
        !is_end_of_chain(fat_entries[1] & 0x0FFFFFFF)) {
        heap::deallocate(fat);
        return fail("FAT signatures are invalid");
    }

    g_volume.device = &device;
    g_volume.partition_lba = partition_lba;
    g_volume.total_sectors = total_sectors;
    g_volume.sectors_per_cluster = sectors_per_cluster;
    g_volume.bytes_per_cluster = sectors_per_cluster * bytes_per_sector;
    g_volume.reserved_sectors = reserved;
    g_volume.fat_count = fat_count;
    g_volume.fat_size = fat_size;
    g_volume.fat_lba = fat_lba;
    g_volume.data_lba = data_lba;
    g_volume.root_cluster = root_cluster;
    g_volume.cluster_count = cluster_count;
    g_volume.fat = reinterpret_cast<u32*>(fat);
    g_volume.fat_entries = (fat_size * block::SECTOR_SIZE) / 4;
    if (g_volume.fat_entries < cluster_count + 2) {
        heap::deallocate(fat);
        g_volume.fat = nullptr;
        return false;
    }

    // The FAT is authoritative for free-space accounting; the FSInfo sector
    // is only a hint and may have been written by another driver.
    u32 free_count = 0;
    u32 first_free = 0;
    for (u32 cluster = 2; cluster < cluster_count + 2; ++cluster) {
        if ((g_volume.fat[cluster] & 0x0FFFFFFF) == FAT_FREE) {
            ++free_count;
            if (first_free == 0) {
                first_free = cluster;
            }
        }
    }
    g_volume.free_clusters = free_count;
    g_volume.next_free = first_free;
    g_volume.fsinfo_present = fsinfo_present;
    g_volume.fsinfo_dirty = false;
    g_volume.active = true;
    return true;
}

void unmount(u32 volume_index)
{
    if (!focus_volume(volume_index)) {
        return;
    }
    unmount_current();
}

void unmount()
{
    for (u32 index = 0; index < MAX_VOLUMES; ++index) {
        if (g_volumes[index].active) {
            focus_volume(index);
            unmount_current();
        }
    }
    focus_volume(0);
}

bool mount(block::Device& device)
{
    const u32 count = block::data_device_count();
    for (u32 index = 0; index < count && index < MAX_VOLUMES; ++index) {
        if (block::data_device(index) == &device) {
            return mount(device, index);
        }
    }
    return mount(device, 0);
}

bool mounted(u32 volume_index)
{
    return volume_index < MAX_VOLUMES && g_volumes[volume_index].active;
}

bool mounted()
{
    for (u32 index = 0; index < MAX_VOLUMES; ++index) {
        if (g_volumes[index].active) {
            return true;
        }
    }
    return false;
}

const char* device_name(u32 volume_index)
{
    if (volume_index >= MAX_VOLUMES || !g_volumes[volume_index].active ||
        g_volumes[volume_index].device == nullptr) {
        return "";
    }
    return g_volumes[volume_index].device->name;
}

const char* device_name()
{
    return g_volume.active && g_volume.device != nullptr
               ? g_volume.device->name
               : "";
}

bool list(const char* path, ListCallback callback, void* context)
{
    if (path == nullptr || callback == nullptr) {
        return false;
    }
    Entry entry;
    if (!lookup_entry(path, entry, nullptr, nullptr) || !entry.directory) {
        return false;
    }
    ListContext list_context;
    list_context.callback = callback;
    list_context.context = context;
    list_context.failed = false;
    walk_directory(entry.first_cluster, list_callback, &list_context);
    return !list_context.failed;
}

bool lookup(const char* path, Entry& entry, Location* location)
{
    if (path == nullptr) {
        return false;
    }
    EntryLocation internal;
    internal.ordinal = 0;
    internal.lfn_count = 0;
    u32 parent = 0;
    if (!lookup_entry(path, entry,
                      location != nullptr ? &internal : nullptr, &parent)) {
        return false;
    }
    if (location != nullptr) {
        location->parent_cluster = parent;
        location->ordinal = internal.ordinal;
        location->lfn_count = internal.lfn_count;
    }
    return true;
}

bool make_directory(const char* path)
{
    if (path == nullptr) {
        return false;
    }
    u32 parent = 0;
    char component[MAX_NAME_LENGTH + 1];
    if (!resolve_parent(path, parent, component) || component[0] == '\0') {
        return false;
    }
    Entry existing;
    if (lookup_in_directory(parent, component, existing)) {
        return false;
    }

    u32 directory_cluster = 0;
    if (!allocate_cluster(directory_cluster)) {
        return false;
    }

    memset(g_cluster, 0, g_volume.bytes_per_cluster);
    u8* dot = g_cluster;
    memcpy(dot, ".          ", 11);
    dot[11] = ATTR_DIRECTORY;
    set_entry_first_cluster(dot, directory_cluster);
    u8* dotdot = g_cluster + DIR_ENTRY_SIZE;
    memcpy(dotdot, "..         ", 11);
    dotdot[11] = ATTR_DIRECTORY;
    set_entry_first_cluster(dotdot,
                            parent == g_volume.root_cluster ? 0 : parent);
    if (!write_cluster(directory_cluster, g_cluster)) {
        (void)free_chain(directory_cluster);
        return false;
    }

    if (!create_entry(parent, component, ATTR_DIRECTORY, directory_cluster)) {
        (void)free_chain(directory_cluster);
        return false;
    }
    (void)synchronize();
    return true;
}

bool create_file(const char* path)
{
    if (path == nullptr) {
        return false;
    }
    u32 parent = 0;
    char component[MAX_NAME_LENGTH + 1];
    if (!resolve_parent(path, parent, component) || component[0] == '\0') {
        return false;
    }
    Entry existing;
    if (lookup_in_directory(parent, component, existing)) {
        return false;
    }
    return create_entry(parent, component, ATTR_ARCHIVE, 0);
}

bool remove_file(const char* path)
{
    if (path == nullptr) {
        return false;
    }
    u32 parent = 0;
    Entry entry;
    EntryLocation location;
    if (!lookup_entry(path, entry, &location, &parent) || entry.directory) {
        return false;
    }
    // Publish the deletion before releasing clusters. A crash in between can
    // leak space, but the directory can never reference a freed chain.
    for (u32 index = 0; index <= location.lfn_count; ++index) {
        if (!mark_deleted(parent, location.ordinal - index)) {
            return false;
        }
    }
    if (entry.first_cluster != 0 && !free_chain(entry.first_cluster)) {
        return false;
    }
    (void)synchronize();
    return true;
}

bool remove_directory(const char* path)
{
    if (path == nullptr || path_is_root(path)) {
        return false;
    }
    u32 parent = 0;
    Entry entry;
    EntryLocation location;
    if (!lookup_entry(path, entry, &location, &parent) ||
        !entry.directory) {
        return false;
    }

    EmptyContext empty;
    empty.empty = true;
    walk_directory(entry.first_cluster, empty_callback, &empty);
    if (!empty.empty) {
        return false;
    }
    for (u32 index = 0; index <= location.lfn_count; ++index) {
        if (!mark_deleted(parent, location.ordinal - index)) {
            return false;
        }
    }
    if (!free_chain(entry.first_cluster)) {
        return false;
    }
    (void)synchronize();
    return true;
}

bool read_at(const Entry& entry, usize offset, void* buffer, usize bytes,
             usize& read)
{
    read = 0;
    if (!select_volume(entry.volume) || entry.directory ||
        buffer == nullptr) {
        return false;
    }
    if (bytes == 0 || offset >= entry.size) {
        return true;
    }
    const usize available =
        static_cast<usize>(entry.size) - offset;
    if (bytes > available) {
        bytes = available;
    }

    u32 cluster = entry.first_cluster;
    usize skip = offset;
    while (skip >= g_volume.bytes_per_cluster) {
        u32 next = 0;
        if (!next_cluster(cluster, next)) {
            return false;
        }
        cluster = next;
        skip -= g_volume.bytes_per_cluster;
    }

    u8* output = static_cast<u8*>(buffer);
    usize copied = 0;
    while (copied < bytes && valid_cluster(cluster)) {
        if (!read_cluster(cluster, g_cluster)) {
            return false;
        }
        usize available_in_cluster = g_volume.bytes_per_cluster - skip;
        usize take = bytes - copied;
        if (take > available_in_cluster) {
            take = available_in_cluster;
        }
        memcpy(output + copied, g_cluster + skip, take);
        copied += take;
        skip = 0;
        if (copied == bytes) {
            break;
        }
        u32 next = 0;
        if (!next_cluster(cluster, next)) {
            break;
        }
        cluster = next;
    }
    read = copied;
    return copied == bytes;
}

bool write_at(Entry& entry, const Location& location, usize offset,
              const void* buffer, usize bytes, usize& written)
{
    written = 0;
    if (!select_volume(entry.volume) || entry.directory ||
        buffer == nullptr || bytes == 0 || offset > 0xFFFFFFFFULL ||
        bytes > 0xFFFFFFFFULL - offset) {
        return false;
    }

    const usize end = offset + bytes;
    const usize cluster_bytes = g_volume.bytes_per_cluster;
    const u32 old_first = entry.first_cluster;
    const usize old_size = entry.size;

    u32 old_count = 0;
    u32 old_last = 0;
    if (old_first != 0 && !chain_clusters(old_first, old_count, old_last)) {
        return false;
    }
    (void)old_last;

    u32 first = old_first;
    if (first == 0) {
        if (!allocate_cluster(first)) {
            return false;
        }
        entry.first_cluster = first;
    }

    const u32 needed =
        static_cast<u32>((end + cluster_bytes - 1) / cluster_bytes);
    u32 last = 0;
    if (!reserve_clusters(first, needed, last)) {
        if (old_first == 0) {
            (void)free_chain(first);
            entry.first_cluster = 0;
        } else {
            (void)trim_chain(old_first, old_count);
        }
        return false;
    }
    (void)last;

    auto rollback = [&]() {
        if (old_first == 0) {
            (void)free_chain(first);
            entry.first_cluster = 0;
        } else {
            (void)trim_chain(old_first, old_count);
        }
    };

    u32 cluster = first;
    usize skip = offset;
    while (skip >= cluster_bytes) {
        u32 next = 0;
        if (!next_cluster(cluster, next)) {
            rollback();
            return false;
        }
        cluster = next;
        skip -= cluster_bytes;
    }

    if (offset > old_size && !zero_range(first, old_size, offset)) {
        rollback();
        return false;
    }

    const u8* input = static_cast<const u8*>(buffer);
    usize copied = 0;
    while (copied < bytes) {
        usize take = bytes - copied;
        const usize room = cluster_bytes - skip;
        if (take > room) {
            take = room;
        }
        if (skip == 0 && take == cluster_bytes) {
            if (!write_cluster(cluster, input + copied)) {
                rollback();
                return false;
            }
        } else {
            if (!read_cluster(cluster, g_cluster)) {
                rollback();
                return false;
            }
            memcpy(g_cluster + skip, input + copied, take);
            if (!write_cluster(cluster, g_cluster)) {
                rollback();
                return false;
            }
        }
        copied += take;
        skip = 0;
        if (copied < bytes) {
            u32 next = 0;
            if (!next_cluster(cluster, next)) {
                rollback();
                return false;
            }
            cluster = next;
        }
    }

    const usize new_size = end > old_size ? end : old_size;
    if (new_size != old_size || first != old_first) {
        if (!update_short_entry(location.parent_cluster, location.ordinal,
                                first, static_cast<u32>(new_size))) {
            rollback();
            return false;
        }
        entry.size = static_cast<u32>(new_size);
    }
    entry.first_cluster = first;
    written = bytes;
    (void)synchronize();
    return true;
}

bool truncate(Entry& entry, const Location& location, usize size)
{
    if (!select_volume(entry.volume) || entry.directory ||
        size > 0xFFFFFFFFULL) {
        return false;
    }
    const u32 old_first = entry.first_cluster;
    const usize old_size = entry.size;
    if (size == old_size) {
        return true;
    }
    const usize cluster_bytes = g_volume.bytes_per_cluster;

    if (size == 0) {
        // Publish the empty entry first: after a crash the FAT may hold
        // unreachable clusters, but the file never points at freed ones.
        if (!update_short_entry(location.parent_cluster, location.ordinal, 0,
                                0)) {
            return false;
        }
        entry.first_cluster = 0;
        entry.size = 0;
        if (old_first != 0) {
            (void)free_chain(old_first);
        }
        (void)synchronize();
        return true;
    }

    if (size < old_size) {
        u32 count = 0;
        u32 last = 0;
        if (old_first == 0 || !chain_clusters(old_first, count, last)) {
            return false;
        }
        (void)count;
        const u32 keep = static_cast<u32>(
            (size + cluster_bytes - 1) / cluster_bytes);
        if (!update_short_entry(location.parent_cluster, location.ordinal,
                                old_first, static_cast<u32>(size))) {
            return false;
        }
        entry.size = static_cast<u32>(size);
        if (!trim_chain(old_first, keep)) {
            return false;
        }

        // Zero the unused tail of the final cluster so a later extend can
        // never expose bytes from the truncated region.
        u32 tail = old_first;
        for (u32 index = 1; index < keep; ++index) {
            u32 next = 0;
            if (!next_cluster(tail, next)) {
                return false;
            }
            tail = next;
        }
        const usize used = size % cluster_bytes;
        if (used != 0) {
            if (!read_cluster(tail, g_cluster)) {
                return false;
            }
            memset(g_cluster + used, 0, cluster_bytes - used);
            if (!write_cluster(tail, g_cluster)) {
                return false;
            }
        }
        (void)synchronize();
        return true;
    }

    // Grow.
    u32 old_count = 0;
    u32 old_last = 0;
    if (old_first != 0 && !chain_clusters(old_first, old_count, old_last)) {
        return false;
    }
    (void)old_last;

    u32 first = old_first;
    if (first == 0) {
        if (!allocate_cluster(first)) {
            return false;
        }
    }
    const u32 needed = static_cast<u32>(
        (size + cluster_bytes - 1) / cluster_bytes);
    u32 last = 0;
    if (!reserve_clusters(first, needed, last)) {
        if (old_first == 0) {
            (void)free_chain(first);
        } else {
            (void)trim_chain(old_first, old_count);
        }
        return false;
    }
    (void)last;

    // Zero the newly exposed tail of the previous final cluster.
    const usize boundary = old_size % cluster_bytes;
    if (boundary != 0) {
        u32 tail = first;
        for (usize skip = old_size / cluster_bytes; skip != 0; --skip) {
            u32 next = 0;
            if (!next_cluster(tail, next)) {
                return false;
            }
            tail = next;
        }
        if (!read_cluster(tail, g_cluster)) {
            return false;
        }
        memset(g_cluster + boundary, 0, cluster_bytes - boundary);
        if (!write_cluster(tail, g_cluster)) {
            return false;
        }
    }

    if (!update_short_entry(location.parent_cluster, location.ordinal, first,
                            static_cast<u32>(size))) {
        if (old_first == 0) {
            (void)free_chain(first);
        } else {
            (void)trim_chain(old_first, old_count);
        }
        return false;
    }
    entry.first_cluster = first;
    entry.size = static_cast<u32>(size);
    (void)synchronize();
    return true;
}

const char* last_error()
{
    return g_error;
}

bool synchronize()
{
    Volume* saved_ptr = g_volume_ptr;
    const u32 saved_index = g_current_volume;
    bool ok = true;
    for (u32 index = 0; index < MAX_VOLUMES; ++index) {
        if (!g_volumes[index].active || !g_volumes[index].fsinfo_dirty) {
            continue;
        }
        focus_volume(index);
        if (!write_fsinfo()) {
            ok = false;
        } else {
            g_volumes[index].fsinfo_dirty = false;
        }
    }
    if (saved_ptr != nullptr) {
        g_volume_ptr = saved_ptr;
        g_current_volume = saved_index;
    } else {
        focus_volume(0);
    }
    return ok;
}

} // namespace fat32
} // namespace cu
