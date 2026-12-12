#include "bundle.hpp"

#include "lib.hpp"
#include "sha256.hpp"

namespace cu {
namespace bundle {

namespace {

static_assert(sizeof(CuMbHeader) == CU_MB_HEADER_SIZE, "CuMB header layout changed");
static_assert(sizeof(CuMbEntry) == CU_MB_ENTRY_SIZE, "CuMB entry layout changed");

const char* g_error = "";

bool fail(const char* message)
{
    g_error = message;
    return false;
}

} // namespace

bool parse(const u8* blob, usize size, View& out)
{
    g_error = "";
    out.header = nullptr;
    out.count = 0;
    if (blob == nullptr || size < CU_MB_HEADER_SIZE) {
        return fail("CuMB is smaller than its header");
    }
    const CuMbHeader& header = *reinterpret_cast<const CuMbHeader*>(blob);
    if (memcmp(header.magic, CU_MB_MAGIC, 4) != 0) {
        return fail("bad CuMB magic");
    }
    if (header.version != 1 || header.header_size != CU_MB_HEADER_SIZE) {
        return fail("unsupported CuMB version or header size");
    }
    if (header.entry_size != CU_MB_ENTRY_SIZE ||
        header.toc_offset != CU_MB_HEADER_SIZE) {
        return fail("bad CuMB table layout");
    }
    if (header.total_size != size) {
        return fail("CuMB total_size does not match the blob");
    }
    if (header.count == 0 || header.count > MAX_MODULES) {
        return fail("bad CuMB module count");
    }
    const u64 table_end = static_cast<u64>(header.toc_offset) +
                          static_cast<u64>(header.count) * header.entry_size;
    if (table_end > size) {
        return fail("CuMB table outside the blob");
    }

    out.header = &header;
    out.count = header.count;
    for (u32 index = 0; index < header.count; ++index) {
        const CuMbEntry& raw = *reinterpret_cast<const CuMbEntry*>(
            blob + header.toc_offset + index * header.entry_size);
        char name_buffer[49];
        memcpy(name_buffer, raw.name, 48);
        name_buffer[48] = '\0';
        const usize name_length = strlen(name_buffer);
        if (name_length == 0 || name_length >= 48) {
            return fail("CuMB module name is empty or unterminated");
        }
        if (raw.flags != CU_MB_ENTRY_REQUIRED && raw.flags != CU_MB_ENTRY_OPTIONAL) {
            return fail("CuMB module flags are invalid");
        }
        if (raw.slot >= CU_MODULE_SLOT_COUNT) {
            return fail("CuMB module slot is outside the window");
        }
        if (raw.offset < table_end || (raw.offset & 15) != 0 ||
            raw.offset + raw.size > size || raw.size == 0) {
            return fail("CuMB module image range is invalid");
        }
        u8 digest[sha256::DIGEST_SIZE];
        sha256::hash(blob + raw.offset, static_cast<usize>(raw.size), digest);
        if (memcmp(digest, raw.sha256, sha256::DIGEST_SIZE) != 0) {
            return fail("CuMB module hash mismatch");
        }

        Entry& entry = out.entries[index];
        entry.name = reinterpret_cast<const char*>(raw.name);
        entry.flags = raw.flags;
        entry.slot = raw.slot;
        entry.image = blob + raw.offset;
        entry.size = raw.size;
        if (!cupack::parse(entry.image, static_cast<usize>(entry.size), entry.module)) {
            g_error = cupack::last_error();
            return false;
        }
        if (strcmp(entry.name, entry.module.name) != 0) {
            return fail("CuMB name does not match module.tab name");
        }
        if (entry.module.header->image_base !=
            CU_MODULE_SLOT_BASE + static_cast<u64>(raw.slot) * CU_MODULE_SLOT_SIZE) {
            return fail("module image_base does not match its bundle slot");
        }

        for (u32 previous = 0; previous < index; ++previous) {
            const Entry& other = out.entries[previous];
            if (strcmp(other.name, entry.name) == 0) {
                return fail("duplicate CuMB module name");
            }
            if (other.slot == entry.slot) {
                return fail("duplicate CuMB module slot");
            }
            const u64 other_start = static_cast<u64>(
                other.image - blob);
            const u64 entry_start = static_cast<u64>(entry.image - blob);
            if (entry_start < other_start + other.size &&
                other_start < entry_start + entry.size) {
                return fail("CuMB module images overlap");
            }
        }
    }
    return true;
}

const char* last_error()
{
    return g_error;
}

} // namespace bundle
} // namespace cu
