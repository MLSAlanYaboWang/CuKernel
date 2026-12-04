#pragma once

#include "types.hpp"

namespace cu {
namespace module {

struct Info {
    u32 id;
    const char* name;
    const char* version;
    u32 slot;
    u64 base;
    u64 capabilities;
    bool started;
};

// Parses the embedded CuMB, validates every CuKM, maps it into its fixed
// slot, and runs the module init/start phases. Call after vmm::initialize and
// heap::initialize. Returns false on the first required module failure; the
// kernel may continue with the modules that did load.
bool initialize();

u32 count();
const Info* info(u32 index);

// Prints the loaded module table through the console.
void list();

} // namespace module
} // namespace cu
