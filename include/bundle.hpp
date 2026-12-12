#pragma once

#include "cu/module_format.h"
#include "cupack.hpp"

#include "types.hpp"

namespace cu {
namespace bundle {

constexpr u32 MAX_MODULES = CU_MODULE_SLOT_COUNT;

struct Entry {
    const char* name;
    u32 flags;
    u32 slot;
    const u8* image;
    u64 size;
    cupack::ModuleView module;
};

struct View {
    const CuMbHeader* header;
    u32 count;
    Entry entries[MAX_MODULES];
};

// Validates the embedded CuMB and every contained CuKM. The bundle lives in
// the kernel image, so all returned pointers remain valid for the kernel's
// lifetime.
bool parse(const u8* blob, usize size, View& out);

const char* last_error();

} // namespace bundle
} // namespace cu
