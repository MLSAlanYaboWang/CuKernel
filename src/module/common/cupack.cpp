#include "cupack.hpp"

#include "lib.hpp"
#include "sha256.hpp"

namespace cu {
namespace cupack {

namespace {

static_assert(sizeof(CuKmHeader) == CU_KM_HEADER_SIZE, "CuKM header layout changed");
static_assert(sizeof(CuKmTocEntry) == CU_KM_TOC_ENTRY_SIZE, "CuKM TOC layout changed");
static_assert(sizeof(CuModuleTab) == CU_KM_MODULE_TAB_SIZE, "CuModuleTab layout changed");
static_assert(sizeof(CuCapabilityTab) == CU_KM_CAPABILITY_TAB_SIZE,
              "CuCapabilityTab layout changed");
static_assert(sizeof(CuBinaryTable) == CU_KM_BINARY_TABLE_SIZE,
              "CuBinaryTable layout changed");
static_assert(sizeof(CuSegmentRecord) == CU_KM_SEGMENT_RECORD_SIZE,
              "CuSegmentRecord layout changed");

const char* g_error = "";

bool fail(const char* message)
{
    g_error = message;
    return false;
}

const char* string_at(const u8* blob, const CuKmHeader& header, u32 offset)
{
    if (offset >= header.string_size) {
        g_error = "string offset outside the string table";
        return nullptr;
    }
    const char* text = reinterpret_cast<const char*>(blob + header.string_offset + offset);
    const usize remaining = static_cast<usize>(header.string_size - offset);
    for (usize index = 0; index < remaining; ++index) {
        if (text[index] == '\0') {
            return text;
        }
    }
    g_error = "unterminated string";
    return nullptr;
}

bool find_member(const u8* blob, const CuKmHeader& header, const char* name,
                 const u8*& data, u64& size)
{
    const usize wanted = strlen(name);
    for (u32 index = 0; index < header.toc_count; ++index) {
        const CuKmTocEntry* entry = reinterpret_cast<const CuKmTocEntry*>(
            blob + header.toc_offset + index * header.toc_entry_size);
        const char* member = string_at(blob, header, entry->name_offset);
        if (member == nullptr) {
            return false;
        }
        if (static_cast<usize>(entry->name_length) == wanted &&
            memcmp(member, name, wanted) == 0) {
            data = blob + entry->offset;
            size = entry->logical_size;
            return true;
        }
    }
    g_error = "required member is missing";
    return false;
}

bool validate_toc(const u8* blob, const CuKmHeader& header)
{
    const u64 toc_end = static_cast<u64>(header.toc_offset) +
                        static_cast<u64>(header.toc_count) * header.toc_entry_size;
    if (toc_end > header.string_offset) {
        return fail("TOC overlaps the string table");
    }
    const char* previous = nullptr;
    for (u32 index = 0; index < header.toc_count; ++index) {
        const CuKmTocEntry* entry = reinterpret_cast<const CuKmTocEntry*>(
            blob + header.toc_offset + index * header.toc_entry_size);
        const char* name = string_at(blob, header, entry->name_offset);
        if (name == nullptr) {
            return false;
        }
        if (static_cast<usize>(entry->name_length) != strlen(name)) {
            return fail("member name length mismatch");
        }
        if (previous != nullptr && strcmp(previous, name) >= 0) {
            return fail("TOC names are not strictly sorted");
        }
        previous = name;
        if (entry->compression != 0) {
            return fail("compressed members are unsupported");
        }
        if (entry->stored_size != entry->logical_size) {
            return fail("member stored/logical size mismatch");
        }
        if (entry->offset < header.data_offset ||
            entry->offset + entry->stored_size > header.file_size) {
            return fail("member outside the data area");
        }
        if (entry->alignment != 0 &&
            (entry->alignment & (entry->alignment - 1)) != 0) {
            return fail("member alignment is not a power of two");
        }
    }
    return true;
}

} // namespace

bool parse(const u8* blob, usize size, ModuleView& out)
{
    g_error = "";
    if (blob == nullptr || size < CU_KM_HEADER_SIZE) {
        return fail("CuKM is smaller than its header");
    }
    const CuKmHeader& header = *reinterpret_cast<const CuKmHeader*>(blob);
    if (memcmp(header.magic, CU_KM_MAGIC, 8) != 0) {
        return fail("bad CuKM magic");
    }
    if (header.format_major != CU_FORMAT_MAJOR ||
        header.format_minor != CU_FORMAT_MINOR) {
        return fail("unsupported CuKM format version");
    }
    if (header.kind != CU_KIND_KM ||
        header.header_size != CU_KM_HEADER_SIZE) {
        return fail("bad CuKM kind or header size");
    }
    if ((header.flags & 0x0004u) == 0) {
        return fail("CuKM lacks the KERNEL flag");
    }
    if (header.abi_major != CU_ABI_MAJOR) {
        return fail("CuKM ABI major mismatch");
    }
    if (header.file_size != size) {
        return fail("CuKM file_size does not match the blob");
    }
    if (header.toc_offset != CU_KM_HEADER_SIZE ||
        header.toc_entry_size != CU_KM_TOC_ENTRY_SIZE) {
        return fail("bad CuKM TOC layout");
    }
    if (header.toc_count == 0 || header.toc_count > 64) {
        return fail("bad CuKM member count");
    }
    if (header.string_offset < header.toc_offset +
            static_cast<u64>(header.toc_count) * header.toc_entry_size ||
        header.string_offset + header.string_size > size) {
        return fail("string table outside the file");
    }
    if (header.data_offset < header.string_offset + header.string_size ||
        header.data_offset > size) {
        return fail("data area outside the file");
    }
    if (header.image_base < CU_MODULE_SLOT_BASE ||
        header.image_base >= CU_MODULE_SLOT_BASE +
            static_cast<u64>(CU_MODULE_SLOT_COUNT) * CU_MODULE_SLOT_SIZE ||
        (header.image_base & (CU_MODULE_SLOT_SIZE - 1)) != 0) {
        return fail("CuKM image_base is not a module slot base");
    }
    if (header.entry_point < header.image_base ||
        header.entry_point >= header.image_base + CU_MODULE_SLOT_SIZE) {
        return fail("CuKM entry point outside its slot");
    }

    u8 header_copy[CU_KM_HEADER_SIZE];
    memcpy(header_copy, blob, CU_KM_HEADER_SIZE);
    memset(header_copy + 112, 0, 32);
    u8 digest[sha256::DIGEST_SIZE];
    sha256::hash(header_copy, CU_KM_HEADER_SIZE, digest);
    if (memcmp(digest, header.header_digest, sha256::DIGEST_SIZE) != 0) {
        return fail("CuKM header digest mismatch");
    }
    if (!validate_toc(blob, header)) {
        return false;
    }

    const u8* module_data = nullptr;
    u64 module_size = 0;
    if (!find_member(blob, header, "module.tab", module_data, module_size)) {
        return false;
    }
    if (module_size < sizeof(CuModuleTab)) {
        return fail("module.tab is too small");
    }
    const CuModuleTab& module = *reinterpret_cast<const CuModuleTab*>(module_data);
    if (module.magic != CU_MODULE_TAB_MAGIC || module.version != 1) {
        return fail("module.tab magic/version mismatch");
    }
    if (module.kernel_abi != CU_MODULE_ABI_MAJOR) {
        return fail("module.tab kernel ABI mismatch");
    }
    const char* name = string_at(blob, header, module.name);
    const char* version = string_at(blob, header, module.version_string);
    const char* load_symbol = string_at(blob, header, module.load_symbol);
    if (name == nullptr || version == nullptr || load_symbol == nullptr) {
        return false;
    }
    if (name[0] == '\0' || version[0] == '\0' || load_symbol[0] == '\0') {
        return fail("module.tab has an empty name/version/load symbol");
    }

    const u8* capability_data = nullptr;
    u64 capability_size = 0;
    if (!find_member(blob, header, "capability.tab", capability_data,
                     capability_size)) {
        return false;
    }
    if (capability_size < sizeof(CuCapabilityTab)) {
        return fail("capability.tab is too small");
    }
    const CuCapabilityTab& capability =
        *reinterpret_cast<const CuCapabilityTab*>(capability_data);
    if (capability.magic != CU_CAPABILITY_TAB_MAGIC || capability.version != 1) {
        return fail("capability.tab magic/version mismatch");
    }

    const u8* binary_data = nullptr;
    u64 binary_size = 0;
    if (!find_member(blob, header, "binary/binary.tab", binary_data, binary_size)) {
        return false;
    }
    if (binary_size < sizeof(CuBinaryTable)) {
        return fail("binary.tab is too small");
    }
    const CuBinaryTable& binary =
        *reinterpret_cast<const CuBinaryTable*>(binary_data);
    if (binary.magic != CU_BINARY_TABLE_MAGIC || binary.version != 1 ||
        binary.entry_size != sizeof(CuSegmentRecord)) {
        return fail("binary.tab magic/version/entry size mismatch");
    }
    if (binary.count == 0 || binary.count > MAX_SEGMENTS ||
        binary_size < sizeof(CuBinaryTable) +
            static_cast<u64>(binary.count) * sizeof(CuSegmentRecord)) {
        return fail("binary.tab segment count is invalid");
    }

    out.header = &header;
    out.module_tab = &module;
    out.capability_mask = capability.mask;
    out.segment_count = binary.count;
    out.name = name;
    out.version = version;
    out.load_symbol = load_symbol;

    bool entry_executable = false;
    for (u32 index = 0; index < binary.count; ++index) {
        const CuSegmentRecord& record =
            *reinterpret_cast<const CuSegmentRecord*>(
                binary_data + sizeof(CuBinaryTable) +
                index * sizeof(CuSegmentRecord));
        if ((record.flags & (CU_SEGMENT_WRITE | CU_SEGMENT_EXEC)) ==
            (CU_SEGMENT_WRITE | CU_SEGMENT_EXEC)) {
            return fail("segment is writable and executable");
        }
        if ((record.flags & (CU_SEGMENT_READ | CU_SEGMENT_EXEC)) == 0) {
            return fail("segment lacks read/execute permission");
        }
        if (record.file_size > record.mem_size) {
            return fail("segment file size exceeds memory size");
        }
        if (record.vaddr < header.image_base ||
            record.vaddr + record.mem_size > header.image_base + CU_MODULE_SLOT_SIZE) {
            return fail("segment outside the module slot");
        }
        if (record.align != 0 && (record.align & (record.align - 1)) != 0) {
            return fail("segment alignment is not a power of two");
        }
        const char* member_name = string_at(blob, header, record.name_offset);
        if (member_name == nullptr) {
            return false;
        }
        const u8* member_data = nullptr;
        u64 member_size = 0;
        if (!find_member(blob, header, member_name, member_data, member_size)) {
            return false;
        }
        if (member_size != record.file_size) {
            return fail("segment member size mismatch");
        }
        SegmentView& segment = out.segments[index];
        segment.flags = record.flags;
        segment.vaddr = record.vaddr;
        segment.file_size = record.file_size;
        segment.mem_size = record.mem_size;
        segment.align = record.align;
        segment.data = member_data;
        if (header.entry_point >= record.vaddr &&
            header.entry_point < record.vaddr + record.mem_size &&
            (record.flags & CU_SEGMENT_EXEC) != 0) {
            entry_executable = true;
        }
        for (u32 previous = 0; previous < index; ++previous) {
            const SegmentView& other = out.segments[previous];
            if (record.vaddr < other.vaddr + other.mem_size &&
                other.vaddr < record.vaddr + record.mem_size) {
                return fail("segments overlap");
            }
        }
    }
    if (!entry_executable) {
        return fail("entry point is not in an executable segment");
    }
    return true;
}

const char* last_error()
{
    return g_error;
}

} // namespace cupack
} // namespace cu
