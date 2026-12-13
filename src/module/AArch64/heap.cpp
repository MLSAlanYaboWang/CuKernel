#include "cpu.hpp"
#include "heap.hpp"
#include "lib.hpp"
#include "memory.hpp"
#include "types.hpp"
#include "vmm.hpp"

#include "cu/memory.h"

namespace cu {
namespace heap {

namespace {

// The heap lives just above the 1 GiB higher-half window and outside the VMM
// self-test region at 0xFFFFFFFFC0000000. Growth maps fresh frames into this
// reserved virtual range.
constexpr u64 HEAP_VIRTUAL_BASE = 0xFFFFFFFFC0400000ULL;
constexpr usize HEAP_CAPACITY = 64ULL * 1024 * 1024;
constexpr usize HEAP_ALIGNMENT = 16;
constexpr usize GROWTH_BYTES = 64ULL * 1024;

constexpr usize BLOCK_FREE_FLAG = 1;
constexpr usize MIN_BLOCK_PAYLOAD = HEAP_ALIGNMENT;

struct Block {
    // Total size in bytes including this header. The low bit is set while the
    // block is free; sizes are always multiples of HEAP_ALIGNMENT.
    usize size_and_flags;
    Block* next_free;
};

constexpr usize BLOCK_HEADER_SIZE = sizeof(Block);
constexpr usize MIN_BLOCK_SIZE = BLOCK_HEADER_SIZE + MIN_BLOCK_PAYLOAD;
static_assert(sizeof(Block) == 2 * sizeof(usize), "heap header must be 16 bytes");

Block* g_free_list = nullptr;
u64 g_heap_top = HEAP_VIRTUAL_BASE;
usize g_mapped_bytes = 0;
usize g_used_payload = 0;
usize g_allocated_blocks = 0;
usize g_allocation_count = 0;
bool g_initialized = false;
const CuMemoryVtable* g_memory = nullptr;

class InterruptGuard {
public:
    InterruptGuard() : previous_flags_(cpu_save_flags())
    {
        cpu_cli();
    }

    ~InterruptGuard()
    {
        cpu_restore_flags(previous_flags_);
    }

    InterruptGuard(const InterruptGuard&) = delete;
    InterruptGuard& operator=(const InterruptGuard&) = delete;

private:
    u64 previous_flags_;
};

constexpr usize round_up(usize value, usize alignment)
{
    return (value + alignment - 1) & ~(alignment - 1);
}

usize block_size(const Block* block)
{
    return block->size_and_flags & ~BLOCK_FREE_FLAG;
}

uptr block_address(const Block* block)
{
    return reinterpret_cast<uptr>(block);
}

void* block_payload(Block* block)
{
    return reinterpret_cast<void*>(block_address(block) + BLOCK_HEADER_SIZE);
}

bool payload_is_aligned(const void* pointer)
{
    return (reinterpret_cast<uptr>(pointer) & (HEAP_ALIGNMENT - 1)) == 0;
}

void rollback_mapping(u64 start, usize mapped)
{
    for (usize offset = 0; offset < mapped; offset += PAGE_SIZE) {
        u64 physical = 0;
        if (vmm::translate(start + offset, physical)) {
            (void)vmm::unmap_page(start + offset);
            memory::release_frame(physical);
        }
    }
}

// Inserts a free block in address order and merges it with either neighbour
// when the ranges touch. Free-list order is the only thing needed to find
// adjacency.
void insert_free_block(Block* block)
{
    Block* previous = nullptr;
    Block* current = g_free_list;
    const uptr address = block_address(block);

    while (current != nullptr && block_address(current) < address) {
        previous = current;
        current = current->next_free;
    }

    block->next_free = current;
    if (previous != nullptr) {
        previous->next_free = block;
    } else {
        g_free_list = block;
    }

    if (previous != nullptr &&
        block_address(previous) + block_size(previous) == address) {
        previous->size_and_flags =
            (block_size(previous) + block_size(block)) | BLOCK_FREE_FLAG;
        previous->next_free = block->next_free;
        block = previous;
    }

    Block* following = block->next_free;
    if (following != nullptr &&
        block_address(block) + block_size(block) == block_address(following)) {
        block->size_and_flags =
            (block_size(block) + block_size(following)) | BLOCK_FREE_FLAG;
        block->next_free = following->next_free;
    }
}

Block* take_free_block(usize needed)
{
    Block* previous = nullptr;
    Block* block = g_free_list;

    while (block != nullptr) {
        const usize total = block_size(block);
        if (total >= needed) {
            Block* following = block->next_free;
            if (total - needed >= MIN_BLOCK_SIZE) {
                Block* remainder =
                    reinterpret_cast<Block*>(block_address(block) + needed);
                remainder->size_and_flags =
                    (total - needed) | BLOCK_FREE_FLAG;
                remainder->next_free = following;
                if (previous != nullptr) {
                    previous->next_free = remainder;
                } else {
                    g_free_list = remainder;
                }
                block->size_and_flags = needed;
            } else {
                if (previous != nullptr) {
                    previous->next_free = following;
                } else {
                    g_free_list = following;
                }
                block->size_and_flags = total;
            }

            block->next_free = nullptr;
            ++g_allocated_blocks;
            g_used_payload += block_size(block) - BLOCK_HEADER_SIZE;
            return block;
        }

        previous = block;
        block = block->next_free;
    }

    return nullptr;
}

// Maps at least `minimum` bytes past the current heap top, zeroes the new
// pages, and adds them to the free list. A partial failure unmaps and releases
// every frame added by this call.
bool grow(usize minimum)
{
    const usize used = static_cast<usize>(g_heap_top - HEAP_VIRTUAL_BASE);
    const usize remaining = HEAP_CAPACITY - used;
    if (minimum > remaining) {
        return false;
    }

    usize chunk = minimum > GROWTH_BYTES ? minimum : GROWTH_BYTES;
    chunk = round_up(chunk, PAGE_SIZE);
    if (chunk > remaining) {
        chunk = round_up(minimum, PAGE_SIZE);
    }
    if (chunk > remaining) {
        return false;
    }

    const u64 start = g_heap_top;
    usize mapped = 0;
    while (mapped < chunk) {
        const u64 frame = memory::allocate_frame();
        if (frame == 0) {
            rollback_mapping(start, mapped);
            return false;
        }

        if (!vmm::map_page(start + mapped, frame, vmm::DEFAULT_FLAGS)) {
            memory::release_frame(frame);
            rollback_mapping(start, mapped);
            return false;
        }

        // Touching the new page proves the mapping and gives deterministic
        // contents; newly allocated pages are never handed out uninitialized.
        memset(reinterpret_cast<void*>(static_cast<uptr>(start + mapped)), 0,
               PAGE_SIZE);
        mapped += PAGE_SIZE;
    }

    g_heap_top += chunk;
    g_mapped_bytes += chunk;

    Block* block = reinterpret_cast<Block*>(static_cast<uptr>(start));
    block->size_and_flags = chunk | BLOCK_FREE_FLAG;
    block->next_free = nullptr;
    insert_free_block(block);
    return true;
}

bool self_test()
{
    void* first = allocate(64);
    void* second = allocate(4096);
    if (first == nullptr || second == nullptr || first == second) {
        return false;
    }
    if (!payload_is_aligned(first) || !payload_is_aligned(second)) {
        return false;
    }

    volatile u8* first_bytes = static_cast<volatile u8*>(first);
    volatile u8* second_bytes = static_cast<volatile u8*>(second);
    for (usize index = 0; index < 64; ++index) {
        first_bytes[index] = 0xA5;
    }
    for (usize index = 0; index < 4096; ++index) {
        second_bytes[index] = 0x5A;
    }

    // This allocation cannot fit in the first growth chunk, so it must map
    // additional frames.
    const usize mapped_before = g_mapped_bytes;
    constexpr usize LARGE_SIZE = 256 * 1024;
    void* large = allocate(LARGE_SIZE);
    if (large == nullptr || !payload_is_aligned(large)) {
        return false;
    }
    if (g_mapped_bytes <= mapped_before) {
        return false;
    }

    volatile u8* large_bytes = static_cast<volatile u8*>(large);
    large_bytes[0] = 0xC3;
    large_bytes[LARGE_SIZE / 2] = 0xC3;
    large_bytes[LARGE_SIZE - 1] = 0xC3;
    if (large_bytes[0] != 0xC3 || large_bytes[LARGE_SIZE / 2] != 0xC3 ||
        large_bytes[LARGE_SIZE - 1] != 0xC3) {
        return false;
    }

    // Growing the heap must not disturb earlier allocations.
    for (usize index = 0; index < 64; ++index) {
        if (first_bytes[index] != 0xA5) {
            return false;
        }
    }
    for (usize index = 0; index < 4096; ++index) {
        if (second_bytes[index] != 0x5A) {
            return false;
        }
    }

    deallocate(first);
    deallocate(second);
    deallocate(large);

    const Statistics stats = statistics();
    return stats.used_bytes == 0 && stats.allocated_blocks == 0 &&
           stats.free_blocks == 1 &&
           stats.free_bytes + BLOCK_HEADER_SIZE == stats.mapped_bytes;
}

} // namespace

bool initialize()
{
    if (g_initialized) {
        return false;
    }

    g_free_list = nullptr;
    g_heap_top = HEAP_VIRTUAL_BASE;
    g_mapped_bytes = 0;
    g_used_payload = 0;
    g_allocated_blocks = 0;
    g_allocation_count = 0;
    g_memory = nullptr;
    g_initialized = true;

    return self_test();
}

void bind_service(const void* vtable)
{
    if (vtable == nullptr) {
        return;
    }
    const CuMemoryVtable* memory = static_cast<const CuMemoryVtable*>(vtable);
    if (memory->struct_size < sizeof(CuMemoryVtable) ||
        memory->alloc == nullptr || memory->free == nullptr ||
        memory->statistics == nullptr) {
        return;
    }
    g_memory = memory;
}

void* allocate(usize size)
{
    if (!g_initialized || size == 0 ||
        size > HEAP_CAPACITY - BLOCK_HEADER_SIZE) {
        return nullptr;
    }
    if (g_memory != nullptr) {
        return g_memory->alloc(static_cast<CuU64>(size), HEAP_ALIGNMENT);
    }

    const usize needed = round_up(size + BLOCK_HEADER_SIZE, HEAP_ALIGNMENT);
    InterruptGuard guard;

    for (;;) {
        Block* block = take_free_block(needed);
        if (block != nullptr) {
            ++g_allocation_count;
            return block_payload(block);
        }
        if (!grow(needed)) {
            return nullptr;
        }
    }
}

void deallocate(void* pointer)
{
    if (!g_initialized || pointer == nullptr) {
        return;
    }
    if (g_memory != nullptr) {
        g_memory->free(pointer);
        return;
    }

    const uptr base = static_cast<uptr>(HEAP_VIRTUAL_BASE);
    const uptr address = reinterpret_cast<uptr>(pointer);
    if ((address & (HEAP_ALIGNMENT - 1)) != 0 ||
        address < base + BLOCK_HEADER_SIZE ||
        address >= static_cast<uptr>(g_heap_top)) {
        return;
    }

    Block* block = reinterpret_cast<Block*>(address - BLOCK_HEADER_SIZE);
    if ((block->size_and_flags & BLOCK_FREE_FLAG) != 0) {
        return;
    }

    const usize total = block_size(block);
    if (total < MIN_BLOCK_SIZE || (total & (HEAP_ALIGNMENT - 1)) != 0) {
        return;
    }
    const usize offset = static_cast<usize>(address - base);
    if (total - BLOCK_HEADER_SIZE >
        static_cast<usize>(g_heap_top - HEAP_VIRTUAL_BASE) - offset) {
        return;
    }

    InterruptGuard guard;
    g_used_payload -= total - BLOCK_HEADER_SIZE;
    --g_allocated_blocks;
    block->size_and_flags = total | BLOCK_FREE_FLAG;
    block->next_free = nullptr;
    insert_free_block(block);
}

Statistics statistics()
{
    if (g_memory != nullptr) {
        CuHeapStatistics stats = {};
        Statistics result{};
        if (g_memory->statistics(&stats) == CU_OK) {
            result.virtual_base = stats.virtual_base;
            result.mapped_bytes = static_cast<usize>(stats.mapped_bytes);
            result.used_bytes = static_cast<usize>(stats.used_bytes);
            result.free_bytes = static_cast<usize>(stats.free_bytes);
            result.largest_free = static_cast<usize>(stats.largest_free);
            result.free_blocks = static_cast<usize>(stats.free_blocks);
            result.allocated_blocks =
                static_cast<usize>(stats.allocated_blocks);
            result.allocation_count =
                static_cast<usize>(stats.allocation_count);
            return result;
        }
    }

    InterruptGuard guard;

    Statistics result{};
    result.virtual_base = HEAP_VIRTUAL_BASE;
    result.mapped_bytes = g_mapped_bytes;
    result.used_bytes = g_used_payload;
    result.allocated_blocks = g_allocated_blocks;
    result.allocation_count = g_allocation_count;

    for (const Block* block = g_free_list; block != nullptr;
         block = block->next_free) {
        const usize payload = block_size(block) - BLOCK_HEADER_SIZE;
        result.free_bytes += payload;
        ++result.free_blocks;
        if (payload > result.largest_free) {
            result.largest_free = payload;
        }
    }

    return result;
}

} // namespace heap
} // namespace cu
