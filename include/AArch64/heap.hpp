#pragma once

#include "types.hpp"

namespace cu {
namespace heap {

// Kernel heap statistics. All sizes are bytes.
struct Statistics {
    u64 virtual_base;
    usize mapped_bytes;
    usize used_bytes;
    usize free_bytes;
    usize largest_free;
    usize free_blocks;
    usize allocated_blocks;
    usize allocation_count;
};

// Reserves the heap's virtual region, maps the first growth chunk, and runs
// an in-kernel self-test of allocation, growth, alignment, and coalescing.
// Call after vmm::initialize. Fails if the self-test does not hold.
bool initialize();

// Called by the module loader after CuMemory publishes cu.memory.  Once
// bound, allocation forwards to the module-owned heap; the in-kernel heap
// remains available for the boot path and for early diagnostics.
void bind_service(const void* vtable);

// Returns a 16-byte aligned block of at least `size` bytes, or nullptr.
// Backing frames are allocated lazily; allocation is first-fit over the free
// list with block splitting. Zero-size allocations return nullptr.
void* allocate(usize);

// Returns a block obtained from allocate. A null pointer and a double free
// are ignored. Adjacent free blocks are coalesced.
void deallocate(void*);

Statistics statistics();

} // namespace heap
} // namespace cu
