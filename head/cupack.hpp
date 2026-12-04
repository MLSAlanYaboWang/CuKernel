#pragma once

#include "cu/module_format.h"

#include "types.hpp"

namespace cu {
namespace cupack {

constexpr usize MAX_SEGMENTS = CU_KM_MAX_SEGMENTS;

struct SegmentView {
    u32 flags;
    u64 vaddr;
    u64 file_size;
    u64 mem_size;
    u64 align;
    const u8* data;
};

struct ModuleView {
    const CuKmHeader* header;
    const CuModuleTab* module_tab;
    u64 capability_mask;
    u32 segment_count;
    SegmentView segments[MAX_SEGMENTS];
    const char* name;
    const char* version;
    const char* load_symbol;
};

// Validates a CuKM v1 fixed-base image and exposes views into the blob. The
// blob must remain alive while the caller uses the views; the kernel module
// bundle is part of the kernel image and therefore satisfies that lifetime.
bool parse(const u8* blob, usize size, ModuleView& out);

const char* last_error();

} // namespace cupack
} // namespace cu
