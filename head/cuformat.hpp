#pragma once

#include "types.hpp"

namespace cu {
namespace cuformat {

constexpr u32 MAX_SEGMENTS = 16;
constexpr u32 MAX_MEMBERS = 32;
constexpr u32 MAX_BLOCKS = 256;
constexpr u32 MAX_BLOCK_IDS = 512;
constexpr usize MAX_IMAGE_BYTES = 8ULL * 1024 * 1024;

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
    u8* data; // owned heap buffer, null for BSS
};

struct Image {
    u8 magic[64];
    u32 kind;
    u32 flags;
    u32 abi;
    u32 segment_count;
    Segment segments[MAX_SEGMENTS];
    u32 entry_segment;
    u64 entry_offset;
    u64 entry_address;
    u32 symbol_count;
    u32 reloc_count;
    u8* manifest;
    usize manifest_size;
    u8* strings;
    usize strings_size;
};

// Parses an MXA-packaged CuEx. The input buffer may be released after load
// returns; every member the image needs is copied into heap-owned buffers.
bool load(const u8* blob, usize size, Image& image, const char** error = nullptr);

// Releases the buffers owned by load.
void release(Image& image);

const char* last_error();

} // namespace cuformat
} // namespace cu
