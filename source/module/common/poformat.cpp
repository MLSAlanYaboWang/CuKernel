#include "poformat.hpp"

#include "lib.hpp"
#include "sha256.hpp"

namespace cu {
namespace poformat {

namespace {

static_assert(sizeof(Header) == HEADER_SIZE, "Po header layout changed");
static_assert(sizeof(MemberRecord) == MEMBER_SIZE, "Po member record layout changed");

const u8 MXA_MAGIC[8] = {'M', 'X', 'A', 0, 0, 0, 0, 0};
const char* g_error = "";

bool fail(const char* message)
{
    g_error = message;
    return false;
}

usize bounded_strlen(const char* text, usize capacity)
{
    for (usize index = 0; index < capacity; ++index) {
        if (text[index] == '\0') {
            return index;
        }
    }
    return capacity;
}

} // namespace

bool parse(const u8* blob, usize size, Package& out)
{
    g_error = "";
    out.header = nullptr;
    out.kind = 0;
    out.entry_index = 0;
    out.member_count = 0;
    if (blob == nullptr || size < HEADER_SIZE) {
        return fail("Po container is smaller than its header");
    }
    const Header& header = *reinterpret_cast<const Header*>(blob);
    const bool is_ex = memcmp(header.magic, "PoEx", 4) == 0;
    const bool is_dl = memcmp(header.magic, "PoDL", 4) == 0;
    if (!is_ex && !is_dl) {
        return fail("bad Po magic");
    }
    if (header.version != 1 || header.header_size != HEADER_SIZE) {
        return fail("unsupported Po version or header size");
    }
    if (header.kind != (is_ex ? KIND_POEX : KIND_PODL)) {
        return fail("Po kind does not match its magic");
    }
    if (header.total_size != size) {
        return fail("Po total_size does not match the blob");
    }
    if (header.member_count == 0 || header.member_count > MAX_MEMBERS) {
        return fail("bad Po member count");
    }
    if (header.member_table_offset != HEADER_SIZE) {
        return fail("bad Po member table offset");
    }
    const u64 table_end = HEADER_SIZE +
        static_cast<u64>(header.member_count) * MEMBER_SIZE;
    if (table_end > size) {
        return fail("Po member table outside the blob");
    }
    if (is_ex) {
        if (header.entry_index >= header.member_count) {
            return fail("PoEx entry index is out of range");
        }
    } else if (header.entry_index != 0xFFFFFFFFU) {
        return fail("PoDL must not declare an entry point");
    }

    out.header = &header;
    out.kind = header.kind;
    out.entry_index = header.entry_index;
    out.member_count = header.member_count;

    for (u32 index = 0; index < header.member_count; ++index) {
        const MemberRecord& record = *reinterpret_cast<const MemberRecord*>(
            blob + header.member_table_offset + index * MEMBER_SIZE);
        const usize name_length = bounded_strlen(record.name, sizeof(record.name));
        if (name_length == 0 || name_length == sizeof(record.name)) {
            return fail("Po member name is empty or unterminated");
        }
        if (record.kind < MEMBER_CUEX || record.kind > MEMBER_PODL) {
            return fail("Po member kind is invalid");
        }
        if (record.flags > 1) {
            return fail("Po member flags are invalid");
        }
        if (record.offset < table_end || (record.offset & 15) != 0 ||
            record.size == 0 || record.offset + record.size > size) {
            return fail("Po member range is invalid");
        }
        const u8* data = blob + record.offset;
        if (record.kind == MEMBER_CUEX) {
            if (record.size < 8 || memcmp(data, MXA_MAGIC, 8) != 0) {
                return fail("Po CuEx member is not an MXA image");
            }
        } else if (record.kind == MEMBER_CUDL) {
            return fail("CuDL members are not supported yet");
        } else {
            if (record.size < 4) {
                return fail("Po nested member is truncated");
            }
            const bool nested_ex = memcmp(data, "PoEx", 4) == 0;
            const bool nested_dl = memcmp(data, "PoDL", 4) == 0;
            if (!nested_ex && !nested_dl) {
                return fail("Po nested member has bad magic");
            }
            if ((record.kind == MEMBER_POEX && !nested_ex) ||
                (record.kind == MEMBER_PODL && !nested_dl)) {
                return fail("Po nested member kind/magic mismatch");
            }
        }
        u8 digest[sha256::DIGEST_SIZE];
        sha256::hash(data, static_cast<usize>(record.size), digest);
        if (memcmp(digest, record.sha256, sha256::DIGEST_SIZE) != 0) {
            return fail("Po member hash mismatch");
        }
        Member& member = out.members[index];
        member.name = record.name;
        member.kind = record.kind;
        member.flags = record.flags;
        member.offset = record.offset;
        member.size = record.size;
        member.image_base = record.image_base;
        member.data = data;
        for (u32 previous = 0; previous < index; ++previous) {
            const Member& other = out.members[previous];
            if (strcmp(other.name, member.name) == 0) {
                return fail("duplicate Po member name");
            }
            if (member.offset < other.offset + other.size &&
                other.offset < member.offset + member.size) {
                return fail("Po member ranges overlap");
            }
        }
    }
    if (is_ex) {
        const Member& entry = out.members[header.entry_index];
        if (entry.kind != MEMBER_CUEX && entry.kind != MEMBER_POEX) {
            return fail("PoEx entry member is not executable");
        }
    }
    return true;
}

const char* last_error()
{
    return g_error;
}

} // namespace poformat
} // namespace cu
