#include "lib.hpp"
#include "memory.hpp"
#include "types.hpp"

extern "C" cu::u8 __kernel_end[];

namespace cu {
namespace memory {

namespace {

// The architecture defines how much physical memory the identity map can
// address, so the allocator never hands out frames the kernel cannot reach.
constexpr usize MAX_FRAMES = static_cast<usize>(MEMORY_MANAGED_LIMIT / PAGE_SIZE);
constexpr usize BITMAP_BYTES = MAX_FRAMES / 8;
constexpr u64 LOW_MEMORY_RESERVED = 0x00100000;
constexpr usize FIRST_FREE_FRAME = FIRST_FREE_FRAME_HINT;

alignas(8) u8 g_bitmap[BITMAP_BYTES];
const MemoryMapEntry* g_map = nullptr;
u32 g_map_count = 0;
usize g_total_bytes = 0;
usize g_usable_bytes = 0;
usize g_free_frame_count = 0;
usize g_next_search = FIRST_FREE_FRAME_HINT;

bool frame_is_used(usize frame)
{
    return (g_bitmap[frame >> 3] & static_cast<u8>(1U << (frame & 7))) != 0;
}

void mark_used(usize frame)
{
    if (frame >= MAX_FRAMES || frame_is_used(frame)) {
        return;
    }
    g_bitmap[frame >> 3] |= static_cast<u8>(1U << (frame & 7));
    --g_free_frame_count;
}

void mark_free(usize frame)
{
    if (frame >= MAX_FRAMES || !frame_is_used(frame)) {
        return;
    }
    g_bitmap[frame >> 3] &= static_cast<u8>(~(1U << (frame & 7)));
    ++g_free_frame_count;
}

void reserve_range(u64 begin, u64 end)
{
    if (end <= begin) {
        return;
    }

    u64 first = begin / PAGE_SIZE;
    u64 last = (end + PAGE_SIZE - 1) / PAGE_SIZE;
    if (first >= MAX_FRAMES) {
        return;
    }
    if (last > MAX_FRAMES) {
        last = MAX_FRAMES;
    }
    for (u64 frame = first; frame < last; ++frame) {
        mark_used(static_cast<usize>(frame));
    }
}

void release_usable_range(u64 base, u64 length)
{
    u64 end = base + length;
    if (end < base) {
        end = ~0ULL;
    }

    if (base > ~0ULL - (PAGE_SIZE - 1)) {
        return;
    }
    u64 first = (base + PAGE_SIZE - 1) / PAGE_SIZE;
    u64 last = end / PAGE_SIZE;
    if (first >= MAX_FRAMES) {
        return;
    }
    if (last > MAX_FRAMES) {
        last = MAX_FRAMES;
    }
    for (u64 frame = first; frame < last; ++frame) {
        mark_free(static_cast<usize>(frame));
    }
}

} // namespace

void initialize(const BootInfo& boot_info)
{
    memset(g_bitmap, 0xFF, sizeof(g_bitmap));
    g_free_frame_count = 0;
    g_total_bytes = 0;
    g_usable_bytes = 0;
    g_next_search = FIRST_FREE_FRAME;
    g_map_count = boot_info.memory_map_count;
    g_map = reinterpret_cast<const MemoryMapEntry*>(
        static_cast<uptr>(boot_info.memory_map_address));

    for (u32 index = 0; index < g_map_count; ++index) {
        const MemoryMapEntry& entry = g_map[index];
        g_total_bytes += static_cast<usize>(entry.length);
        if (entry.type == MEMORY_TYPE_USABLE) {
            g_usable_bytes += static_cast<usize>(entry.length);
            release_usable_range(entry.base, entry.length);
        }
    }

    // Reserved entries that overlap a usable region (the loaded device tree,
    // for example) must win, so apply them after the usable pass.
    for (u32 index = 0; index < g_map_count; ++index) {
        const MemoryMapEntry& entry = g_map[index];
        if (entry.type == MEMORY_TYPE_RESERVED) {
            reserve_range(entry.base, entry.base + entry.length);
        }
    }

    // Firmware, the boot loader, page tables, VGA, and the kernel itself must
    // never be handed out as free frames.
    reserve_range(0, LOW_MEMORY_RESERVED);

    const u64 kernel_size =
        reinterpret_cast<uptr>(__kernel_end) - KERNEL_ENTRY_VIRTUAL;
    const u64 kernel_physical_end =
        boot_info.kernel_physical_address +
        ((kernel_size + PAGE_SIZE - 1) & ~static_cast<u64>(PAGE_SIZE - 1));
    reserve_range(boot_info.kernel_physical_address, kernel_physical_end);
}

u64 allocate_frame()
{
    for (usize offset = 0; offset < MAX_FRAMES; ++offset) {
        usize frame = g_next_search + offset;
        if (frame >= MAX_FRAMES) {
            frame -= MAX_FRAMES;
        }
        if (!frame_is_used(frame)) {
            mark_used(frame);
            g_next_search = (frame + 1) % MAX_FRAMES;
            return static_cast<u64>(frame) * PAGE_SIZE;
        }
    }
    return 0;
}

void release_frame(u64 physical_address)
{
    if ((physical_address & (PAGE_SIZE - 1)) != 0 || physical_address == 0) {
        return;
    }
    const usize frame = static_cast<usize>(physical_address / PAGE_SIZE);
    if (frame >= MAX_FRAMES || frame < FIRST_FREE_FRAME) {
        return;
    }
    mark_free(frame);
}

usize total_bytes()
{
    return g_total_bytes;
}

usize usable_bytes()
{
    return g_usable_bytes;
}

usize free_frames()
{
    return g_free_frame_count;
}

u32 map_count()
{
    return g_map_count;
}

const MemoryMapEntry* map_entry(u32 index)
{
    if (index >= g_map_count) {
        return nullptr;
    }
    return &g_map[index];
}

} // namespace memory
} // namespace cu
