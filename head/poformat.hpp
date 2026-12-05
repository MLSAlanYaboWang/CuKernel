#pragma once

#include "types.hpp"

namespace cu {
namespace poformat {

constexpr usize HEADER_SIZE = 128;
constexpr usize MEMBER_SIZE = 128;
constexpr u32 MAX_MEMBERS = 16;
constexpr u32 MAX_DEPTH = 4;

constexpr u16 KIND_POEX = 1;
constexpr u16 KIND_PODL = 2;

// PoEx header flags.
// FLAG_PLANG marks an image produced by PCom: instead of entering the CuEx
// at its _start runtime, the loader resolves PLANG_ENTRY_SYMBOL (the C
// symbol emitted for module main / class main / function main) and enters
// there.  The wrapper exits through the CuKernel syscall ABI itself.
constexpr u32 FLAG_PLANG = 1u << 0;
constexpr const char* PLANG_ENTRY_SYMBOL = "main";

constexpr u16 MEMBER_CUEX = 1;
constexpr u16 MEMBER_CUDL = 2;
constexpr u16 MEMBER_POEX = 3;
constexpr u16 MEMBER_PODL = 4;

struct __attribute__((packed)) Header {
    char magic[4];
    u16 version;
    u16 kind;
    u16 header_size;
    u16 member_count;
    u32 flags;
    u32 entry_index;
    u64 total_size;
    u64 member_table_offset;
    u8 reserved[92];
};

struct __attribute__((packed)) MemberRecord {
    char name[48];
    u16 kind;
    u16 flags;
    u32 reserved0;
    u64 offset;
    u64 size;
    u64 image_base;
    u8 sha256[32];
    u8 reserved[16];
};

struct Member {
    const char* name;
    u16 kind;
    u16 flags;
    u64 offset;
    u64 size;
    u64 image_base;
    const u8* data;
};

struct Package {
    const Header* header;
    u16 kind;
    u32 entry_index;
    u32 member_count;
    Member members[MAX_MEMBERS];
};

// Validates a PoEx/PoDL container and its member hashes. CuEx members are
// checked for the MXA magic; nested Po members for their own magic/kind.
// CuDL members are recognized but rejected until the dynamic linker lands.
bool parse(const u8* blob, usize size, Package& out);

const char* last_error();

} // namespace poformat
} // namespace cu
