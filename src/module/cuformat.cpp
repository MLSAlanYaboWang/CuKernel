#include "cuformat.hpp"
#include "console.hpp"
#include "heap.hpp"
#include "lib.hpp"
#include "types.hpp"

namespace cu {
namespace cuformat {

namespace {

constexpr u8 MXA_MAGIC[8] = {'M', 'X', 'A', 0, 0, 0, 0, 0};
constexpr u64 MXA_FIXED_HEADER_SIZE = 40;
constexpr u64 MXA_BLOCK_HEADER_SIZE = 8;
constexpr u16 MXA_VERSION = 1;
constexpr u16 MXA_FEATURE_ENCRYPTED = 1 << 0;
constexpr u16 MXA_FEATURE_MULTIVOLUME = 1 << 2;

constexpr u8 CUEX_MAGIC[8] = {'C', 'U', 'E', 'X', 0, 0, 0, 0};
constexpr u32 CUMF_MAGIC = 0x464D5543; // 'CUMF'
constexpr u16 CUEX_FORMAT_VERSION = 1;
constexpr u16 CUEX_KIND_EXECUTABLE = 1;
constexpr u16 CUDL_KIND_LIBRARY = 2;
constexpr u8 CUDL_MAGIC[8] = {'C', 'U', 'D', 'L', 0, 0, 0, 0};
constexpr u16 CUEX_HEADER_SIZE = 64;
constexpr u32 SYM_GLOBAL = 0x1;
constexpr u32 SYM_WEAK = 0x2;
constexpr u32 SYM_FUNC = 0x4;
constexpr u32 SYM_OBJECT = 0x8;
constexpr u16 CUEX_FLAG_SIGNED = 0x1;
constexpr u16 CUEX_FLAG_PIE = 0x2;
constexpr u16 CUEX_FLAG_STRIPPED = 0x4;
constexpr u32 CUEX_MANIFEST_HEADER_SIZE = 96;
constexpr u32 CUEX_SEGMENT_RECORD_SIZE = 40;
constexpr u32 CUEX_SYMBOL_RECORD_SIZE = 32;
constexpr u32 CUEX_RELOC_RECORD_SIZE = 32;
constexpr u32 CUEX_IMPORT_RECORD_SIZE = 16;
constexpr u32 CUEX_EXPORT_RECORD_SIZE = 16;
constexpr u32 CUEX_DEPEND_RECORD_SIZE = 16;

char g_error[192] = "no error";

bool fail(const char* message)
{
    usize index = 0;
    if (message != nullptr) {
        while (message[index] != '\0' && index + 1 < sizeof(g_error)) {
            g_error[index] = message[index];
            ++index;
        }
    }
    g_error[index] = '\0';
    return false;
}

u16 read_u16(const u8* data, usize offset)
{
    return static_cast<u16>(data[offset]) |
           static_cast<u16>(static_cast<u16>(data[offset + 1]) << 8);
}

u32 read_u32(const u8* data, usize offset)
{
    return static_cast<u32>(data[offset]) |
           (static_cast<u32>(data[offset + 1]) << 8) |
           (static_cast<u32>(data[offset + 2]) << 16) |
           (static_cast<u32>(data[offset + 3]) << 24);
}

u64 read_u64(const u8* data, usize offset)
{
    u64 value = 0;
    for (u32 index = 0; index < 8; ++index) {
        value |= static_cast<u64>(data[offset + index]) << (index * 8);
    }
    return value;
}

bool is_power_of_two(u64 value)
{
    return value != 0 && (value & (value - 1)) == 0;
}

const char* string_at(const u8* table, usize size, u32 offset)
{
    if (table == nullptr || offset >= size) {
        return nullptr;
    }
    usize length = 0;
    while (static_cast<usize>(offset) + length < size) {
        if (table[offset + length] == '\0') {
            return reinterpret_cast<const char*>(table + offset);
        }
        ++length;
    }
    return nullptr;
}

void copy_name(char* output, usize capacity, const char* source)
{
    usize index = 0;
    if (source != nullptr) {
        while (source[index] != '\0' && index + 1 < capacity) {
            output[index] = source[index];
            ++index;
        }
    }
    output[index] = '\0';
}

bool valid_name(const char* name)
{
    return name != nullptr && name[0] != '\0' &&
           strlen(name) < MAX_SYMBOL_NAME;
}

// ---------------------------------------------------------------------------
// Minimal definite-length CBOR reader (the MXA writer emits canonical CBOR)
// ---------------------------------------------------------------------------

struct CborReader {
    const u8* data;
    usize size;
    usize position;
    u32 depth;

    bool read_byte(u8& value)
    {
        if (position >= size) {
            return fail("CBOR: unexpected end of input");
        }
        value = data[position++];
        return true;
    }

    bool read_argument(u8 additional, u64& value)
    {
        if (additional < 24) {
            value = additional;
            return true;
        }
        if (additional == 24) {
            u8 byte = 0;
            if (!read_byte(byte)) {
                return false;
            }
            value = byte;
            return true;
        }
        if (additional == 25 || additional == 26 || additional == 27) {
            const u32 bytes = additional == 25 ? 2 : (additional == 26 ? 4 : 8);
            if (size - position < bytes) {
                return fail("CBOR: truncated argument");
            }
            value = 0;
            for (u32 index = 0; index < bytes; ++index) {
                value = (value << 8) | data[position + index];
            }
            position += bytes;
            return true;
        }
        return fail("CBOR: indefinite or reserved length is not supported");
    }

    bool read_header(u8& major, u64& value)
    {
        u8 initial = 0;
        if (!read_byte(initial)) {
            return false;
        }
        major = static_cast<u8>(initial >> 5);
        const u8 additional = static_cast<u8>(initial & 0x1F);
        if (major == 7) {
            if (additional == 24) {
                u8 byte = 0;
                if (!read_byte(byte)) {
                    return false;
                }
                value = byte;
                return true;
            }
            if (additional == 25) {
                if (size - position < 2) {
                    return fail("CBOR: truncated simple value");
                }
                position += 2;
                value = additional;
                return true;
            }
            if (additional == 26) {
                if (size - position < 4) {
                    return fail("CBOR: truncated float");
                }
                position += 4;
                value = additional;
                return true;
            }
            if (additional == 27) {
                if (size - position < 8) {
                    return fail("CBOR: truncated double");
                }
                position += 8;
                value = additional;
                return true;
            }
            if (additional == 31) {
                return fail("CBOR: break code is not supported");
            }
            value = additional;
            return true;
        }
        return read_argument(additional, value);
    }

    bool skip()
    {
        if (depth >= 32) {
            return fail("CBOR: nesting limit exceeded");
        }
        ++depth;
        u8 major = 0;
        u64 value = 0;
        bool ok = read_header(major, value);
        if (ok) {
            if (major == 2 || major == 3) {
                if (value > size - position) {
                    ok = fail("CBOR: string runs past the input");
                } else {
                    position += static_cast<usize>(value);
                }
            } else if (major == 4) {
                if (value > 4096) {
                    ok = fail("CBOR: array is too large");
                }
                for (u64 index = 0; index < value && ok; ++index) {
                    ok = skip();
                }
            } else if (major == 5) {
                if (value > 4096) {
                    ok = fail("CBOR: map is too large");
                }
                for (u64 index = 0; index < value && ok; ++index) {
                    ok = skip();
                    if (ok) {
                        ok = skip();
                    }
                }
            } else if (major == 6) {
                ok = skip();
            } else if (major > 7) {
                ok = fail("CBOR: invalid major type");
            }
        }
        --depth;
        return ok;
    }

    bool read_uint(u64& value)
    {
        u8 major = 0;
        if (!read_header(major, value)) {
            return false;
        }
        if (major != 0) {
            return fail("CBOR: expected an unsigned integer");
        }
        return true;
    }

    bool read_text(const u8*& text, u64& length)
    {
        u8 major = 0;
        if (!read_header(major, length)) {
            return false;
        }
        if (major != 3) {
            return fail("CBOR: expected a text string");
        }
        if (length > size - position) {
            return fail("CBOR: text string runs past the input");
        }
        text = data + position;
        position += static_cast<usize>(length);
        return true;
    }

    bool read_array(u64& count)
    {
        u8 major = 0;
        if (!read_header(major, count)) {
            return false;
        }
        if (major != 4) {
            return fail("CBOR: expected an array");
        }
        return true;
    }

    bool read_map(u64& count)
    {
        u8 major = 0;
        if (!read_header(major, count)) {
            return false;
        }
        if (major != 5) {
            return fail("CBOR: expected a map");
        }
        return true;
    }
};

bool key_equals(const u8* text, u64 length, const char* expected)
{
    usize index = 0;
    while (expected[index] != '\0') {
        if (index >= length || text[index] != static_cast<u8>(expected[index])) {
            return false;
        }
        ++index;
    }
    return index == length;
}

// ---------------------------------------------------------------------------
// MXA container
// ---------------------------------------------------------------------------

struct MxaBlock {
    u64 offset;
    u32 payload_length;
};

struct MxaMember {
    char path[64];
    u64 size;
    u32 block_start;
    u32 block_count;
};

struct MxaArchive {
    const u8* data;
    usize size;
    u64 meta_offset;
    u64 meta_length;
    u64 index_offset;
    u64 index_length;
    MxaMember members[MAX_MEMBERS];
    u32 member_count;
    MxaBlock blocks[MAX_BLOCKS];
    u32 block_count;
    u32 block_ids[MAX_BLOCK_IDS];
    u32 block_id_count;
};

bool parse_header(MxaArchive& archive, const u8* data, usize size)
{
    CborReader reader{data, size, 0, 0};
    u64 count = 0;
    if (!reader.read_map(count)) {
        return false;
    }
    bool have_meta = false;
    bool have_index = false;
    for (u64 index = 0; index < count; ++index) {
        const u8* key = nullptr;
        u64 key_length = 0;
        if (!reader.read_text(key, key_length)) {
            return false;
        }
        if (key_equals(key, key_length, "meta_offset")) {
            if (!reader.read_uint(archive.meta_offset)) {
                return false;
            }
            have_meta = true;
        } else if (key_equals(key, key_length, "meta_length")) {
            if (!reader.read_uint(archive.meta_length)) {
                return false;
            }
        } else if (key_equals(key, key_length, "index_offset")) {
            if (!reader.read_uint(archive.index_offset)) {
                return false;
            }
            have_index = true;
        } else if (key_equals(key, key_length, "index_length")) {
            if (!reader.read_uint(archive.index_length)) {
                return false;
            }
        } else if (key_equals(key, key_length, "comp_algo")) {
            const u8* value = nullptr;
            u64 length = 0;
            if (!reader.read_text(value, length)) {
                return false;
            }
            if (!key_equals(value, length, "raw") &&
                !key_equals(value, length, "none")) {
                return fail("MXA: compressed members are not supported");
            }
        } else {
            if (!reader.skip()) {
                return false;
            }
        }
    }
    if (!have_meta || !have_index) {
        return fail("MXA: header is missing metadata or index offsets");
    }
    if (archive.meta_offset > archive.size ||
        archive.meta_length > archive.size - archive.meta_offset) {
        return fail("MXA: metadata range is out of bounds");
    }
    if (archive.index_offset > archive.size ||
        archive.index_length > archive.size - archive.index_offset) {
        return fail("MXA: index range is out of bounds");
    }
    return true;
}

bool parse_metadata(MxaArchive& archive, const u8* data, usize size)
{
    CborReader reader{data, size, 0, 0};
    u64 map_count = 0;
    if (!reader.read_map(map_count)) {
        return false;
    }
    for (u64 index = 0; index < map_count; ++index) {
        const u8* key = nullptr;
        u64 key_length = 0;
        if (!reader.read_text(key, key_length)) {
            return false;
        }
        if (!key_equals(key, key_length, "files")) {
            if (!reader.skip()) {
                return false;
            }
            continue;
        }
        u64 file_count = 0;
        if (!reader.read_array(file_count)) {
            return false;
        }
        if (file_count > MAX_MEMBERS) {
            return fail("MXA: too many members");
        }
        for (u64 file = 0; file < file_count; ++file) {
            MxaMember& member = archive.members[archive.member_count];
            member.path[0] = '\0';
            member.size = 0;
            member.block_start = archive.block_id_count;
            member.block_count = 0;
            u64 fields = 0;
            if (!reader.read_map(fields)) {
                return false;
            }
            for (u64 field = 0; field < fields; ++field) {
                const u8* field_key = nullptr;
                u64 field_length = 0;
                if (!reader.read_text(field_key, field_length)) {
                    return false;
                }
                if (key_equals(field_key, field_length, "path")) {
                    const u8* path = nullptr;
                    u64 path_length = 0;
                    if (!reader.read_text(path, path_length)) {
                        return false;
                    }
                    if (path_length >= sizeof(member.path)) {
                        return fail("MXA: member path is too long");
                    }
                    memcpy(member.path, path, static_cast<usize>(path_length));
                    member.path[path_length] = '\0';
                } else if (key_equals(field_key, field_length, "size")) {
                    if (!reader.read_uint(member.size)) {
                        return false;
                    }
                } else if (key_equals(field_key, field_length, "blocks")) {
                    u64 block_count = 0;
                    if (!reader.read_array(block_count)) {
                        return false;
                    }
                    if (block_count > MAX_BLOCK_IDS - archive.block_id_count) {
                        return fail("MXA: too many block references");
                    }
                    member.block_start = archive.block_id_count;
                    for (u64 block = 0; block < block_count; ++block) {
                        u64 id = 0;
                        if (!reader.read_uint(id) || id > 0xFFFFFFFFULL) {
                            return false;
                        }
                        archive.block_ids[archive.block_id_count++] =
                            static_cast<u32>(id);
                        ++member.block_count;
                    }
                } else {
                    if (!reader.skip()) {
                        return false;
                    }
                }
            }
            if (member.path[0] == '\0') {
                return fail("MXA: member is missing a path");
            }
            ++archive.member_count;
        }
    }
    return true;
}

bool parse_index(MxaArchive& archive, const u8* data, usize size)
{
    CborReader reader{data, size, 0, 0};
    u64 map_count = 0;
    if (!reader.read_map(map_count)) {
        return false;
    }
    for (u64 index = 0; index < map_count; ++index) {
        const u8* key = nullptr;
        u64 key_length = 0;
        if (!reader.read_text(key, key_length)) {
            return false;
        }
        if (!key_equals(key, key_length, "blocks")) {
            if (!reader.skip()) {
                return false;
            }
            continue;
        }
        u64 count = 0;
        if (!reader.read_array(count)) {
            return false;
        }
        if (count > MAX_BLOCKS) {
            return fail("MXA: too many blocks");
        }
        for (u64 block = 0; block < count; ++block) {
            u64 fields = 0;
            if (!reader.read_map(fields)) {
                return false;
            }
            u64 id = 0xFFFFFFFFULL;
            u64 offset = 0;
            u64 compressed_length = 0;
            for (u64 field = 0; field < fields; ++field) {
                const u8* field_key = nullptr;
                u64 field_length = 0;
                if (!reader.read_text(field_key, field_length)) {
                    return false;
                }
                if (key_equals(field_key, field_length, "id")) {
                    if (!reader.read_uint(id)) {
                        return false;
                    }
                } else if (key_equals(field_key, field_length, "offset")) {
                    if (!reader.read_uint(offset)) {
                        return false;
                    }
                } else if (key_equals(field_key, field_length, "clen")) {
                    if (!reader.read_uint(compressed_length)) {
                        return false;
                    }
                } else {
                    if (!reader.skip()) {
                        return false;
                    }
                }
            }
            if (id >= MAX_BLOCKS || compressed_length < MXA_BLOCK_HEADER_SIZE) {
                return fail("MXA: invalid block index entry");
            }
            if (offset > archive.size ||
                compressed_length > archive.size - offset) {
                return fail("MXA: block range is out of bounds");
            }
            const usize block_offset = static_cast<usize>(offset);
            const u32 payload_length =
                read_u32(archive.data, block_offset);
            const u8 algorithm = archive.data[block_offset + 4];
            if (algorithm != 0) {
                return fail("MXA: compressed blocks are not supported");
            }
            if (static_cast<u64>(payload_length) + MXA_BLOCK_HEADER_SIZE !=
                compressed_length) {
                return fail("MXA: block header length disagrees with the index");
            }
            archive.blocks[id].offset = offset;
            archive.blocks[id].payload_length = payload_length;
            if (id + 1 > archive.block_count) {
                archive.block_count = static_cast<u32>(id + 1);
            }
        }
    }
    return true;
}

bool parse_mxa(MxaArchive& archive, const u8* blob, usize size)
{
    memset(&archive, 0, sizeof(archive));
    archive.data = blob;
    archive.size = size;
    if (blob == nullptr || size < MXA_FIXED_HEADER_SIZE) {
        return fail("MXA: file is too small");
    }
    if (memcmp(blob, MXA_MAGIC, 8) != 0) {
        return fail("MXA: bad magic");
    }
    const u16 version = read_u16(blob, 8);
    const u16 feature_flags = read_u16(blob, 10);
    const u32 header_offset = read_u32(blob, 12);
    const u64 header_length = read_u64(blob, 16);
    const u64 first_block_offset = read_u64(blob, 24);
    const u64 index_offset_fast = read_u64(blob, 32);
    if (version != MXA_VERSION) {
        return fail("MXA: unsupported container version");
    }
    if (feature_flags & (MXA_FEATURE_ENCRYPTED | MXA_FEATURE_MULTIVOLUME)) {
        return fail("MXA: encrypted or multi-volume containers are not supported");
    }
    if (header_offset != MXA_FIXED_HEADER_SIZE ||
        header_length > size - header_offset) {
        return fail("MXA: invalid header range");
    }
    if (first_block_offset > size || index_offset_fast > size) {
        return fail("MXA: invalid container offsets");
    }
    if (!parse_header(archive, blob + header_offset,
                      static_cast<usize>(header_length))) {
        return false;
    }
    if (archive.index_offset != index_offset_fast ||
        archive.index_offset + archive.index_length + 64 !=
            static_cast<u64>(size)) {
        return fail("MXA: index and footer layout is invalid");
    }
    if (!parse_metadata(archive, blob + archive.meta_offset,
                        static_cast<usize>(archive.meta_length))) {
        return false;
    }
    if (!parse_index(archive, blob + archive.index_offset,
                     static_cast<usize>(archive.index_length))) {
        return false;
    }
    return true;
}

const MxaMember* find_member(const MxaArchive& archive, const char* path)
{
    for (u32 index = 0; index < archive.member_count; ++index) {
        if (strcmp(archive.members[index].path, path) == 0) {
            return &archive.members[index];
        }
    }
    return nullptr;
}

bool read_member(const MxaArchive& archive, const char* path, u8* destination,
                 usize capacity, usize& out_size)
{
    const MxaMember* member = find_member(archive, path);
    if (member == nullptr) {
        return fail("MXA: required member is missing");
    }
    if (member->size > capacity) {
        return fail("MXA: member is larger than its destination");
    }
    if (member->size == 0) {
        out_size = 0;
        return true;
    }
    u64 written = 0;
    for (u32 index = 0; index < member->block_count && written < member->size;
         ++index) {
        const u32 id = archive.block_ids[member->block_start + index];
        if (id >= archive.block_count) {
            return fail("MXA: block id is out of bounds");
        }
        const MxaBlock& block = archive.blocks[id];
        const u64 remaining = member->size - written;
        const u64 copy = block.payload_length < remaining
                             ? block.payload_length
                             : remaining;
        if (block.offset + MXA_BLOCK_HEADER_SIZE + copy > archive.size) {
            return fail("MXA: block payload is out of bounds");
        }
        memcpy(destination + written,
               archive.data + block.offset + MXA_BLOCK_HEADER_SIZE,
               static_cast<usize>(copy));
        written += copy;
    }
    if (written != member->size) {
        return fail("MXA: member blocks are shorter than its declared size");
    }
    out_size = static_cast<usize>(member->size);
    return true;
}

bool read_member_alloc(const MxaArchive& archive, const char* path, u8*& buffer,
                       usize& size)
{
    const MxaMember* member = find_member(archive, path);
    if (member == nullptr) {
        return fail("MXA: required member is missing");
    }
    if (member->size > MAX_IMAGE_BYTES) {
        return fail("MXA: member exceeds the loader limit");
    }
    buffer = nullptr;
    if (member->size != 0) {
        buffer = static_cast<u8*>(heap::allocate(static_cast<usize>(member->size)));
        if (buffer == nullptr) {
            return fail("MXA: out of memory for a member");
        }
    }
    usize read = 0;
    if (!read_member(archive, path, buffer, static_cast<usize>(member->size),
                     read)) {
        if (buffer != nullptr) {
            heap::deallocate(buffer);
        }
        return false;
    }
    size = read;
    return true;
}

bool image_fail(Image& image, const char* message)
{
    release(image);
    return fail(message);
}

} // namespace

const char* symbol_name(const Image& image, u32 symbol)
{
    if (symbol >= image.symbol_count) {
        return nullptr;
    }
    return image.symbols[symbol].name;
}

bool symbol_address(const Image& image, u32 symbol, u64 load_base,
                    u64& address)
{
    address = 0;
    if (symbol >= image.symbol_count) {
        return false;
    }
    const Symbol& entry = image.symbols[symbol];
    if (entry.segment == 0xFFFFFFFFU ||
        entry.segment >= image.segment_count) {
        return false;
    }
    address = load_base + image.segments[entry.segment].vaddr + entry.value;
    return true;
}

bool find_symbol(const Image& image, const char* name, u64& address)
{
    address = 0;
    if (name == nullptr) {
        return false;
    }
    for (u32 index = 0; index < image.symbol_count; ++index) {
        const Symbol& symbol = image.symbols[index];
        if (strcmp(symbol.name, name) != 0 ||
            symbol.segment >= image.segment_count) {
            continue;
        }
        const Segment& segment = image.segments[symbol.segment];
        if ((segment.flags & SEGMENT_EXEC) == 0 ||
            symbol.value >= segment.mem_size) {
            return false;
        }
        address = segment.vaddr + symbol.value;
        return true;
    }
    return false;
}

bool apply_relocations(const Image& image, u64 load_base,
                       SymbolResolver resolver, void* resolver_context,
                       RelocationWriter writer, void* writer_context)
{
    if (writer == nullptr) {
        return false;
    }
    for (u32 index = 0; index < image.reloc_count; ++index) {
        const Relocation& reloc = image.relocations[index];
        if (reloc.segment >= image.segment_count) {
            return false;
        }
        const Segment& segment = image.segments[reloc.segment];
        const u64 place = load_base + segment.vaddr + reloc.offset;
        u64 symbol_value = 0;
        if (reloc.symbol != 0xFFFFFFFFU) {
            if (reloc.symbol >= image.symbol_count) {
                return false;
            }
            const Symbol& symbol = image.symbols[reloc.symbol];
            if (!symbol_address(image, reloc.symbol, load_base,
                                symbol_value)) {
                bool resolved = false;
                if (resolver != nullptr) {
                    resolved = resolver(symbol.name, symbol_value,
                                        resolver_context);
                }
                if (!resolved && (symbol.flags & SYM_WEAK) == 0) {
                    return false;
                }
                if (!resolved) {
                    symbol_value = 0;
                }
            }
        }

        u64 bytes = 0;
        usize width = 4;
        switch (reloc.type) {
        case RELOC_RELATIVE64:
            bytes = load_base + static_cast<u64>(reloc.addend);
            width = 8;
            break;
        case RELOC_ABS64:
            bytes = symbol_value + static_cast<u64>(reloc.addend);
            width = 8;
            break;
        case RELOC_ABS32:
            bytes = (symbol_value + static_cast<u64>(reloc.addend)) &
                    0xFFFFFFFFULL;
            width = 4;
            break;
        case RELOC_PC32:
        case RELOC_PLT32: {
            const i64 value = static_cast<i64>(symbol_value) + reloc.addend -
                              static_cast<i64>(place);
            if (value < -0x80000000LL || value > 0x7FFFFFFFLL) {
                return false;
            }
            bytes = static_cast<u64>(value) & 0xFFFFFFFFULL;
            width = 4;
            break;
        }
        default:
            return false;
        }
        if (!writer(place, &bytes, width, writer_context)) {
            return false;
        }
    }
    return true;
}

bool extract_member(const u8* blob, usize size, const char* path, u8* out,
                    usize capacity, usize& written)
{
    g_error[0] = 0;
    written = 0;
    if (blob == nullptr || path == nullptr || out == nullptr) {
        return fail("MXA: invalid extraction arguments");
    }
    auto* archive = static_cast<MxaArchive*>(heap::allocate(sizeof(MxaArchive)));
    if (archive == nullptr) {
        return fail("MXA: out of memory for the member index");
    }
    const bool parsed = parse_mxa(*archive, blob, size);
    const bool ok = parsed && read_member(*archive, path, out, capacity, written);
    heap::deallocate(archive);
    return ok;
}

bool visit_members(const u8* blob, usize size, MemberVisitor visitor,
                   void* context)
{
    g_error[0] = 0;
    if (blob == nullptr || visitor == nullptr) {
        return fail("MXA: invalid member visitor arguments");
    }
    auto* archive = static_cast<MxaArchive*>(heap::allocate(sizeof(MxaArchive)));
    if (archive == nullptr) {
        return fail("MXA: out of memory for the member index");
    }
    if (!parse_mxa(*archive, blob, size)) {
        heap::deallocate(archive);
        return false;
    }
    for (u32 index = 0; index < archive->member_count; ++index) {
        const MxaMember& member = archive->members[index];
        if (!visitor(member.path, member.size, context)) {
            break;
        }
    }
    heap::deallocate(archive);
    return true;
}

const char* last_error()
{
    return g_error;
}

void release(Image& image)
{
    if (image.manifest != nullptr) {
        heap::deallocate(image.manifest);
    }
    if (image.strings != nullptr) {
        heap::deallocate(image.strings);
    }
    for (u32 index = 0; index < image.segment_count; ++index) {
        if (image.segments[index].data != nullptr) {
            heap::deallocate(image.segments[index].data);
        }
    }
    memset(&image, 0, sizeof(image));
    image.entry_segment = 0xFFFFFFFFU;
}

bool load(const u8* blob, usize size, Image& image, const char** error)
{
    memset(&image, 0, sizeof(image));
    image.entry_segment = 0xFFFFFFFFU;
    if (error != nullptr) {
        *error = nullptr;
    }

    if (blob == nullptr || size < MXA_FIXED_HEADER_SIZE) {
        fail("image is empty or truncated");
        if (error != nullptr) {
            *error = g_error;
        }
        return false;
    }
    if (size > MAX_IMAGE_BYTES) {
        fail("image exceeds the loader limit");
        if (error != nullptr) {
            *error = g_error;
        }
        return false;
    }

    MxaArchive archive;
    if (!parse_mxa(archive, blob, size)) {
        if (error != nullptr) {
            *error = g_error;
        }
        return false;
    }

    usize read = 0;
    if (!read_member(archive, "root/magic", image.magic, sizeof(image.magic),
                     read) ||
        read != sizeof(image.magic)) {
        if (error != nullptr) {
            *error = g_error;
        }
        return false;
    }

    const bool is_cuex = memcmp(image.magic, CUEX_MAGIC, 8) == 0;
    const bool is_cudl = memcmp(image.magic, CUDL_MAGIC, 8) == 0;
    if (!is_cuex && !is_cudl) {
        fail("CuEx: bad magic");
        if (error != nullptr) {
            *error = g_error;
        }
        return false;
    }
    const u16 magic_version = read_u16(image.magic, 8);
    const u16 header_size = read_u16(image.magic, 10);
    const u16 kind = read_u16(image.magic, 12);
    const u16 flags = read_u16(image.magic, 14);
    const u32 abi = read_u32(image.magic, 16);
    const u32 manifest_size = read_u32(image.magic, 20);
    const u32 string_size = read_u32(image.magic, 24);
    const u32 entry_segment = read_u32(image.magic, 28);
    const u64 entry_offset = read_u64(image.magic, 32);
    const u32 kernel_abi = read_u32(image.magic, 40);
    const u16 arch = read_u16(image.magic, 44);
    const u16 sys = read_u16(image.magic, 46);

    if (magic_version != CUEX_FORMAT_VERSION || header_size != CUEX_HEADER_SIZE ||
        (kind != CUEX_KIND_EXECUTABLE && kind != CUDL_KIND_LIBRARY)) {
        fail("CuEx: unsupported header");
        if (error != nullptr) {
            *error = g_error;
        }
        return false;
    }
    if ((flags & static_cast<u16>(~(CUEX_FLAG_SIGNED | CUEX_FLAG_PIE |
                                   CUEX_FLAG_STRIPPED))) != 0) {
        fail("CuEx: unknown header flags");
        if (error != nullptr) {
            *error = g_error;
        }
        return false;
    }
    if (abi != 1 || kernel_abi != 0) {
        fail("CuEx: unsupported ABI");
        if (error != nullptr) {
            *error = g_error;
        }
        return false;
    }
    if (arch > 2 || sys > 3) {
        fail("CuEx: invalid arch or sys field");
        if (error != nullptr) {
            *error = g_error;
        }
        return false;
    }
#if defined(__x86_64__)
    const u16 native_arch = 1;
#elif defined(__aarch64__)
    const u16 native_arch = 2;
#else
    const u16 native_arch = 0;
#endif
    if (arch != 0 && arch != native_arch) {
        fail("CuEx: architecture mismatch");
        if (error != nullptr) {
            *error = g_error;
        }
        return false;
    }
    if (sys != 0 && sys != 1) {
        fail("CuEx: system ABI is not native Cu");
        if (error != nullptr) {
            *error = g_error;
        }
        return false;
    }
    if (manifest_size > MAX_IMAGE_BYTES || string_size > MAX_IMAGE_BYTES) {
        fail("CuEx: manifest or string table is too large");
        if (error != nullptr) {
            *error = g_error;
        }
        return false;
    }

    if ((kind == CUEX_KIND_EXECUTABLE && !is_cuex) ||
        (kind == CUDL_KIND_LIBRARY && !is_cudl)) {
        fail("CuEx: magic and kind disagree");
        if (error != nullptr) {
            *error = g_error;
        }
        return false;
    }
    image.kind = kind;
    image.flags = flags;
    image.abi = abi;
    image.arch = arch;
    image.sys = sys;
    image.pie = (flags & CUEX_FLAG_PIE) != 0;
    image.image_base = 0;
    image.entry_segment = entry_segment;
    image.entry_offset = entry_offset;

    if (!read_member_alloc(archive, "root/manifest", image.manifest,
                           image.manifest_size)) {
        release(image);
        if (error != nullptr) {
            *error = g_error;
        }
        return false;
    }
    if (image.manifest_size != manifest_size) {
        return image_fail(image, "CuEx: manifest size disagrees with CuMagic");
    }
    if (!read_member_alloc(archive, "root/strings", image.strings,
                           image.strings_size)) {
        release(image);
        if (error != nullptr) {
            *error = g_error;
        }
        return false;
    }
    if (image.strings_size != string_size) {
        return image_fail(image, "CuEx: string table size disagrees with CuMagic");
    }

    if (image.manifest_size < CUEX_MANIFEST_HEADER_SIZE) {
        return image_fail(image, "CuEx: manifest is truncated");
    }
    const u8* manifest = image.manifest;
    if (read_u32(manifest, 0) != CUMF_MAGIC) {
        return image_fail(image, "CuEx: bad manifest magic");
    }
    const u16 manifest_version = read_u16(manifest, 4);
    const u16 manifest_kind = read_u16(manifest, 6);
    const u32 manifest_total = read_u32(manifest, 8);
    const u32 manifest_flags = read_u32(manifest, 12);
    const u32 manifest_string_size = read_u32(manifest, 16);
    const u32 segment_count = read_u32(manifest, 20);
    const u32 segment_table = read_u32(manifest, 24);
    const u32 symbol_count = read_u32(manifest, 28);
    const u32 symbol_table = read_u32(manifest, 32);
    const u32 reloc_count = read_u32(manifest, 36);
    const u32 reloc_table = read_u32(manifest, 40);
    const u32 import_count = read_u32(manifest, 44);
    const u32 import_table = read_u32(manifest, 48);
    const u32 export_count = read_u32(manifest, 52);
    const u32 export_table = read_u32(manifest, 56);
    const u32 dep_count = read_u32(manifest, 60);
    const u32 dep_table = read_u32(manifest, 64);
    const u32 cap_count = read_u32(manifest, 68);
    const u32 manifest_abi = read_u32(manifest, 88);

    if (manifest_version != CUEX_FORMAT_VERSION ||
        manifest_kind != kind || manifest_total != manifest_size ||
        manifest_flags != 0 || manifest_string_size != string_size ||
        manifest_abi != 1) {
        console::printf("cuformat: version=%u kind=%u total=%u size=%u "
                        "flags=%u mstrings=%u strings=%u abi=%u\n",
                        static_cast<unsigned>(manifest_version),
                        static_cast<unsigned>(manifest_kind),
                        static_cast<unsigned>(manifest_total),
                        static_cast<unsigned>(manifest_size),
                        static_cast<unsigned>(manifest_flags),
                        static_cast<unsigned>(manifest_string_size),
                        static_cast<unsigned>(string_size),
                        static_cast<unsigned>(manifest_abi));
        return image_fail(image, "CuEx: malformed manifest header");
    }
    if (segment_count == 0 || segment_count > MAX_SEGMENTS) {
        return image_fail(image, "CuEx: invalid segment count");
    }
    if (cap_count != 0) {
        return image_fail(image, "CuEx: user capabilities are not supported");
    }
    if (symbol_count > MAX_SYMBOLS || reloc_count > MAX_RELOCATIONS ||
        import_count > MAX_IMPORTS || export_count > MAX_EXPORTS ||
        dep_count > MAX_DEPENDENCIES) {
        return image_fail(image, "CuEx: dynamic table exceeds the loader limit");
    }
    if (segment_table > manifest_size ||
        segment_count >
            (manifest_size - segment_table) / CUEX_SEGMENT_RECORD_SIZE) {
        return image_fail(image, "CuEx: segment table is out of bounds");
    }
    if (symbol_count != 0 &&
        (symbol_table > manifest_size ||
         symbol_count >
             (manifest_size - symbol_table) / CUEX_SYMBOL_RECORD_SIZE)) {
        return image_fail(image, "CuEx: symbol table is out of bounds");
    }
    if (reloc_count != 0 &&
        (reloc_table > manifest_size ||
         reloc_count >
             (manifest_size - reloc_table) / CUEX_RELOC_RECORD_SIZE)) {
        return image_fail(image, "CuEx: relocation table is out of bounds");
    }
    if (import_count != 0 &&
        (import_table > manifest_size ||
         import_count >
             (manifest_size - import_table) / CUEX_IMPORT_RECORD_SIZE)) {
        return image_fail(image, "CuEx: import table is out of bounds");
    }
    if (export_count != 0 &&
        (export_table > manifest_size ||
         export_count >
             (manifest_size - export_table) / CUEX_EXPORT_RECORD_SIZE)) {
        return image_fail(image, "CuEx: export table is out of bounds");
    }
    if (dep_count != 0 &&
        (dep_table > manifest_size ||
         dep_count >
             (manifest_size - dep_table) / CUEX_DEPEND_RECORD_SIZE)) {
        return image_fail(image, "CuEx: dependency table is out of bounds");
    }

    image.segment_count = segment_count;
    image.symbol_count = 0;
    image.symbol_table = symbol_table;
    image.reloc_count = 0;
    image.import_count = 0;
    image.export_count = 0;
    image.dependency_count = 0;

    for (u32 index = 0; index < segment_count; ++index) {
        const usize offset =
            static_cast<usize>(segment_table) +
            static_cast<usize>(index) * CUEX_SEGMENT_RECORD_SIZE;
        const u32 name_offset = read_u32(manifest, offset);
        const u32 segment_flags = read_u32(manifest, offset + 4);
        const u64 vaddr = read_u64(manifest, offset + 8);
        const u64 file_size = read_u64(manifest, offset + 16);
        const u64 mem_size = read_u64(manifest, offset + 24);
        const u32 align = read_u32(manifest, offset + 32);
        const u32 reserved = read_u32(manifest, offset + 36);

        if (reserved != 0 ||
            (segment_flags & ~(SEGMENT_READ | SEGMENT_WRITE | SEGMENT_EXEC |
                               SEGMENT_BSS)) != 0) {
            return image_fail(image, "CuEx: invalid segment flags");
        }
        if ((segment_flags & SEGMENT_WRITE) &&
            (segment_flags & SEGMENT_EXEC)) {
            return image_fail(image, "CuEx: W+X segment is not allowed");
        }
        if ((segment_flags & SEGMENT_READ) == 0) {
            return image_fail(image, "CuEx: segment is not readable");
        }
        if (!is_power_of_two(align) || align < 16 ||
            (vaddr % align) != 0) {
            return image_fail(image, "CuEx: invalid segment alignment");
        }
        if (file_size > mem_size || file_size > MAX_IMAGE_BYTES) {
            return image_fail(image, "CuEx: invalid segment size");
        }
        const char* name = string_at(image.strings, image.strings_size,
                                     name_offset);
        if (name == nullptr) {
            return image_fail(image, "CuEx: segment name is out of bounds");
        }

        Segment& segment = image.segments[index];
        segment.flags = segment_flags;
        segment.vaddr = vaddr;
        segment.file_size = file_size;
        segment.mem_size = mem_size;
        segment.align = align;
        segment.data = nullptr;

        if (mem_size > MAX_IMAGE_BYTES) {
            return image_fail(image, "CuEx: segment memory image is too large");
        }
        if (mem_size != 0) {
            segment.data = static_cast<u8*>(
                heap::allocate(static_cast<usize>(mem_size)));
            if (segment.data == nullptr) {
                return image_fail(image, "CuEx: out of memory for a segment");
            }
            memset(segment.data, 0, static_cast<usize>(mem_size));
        }
        if (file_size != 0) {
            const MxaMember* member = find_member(archive, name);
            if (member == nullptr) {
                return image_fail(image, "CuEx: segment member is missing");
            }
            if (member->size != file_size) {
                return image_fail(image, "CuEx: segment member size mismatch");
            }
            usize copied = 0;
            if (!read_member(archive, name, segment.data,
                             static_cast<usize>(file_size), copied) ||
                copied != file_size) {
                return image_fail(image, "CuEx: cannot read a segment member");
            }
        }
    }

    for (u32 index = 0; index < symbol_count; ++index) {
        const usize offset = static_cast<usize>(symbol_table) +
            static_cast<usize>(index) * CUEX_SYMBOL_RECORD_SIZE;
        const u32 name_offset = read_u32(manifest, offset);
        const u32 symbol_flags = read_u32(manifest, offset + 4);
        const u32 symbol_segment = read_u32(manifest, offset + 8);
        const u32 reserved = read_u32(manifest, offset + 12);
        const u64 value = read_u64(manifest, offset + 16);
        const u64 size = read_u64(manifest, offset + 24);
        const char* name = string_at(image.strings, image.strings_size,
                                     name_offset);
        if (reserved != 0 || !valid_name(name) ||
            (symbol_flags & ~(SYM_GLOBAL | SYM_WEAK | SYM_FUNC |
                              SYM_OBJECT)) != 0) {
            return image_fail(image, "CuEx: invalid symbol record");
        }
        Symbol& symbol = image.symbols[index];
        copy_name(symbol.name, sizeof(symbol.name), name);
        symbol.flags = symbol_flags;
        symbol.segment = symbol_segment;
        symbol.value = value;
        symbol.size = size;
        if (symbol_segment == 0xFFFFFFFFU) {
            if (value != 0) {
                return image_fail(image, "CuEx: undefined symbol has a value");
            }
        } else {
            if (symbol_segment >= segment_count) {
                return image_fail(image, "CuEx: symbol segment is out of bounds");
            }
            const u64 limit = image.segments[symbol_segment].mem_size;
            if (value > limit || size > limit - value) {
                return image_fail(image, "CuEx: symbol is outside its segment");
            }
        }
    }
    image.symbol_count = symbol_count;

    for (u32 index = 0; index < reloc_count; ++index) {
        const usize offset = static_cast<usize>(reloc_table) +
            static_cast<usize>(index) * CUEX_RELOC_RECORD_SIZE;
        const u32 type = read_u32(manifest, offset);
        const u32 symbol = read_u32(manifest, offset + 4);
        const u32 segment = read_u32(manifest, offset + 8);
        const u32 reserved = read_u32(manifest, offset + 12);
        const u64 target = read_u64(manifest, offset + 16);
        const i64 addend = static_cast<i64>(read_u64(manifest, offset + 24));
        if (reserved != 0 || type < RELOC_ABS64 || type > RELOC_RELATIVE64) {
            return image_fail(image, "CuEx: invalid relocation record");
        }
        if (segment >= segment_count) {
            return image_fail(image, "CuEx: relocation segment is out of bounds");
        }
        if (symbol != 0xFFFFFFFFU && symbol >= symbol_count) {
            return image_fail(image, "CuEx: relocation symbol is out of bounds");
        }
        const u32 width = (type == RELOC_ABS64 || type == RELOC_RELATIVE64)
                              ? 8U : 4U;
        if (target > image.segments[segment].mem_size ||
            width > image.segments[segment].mem_size - target) {
            return image_fail(image, "CuEx: relocation target is out of bounds");
        }
        Relocation& reloc = image.relocations[index];
        reloc.type = type;
        reloc.symbol = symbol;
        reloc.segment = segment;
        reloc.offset = target;
        reloc.addend = addend;
    }
    image.reloc_count = reloc_count;

    for (u32 index = 0; index < import_count; ++index) {
        const usize offset = static_cast<usize>(import_table) +
            static_cast<usize>(index) * CUEX_IMPORT_RECORD_SIZE;
        const u32 name_offset = read_u32(manifest, offset);
        const u32 library_offset = read_u32(manifest, offset + 4);
        const u32 import_flags = read_u32(manifest, offset + 8);
        const u32 reserved = read_u32(manifest, offset + 12);
        const char* name = string_at(image.strings, image.strings_size,
                                     name_offset);
        if (reserved != 0 || !valid_name(name) ||
            (import_flags & ~1U) != 0) {
            return image_fail(image, "CuEx: invalid import record");
        }
        Import& import = image.imports[index];
        copy_name(import.name, sizeof(import.name), name);
        import.library[0] = '\0';
        if (library_offset != 0) {
            const char* library = string_at(image.strings, image.strings_size,
                                            library_offset);
            if (!valid_name(library)) {
                return image_fail(image, "CuEx: import library is invalid");
            }
            copy_name(import.library, sizeof(import.library), library);
        }
        import.weak = (import_flags & 1U) != 0;
    }
    image.import_count = import_count;

    for (u32 index = 0; index < export_count; ++index) {
        const usize offset = static_cast<usize>(export_table) +
            static_cast<usize>(index) * CUEX_EXPORT_RECORD_SIZE;
        const u32 name_offset = read_u32(manifest, offset);
        const u32 symbol = read_u32(manifest, offset + 4);
        const u32 export_flags = read_u32(manifest, offset + 8);
        const u32 reserved = read_u32(manifest, offset + 12);
        const char* name = string_at(image.strings, image.strings_size,
                                     name_offset);
        if (reserved != 0 || export_flags != 0 || !valid_name(name) ||
            symbol >= symbol_count) {
            return image_fail(image, "CuEx: invalid export record");
        }
        Export& entry = image.exports[index];
        copy_name(entry.name, sizeof(entry.name), name);
        entry.symbol = symbol;
    }
    image.export_count = export_count;

    for (u32 index = 0; index < dep_count; ++index) {
        const usize offset = static_cast<usize>(dep_table) +
            static_cast<usize>(index) * CUEX_DEPEND_RECORD_SIZE;
        const u32 name_offset = read_u32(manifest, offset);
        const u32 min_version = read_u32(manifest, offset + 4);
        const u32 depend_flags = read_u32(manifest, offset + 8);
        const u32 reserved = read_u32(manifest, offset + 12);
        const char* name = string_at(image.strings, image.strings_size,
                                     name_offset);
        if (reserved != 0 || min_version != 0 ||
            (depend_flags & ~3U) != 0 || !valid_name(name)) {
            return image_fail(image, "CuEx: invalid dependency record");
        }
        Dependency& dependency = image.dependencies[index];
        copy_name(dependency.soname, sizeof(dependency.soname), name);
        dependency.weak = (depend_flags & 1U) != 0;
    }
    image.dependency_count = dep_count;

    if (entry_segment == 0xFFFFFFFFU) {
        if (kind == CUEX_KIND_EXECUTABLE) {
            return image_fail(image, "CuEx: executable has no entry point");
        }
        image.entry_address = 0;
        return true;
    }
    if (entry_segment >= segment_count) {
        return image_fail(image, "CuEx: entry segment is out of bounds");
    }
    const Segment& entry = image.segments[entry_segment];
    if ((entry.flags & SEGMENT_EXEC) == 0 ||
        entry_offset >= entry.mem_size) {
        return image_fail(image, "CuEx: entry point is not executable");
    }
    image.entry_address = entry.vaddr + entry_offset;
    return true;
}

} // namespace cuformat
} // namespace cu
