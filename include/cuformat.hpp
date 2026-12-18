#pragma once

#include "types.hpp"

namespace cu {
namespace cuformat {

constexpr u32 MAX_SEGMENTS = 32;
constexpr u32 MAX_MEMBERS = 32;
constexpr u32 MAX_BLOCKS = 256;
constexpr u32 MAX_BLOCK_IDS = 512;
constexpr usize MAX_IMAGE_BYTES = 8ULL * 1024 * 1024;

// Dynamic-link records the Beta 1.2 loader understands.  The limits are
// deliberately small: a CuEx/CuDL is a user-mode image, not an ELF shared
// object with tens of thousands of symbols.
constexpr u32 MAX_SYMBOLS = 256;
constexpr u32 MAX_RELOCATIONS = 256;
constexpr u32 MAX_IMPORTS = 256;
constexpr u32 MAX_EXPORTS = 128;
constexpr u32 MAX_DEPENDENCIES = 32;
constexpr usize MAX_SYMBOL_NAME = 64;

enum ImageKind : u32 {
    KIND_CUEX = 1,
    KIND_CUDL = 2,
    KIND_CUSL = 3,
    KIND_CUKM = 4,
};

// CuReloc types (docs/formats/MXA-DRAFT.md section 2.5).
enum RelocationType : u32 {
    RELOC_ABS64 = 1,
    RELOC_ABS32 = 2,
    RELOC_PC32 = 3,
    RELOC_PLT32 = 4,
    RELOC_RELATIVE64 = 5,
};

// CuEx CuSegment.flags.
enum SegmentFlags : u32 {
    SEGMENT_READ = 1,
    SEGMENT_WRITE = 2,
    SEGMENT_EXEC = 4,
    SEGMENT_BSS = 8,
};

struct Segment {
    u32 flags;
    u64 vaddr;
    u64 file_size;
    u64 mem_size;
    u64 align;
    u8* data; // owned heap buffer of mem_size bytes, zero-filled past file_size
};

struct Symbol {
    char name[MAX_SYMBOL_NAME];
    u32 flags;
    u32 segment; // 0xFFFFFFFF = undefined
    u64 value;
    u64 size;
};

struct Relocation {
    u32 type;
    u32 symbol;  // symbol index, 0xFFFFFFFF = none
    u32 segment; // target segment index
    u64 offset;
    i64 addend;
};

struct Import {
    char name[MAX_SYMBOL_NAME];
    char library[MAX_SYMBOL_NAME]; // empty = any library or the kernel
    bool weak;
};

struct Export {
    char name[MAX_SYMBOL_NAME];
    u32 symbol;
};

struct Dependency {
    char soname[MAX_SYMBOL_NAME];
    bool weak;
};

struct Image {
    u8 magic[64];
    u32 kind;
    u32 flags;
    u32 abi;
    u16 arch; // 0 any, 1 x86_64, 2 aarch64
    u16 sys;  // 0 any, 1 cu, 2 posix, 3 nt
    bool pie;
    u64 image_base;
    u32 segment_count;
    Segment segments[MAX_SEGMENTS];
    u32 entry_segment;
    u64 entry_offset;
    u64 entry_address; // link-time address; add the load base for PIE images
    u32 symbol_count;
    u32 symbol_table;
    Symbol symbols[MAX_SYMBOLS];
    u32 reloc_count;
    Relocation relocations[MAX_RELOCATIONS];
    u32 import_count;
    Import imports[MAX_IMPORTS];
    u32 export_count;
    Export exports[MAX_EXPORTS];
    u32 dependency_count;
    Dependency dependencies[MAX_DEPENDENCIES];
    u8* manifest;
    usize manifest_size;
    u8* strings;
    usize strings_size;
};

// Parses an MXA-packaged CuEx/CuDL. The input buffer may be released after
// load returns; every member the image needs is copied into heap-owned
// buffers.  A PIE image has `base == 0`; the caller chooses the load base.
bool load(const u8* blob, usize size, Image& image, const char** error = nullptr);

// Resolves a symbol name to an address inside another loaded image.
using SymbolResolver = bool (*)(const char* name, u64& address, void* context);

// Writes relocated bytes to the final user address.  Returning false fails
// the load; no partially relocated image is entered.
using RelocationWriter = bool (*)(u64 address, const void* data, usize size,
                                  void* context);

// Applies every relocation in the image.  Defined symbols are based on
// `load_base`; undefined symbols are resolved through `resolver`.  The writer
// receives final virtual addresses.
bool apply_relocations(const Image& image, u64 load_base,
                       SymbolResolver resolver, void* resolver_context,
                       RelocationWriter writer, void* writer_context);

// Returns the address of a defined symbol, or false when it is undefined.
bool symbol_address(const Image&, u32 symbol, u64 load_base, u64& address);
const char* symbol_name(const Image&, u32 symbol);

// Copies one member out of an MXA container without interpreting it. Used for
// CuCm command payloads and CuPk package installation.
bool extract_member(const u8* blob, usize size, const char* path, u8* out,
                    usize capacity, usize& written);

// Enumerates MXA members. The callback returns false to stop the walk.
using MemberVisitor = bool (*)(const char* path, u64 size, void* context);
bool visit_members(const u8* blob, usize size, MemberVisitor visitor,
                   void* context);

// Releases the buffers owned by load.
void release(Image& image);

// Resolves a global symbol to its virtual address in the loaded image.
// Returns false when the symbol is absent or is not in an executable segment.
bool find_symbol(const Image& image, const char* name, u64& address);

const char* last_error();

} // namespace cuformat
} // namespace cu
