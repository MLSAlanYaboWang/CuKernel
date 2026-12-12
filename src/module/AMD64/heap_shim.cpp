#include "heap.hpp"

#include "cu/memory.h"
#include "lib.hpp"
#include "types.hpp"

namespace cu {
namespace heap {

namespace {

constexpr usize BOOT_HEAP_BYTES = 64 * 1024;
constexpr usize ALIGNMENT = 16;

alignas(16) u8 g_boot_heap[BOOT_HEAP_BYTES];
usize g_boot_used = 0;
usize g_boot_allocations = 0;
const CuMemoryVtable* g_memory = nullptr;

void* boot_allocate(usize size)
{
    if (size == 0) {
        return nullptr;
    }
    const usize aligned = (size + ALIGNMENT - 1) & ~(ALIGNMENT - 1);
    if (aligned > BOOT_HEAP_BYTES - g_boot_used) {
        return nullptr;
    }
    void* pointer = g_boot_heap + g_boot_used;
    g_boot_used += aligned;
    g_boot_allocations++;
    return pointer;
}

void boot_statistics(Statistics& out)
{
    out.virtual_base = reinterpret_cast<u64>(g_boot_heap);
    out.mapped_bytes = BOOT_HEAP_BYTES;
    out.used_bytes = g_boot_used;
    out.free_bytes = BOOT_HEAP_BYTES - g_boot_used;
    out.largest_free = out.free_bytes;
    out.free_blocks = out.free_bytes != 0 ? 1 : 0;
    out.allocated_blocks = g_boot_allocations;
    out.allocation_count = g_boot_allocations;
}

} // namespace

bool initialize()
{
    g_boot_used = 0;
    g_boot_allocations = 0;
    g_memory = nullptr;
    return true;
}

void bind_service(const void* vtable)
{
    if (vtable == nullptr) {
        return;
    }
    const CuMemoryVtable* memory = static_cast<const CuMemoryVtable*>(vtable);
    if (memory->struct_size < sizeof(CuMemoryVtable) || memory->alloc == nullptr ||
        memory->free == nullptr || memory->statistics == nullptr) {
        return;
    }
    g_memory = memory;
}

void* allocate(usize size)
{
    if (size == 0) {
        return nullptr;
    }
    if (g_memory != nullptr) {
        return g_memory->alloc(static_cast<CuU64>(size), ALIGNMENT);
    }
    return boot_allocate(size);
}

void deallocate(void* pointer)
{
    if (pointer == nullptr || g_memory == nullptr) {
        return;
    }
    g_memory->free(pointer);
}

Statistics statistics()
{
    Statistics out = {};
    if (g_memory != nullptr) {
        CuHeapStatistics stats = {};
        if (g_memory->statistics(&stats) == CU_OK) {
            out.virtual_base = stats.virtual_base;
            out.mapped_bytes = static_cast<usize>(stats.mapped_bytes);
            out.used_bytes = static_cast<usize>(stats.used_bytes);
            out.free_bytes = static_cast<usize>(stats.free_bytes);
            out.largest_free = static_cast<usize>(stats.largest_free);
            out.free_blocks = static_cast<usize>(stats.free_blocks);
            out.allocated_blocks = static_cast<usize>(stats.allocated_blocks);
            out.allocation_count = static_cast<usize>(stats.allocation_count);
            return out;
        }
    }
    boot_statistics(out);
    return out;
}

} // namespace heap
} // namespace cu
