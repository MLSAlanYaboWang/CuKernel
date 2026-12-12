#pragma once

#include "AMD64/types.hpp"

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

// Initializes the core boot heap. The full kernel heap is owned by the
// CuMemory module; bind_service switches allocation to its vtable.
bool initialize();

// Called by the module loader after CuMemory publishes cu.memory.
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
