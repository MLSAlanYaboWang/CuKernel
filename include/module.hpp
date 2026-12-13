#pragma once

#include "cu/service.h"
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
    const void* descriptor;
    void* blob;
    usize blob_size;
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

// Looks a published service up in the core registry.
bool lookup_service(const char* name, CuService& out);

// Runs every self-test registered with the cu.test service.  Returns false
// when cu.test is not loaded or publishes an incompatible vtable.
bool run_tests(u32& passed, u32& failed);

// Loads one CuKM image from the mounted filesystem at its fixed slot base.
// The module is initialized and started exactly like a bundle module.
bool load_file(const char* path);

// Stops and unmaps a module by name.  Core services that own kernel state
// (cu.memory) are refused.
bool unload(const char* name);

} // namespace module
} // namespace cu
