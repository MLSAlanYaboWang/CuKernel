#include "dtb.hpp"
#include "types.hpp"

namespace cu {
namespace dtb {

namespace {

constexpr u32 FDT_MAGIC = 0xD00DFEEDU;
constexpr u32 FDT_BEGIN_NODE = 1;
constexpr u32 FDT_END_NODE = 2;
constexpr u32 FDT_PROP = 3;
constexpr u32 FDT_NOP = 4;
constexpr u32 FDT_END = 9;
constexpr u32 MAX_DEPTH = 16;

bool g_parse_ok = false;
bool g_external_handoff = false;
uptr g_last_blob = 0;

u32 read_be32(const u8* data)
{
    return (static_cast<u32>(data[0]) << 24) |
           (static_cast<u32>(data[1]) << 16) |
           (static_cast<u32>(data[2]) << 8) |
           static_cast<u32>(data[3]);
}

u64 read_cells(const u8* data, u32 cells)
{
    u64 value = 0;
    for (u32 index = 0; index < cells; ++index) {
        value = (value << 32) | read_be32(data + index * 4);
    }
    return value;
}

u32 align_four(u32 value)
{
    return (value + 3) & ~static_cast<u32>(3);
}

bool string_equals(const char* left, const char* right)
{
    u32 index = 0;
    while (left[index] != '\0' && right[index] != '\0') {
        if (left[index] != right[index]) {
            return false;
        }
        ++index;
    }
    return left[index] == right[index];
}

bool name_is_memory(const char* name)
{
    const char* prefix = "memory";
    for (u32 index = 0; index < 6; ++index) {
        if (name[index] != prefix[index]) {
            return false;
        }
    }
    return name[6] == '\0' || name[6] == '@';
}

} // namespace

bool parse(const void* blob, BootInfo& info, MemoryMapEntry* entries,
           u32 capacity, u32& count)
{
    g_parse_ok = false;
    g_last_blob = reinterpret_cast<uptr>(blob);
    count = 0;
    if (blob == nullptr) {
        return false;
    }

    const u8* base = static_cast<const u8*>(blob);
    const u32 total = read_be32(base + 4);
    const u32 struct_offset = read_be32(base + 8);
    const u32 strings_offset = read_be32(base + 12);
    if (read_be32(base) != FDT_MAGIC || total < 40 ||
        struct_offset >= total || strings_offset >= total) {
        return false;
    }

    const u8* structure = base + struct_offset;
    const char* strings = reinterpret_cast<const char*>(base + strings_offset);
    u32 cursor = 0;
    u32 depth = 0;
    u32 address_cells = 2;
    u32 size_cells = 2;
    bool node_is_memory[MAX_DEPTH] = {};
    bool found_memory = false;

    for (;;) {
        const u32 token = read_be32(structure + cursor);
        cursor += 4;

        if (token == FDT_BEGIN_NODE) {
            const char* name = reinterpret_cast<const char*>(structure + cursor);
            u32 length = 0;
            while (name[length] != '\0') {
                ++length;
            }
            cursor = align_four(cursor + length + 1);
            ++depth;
            if (depth >= MAX_DEPTH) {
                return false;
            }
            node_is_memory[depth] = depth == 2 && name_is_memory(name);
            continue;
        }

        if (token == FDT_END_NODE) {
            if (depth == 0) {
                return false;
            }
            node_is_memory[depth] = false;
            --depth;
            continue;
        }

        if (token == FDT_PROP) {
            const u32 length = read_be32(structure + cursor);
            cursor += 4;
            const u32 name_offset = read_be32(structure + cursor);
            cursor += 4;
            const u8* value = structure + cursor;
            cursor = align_four(cursor + length);
            const char* property = strings + name_offset;

            if (depth == 1 && string_equals(property, "#address-cells") &&
                length >= 4) {
                address_cells = read_be32(value);
            } else if (depth == 1 &&
                       string_equals(property, "#size-cells") && length >= 4) {
                size_cells = read_be32(value);
            } else if (depth == 2 && node_is_memory[depth] &&
                       string_equals(property, "reg")) {
                if (address_cells == 0 || address_cells > 2 ||
                    size_cells > 2) {
                    return false;
                }
                const u32 cells = address_cells + size_cells;
                const u32 step = cells * 4;
                for (u32 offset = 0; offset + step <= length; offset += step) {
                    const u64 address = read_cells(value + offset, address_cells);
                    const u64 size = read_cells(
                        value + offset + address_cells * 4, size_cells);
                    if (size == 0) {
                        continue;
                    }
                    if (count >= capacity) {
                        return false;
                    }
                    entries[count].base = address;
                    entries[count].length = size;
                    entries[count].type = MEMORY_TYPE_USABLE;
                    entries[count].acpi_extended_attributes = 0;
                    ++count;
                    found_memory = true;
                }
            }
            continue;
        }

        if (token == FDT_NOP) {
            continue;
        }

        if (token == FDT_END) {
            break;
        }

        return false;
    }

    if (!found_memory) {
        return false;
    }

    // The device tree lives in RAM; keep the frame allocator away from it.
    if (count < capacity) {
        entries[count].base = reinterpret_cast<uptr>(blob);
        entries[count].length = total;
        entries[count].type = MEMORY_TYPE_RESERVED;
        entries[count].acpi_extended_attributes = 0;
        ++count;
    }

    info.memory_map_count = count;
    g_parse_ok = true;
    return true;
}

bool parse_ok()
{
    return g_parse_ok;
}

void mark_external_handoff()
{
    g_external_handoff = true;
}

bool external_handoff()
{
    return g_external_handoff;
}

uptr last_blob()
{
    return g_last_blob;
}

} // namespace dtb
} // namespace cu
