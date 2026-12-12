#include "AMD64/cpu.hpp"
#include "AMD64/lib.hpp"
#include "AMD64/memory.hpp"
#include "AMD64/types.hpp"
#include "AMD64/vmm.hpp"

namespace cu {
namespace vmm {

namespace {

constexpr usize TABLE_ENTRIES = 512;
constexpr u64 INDEX_MASK = 0x1FF;
constexpr u64 OFFSET_MASK_4K = 0xFFF;
constexpr u64 OFFSET_MASK_2M = 0x1FFFFF;
constexpr u64 OFFSET_MASK_1G = 0x3FFFFFFF;
constexpr u64 TABLE_FLAGS = PAGE_PRESENT | PAGE_WRITABLE;
constexpr u64 TEST_PHYSICAL = 0x00200000;
constexpr u64 TEST_VIRTUAL = 0xFFFFFFFFC0000000ULL;
constexpr u64 TEST_PATTERN = 0x43554B45524E454CULL;

// The stage-2 tables live in low memory and stay reserved. The kernel builds
// its own tree so later mapping changes never touch loader-owned state.
u64* g_pml4 = nullptr;
usize g_table_frames = 0;
bool g_active = false;
bool g_nx = false;

usize pml4_index(u64 address)
{
    return static_cast<usize>((address >> 39) & INDEX_MASK);
}

usize pdpt_index(u64 address)
{
    return static_cast<usize>((address >> 30) & INDEX_MASK);
}

usize pd_index(u64 address)
{
    return static_cast<usize>((address >> 21) & INDEX_MASK);
}

usize pt_index(u64 address)
{
    return static_cast<usize>((address >> 12) & INDEX_MASK);
}

u64 table_address(const u64* table)
{
    return static_cast<u64>(reinterpret_cast<uptr>(table));
}

// An entry below a leaf always points into the first 1 GiB, which stays
// identity-mapped, so the physical address is directly dereferenceable.
u64* table_from_entry(u64 entry)
{
    return reinterpret_cast<u64*>(static_cast<uptr>(entry & PAGE_ADDRESS_MASK));
}

u64* allocate_table()
{
    const u64 frame = memory::allocate_frame();
    if (frame == 0) {
        return nullptr;
    }
    u64* table = reinterpret_cast<u64*>(static_cast<uptr>(frame));
    memset(table, 0, PAGE_SIZE);
    ++g_table_frames;
    return table;
}

bool table_is_empty(const u64* table)
{
    for (usize index = 0; index < TABLE_ENTRIES; ++index) {
        if ((table[index] & PAGE_PRESENT) != 0) {
            return false;
        }
    }
    return true;
}

u64 inherited_flags(u64 entry)
{
    return entry & (PAGE_PRESENT | PAGE_WRITABLE | PAGE_USER | PAGE_WRITE_THROUGH |
                    PAGE_CACHE_DISABLE | PAGE_ACCESSED | PAGE_DIRTY | PAGE_GLOBAL |
                    PAGE_NO_EXECUTE);
}

void flush_translation(u64 virtual_address, bool full)
{
    if (full) {
        cpu_write_cr3(cpu_read_cr3());
    } else {
        cpu_invlpg(virtual_address);
    }
}

u64* ensure_table(u64* parent, usize index, u64 flags)
{
    u64& entry = parent[index];
    if ((entry & PAGE_PRESENT) == 0) {
        u64* table = allocate_table();
        if (table == nullptr) {
            return nullptr;
        }
        entry = table_address(table) | TABLE_FLAGS | (flags & PAGE_USER);
        return table;
    }

    // User access must be granted at every level of the walk.
    entry |= (flags & PAGE_USER);
    return table_from_entry(entry);
}

// Replace a 2 MiB leaf with a page table covering the same physical range.
bool split_page_directory(u64* pd, usize index, bool& did_split)
{
    did_split = false;
    const u64 entry = pd[index];
    if ((entry & PAGE_PRESENT) == 0 || (entry & PAGE_HUGE) == 0) {
        return true;
    }

    u64* pt = allocate_table();
    if (pt == nullptr) {
        return false;
    }

    const u64 base = entry & PAGE_ADDRESS_MASK;
    const u64 attributes = inherited_flags(entry);
    for (usize slot = 0; slot < TABLE_ENTRIES; ++slot) {
        pt[slot] = (base + static_cast<u64>(slot) * PAGE_SIZE) | attributes;
    }

    pd[index] = table_address(pt) | TABLE_FLAGS | (entry & PAGE_USER);
    did_split = true;
    return true;
}

// Replace a 1 GiB leaf with a page directory covering the same range. This
// kernel never creates 1 GiB leaves, but the walker accepts them.
bool split_page_directory_pointer(u64* pdpt, usize index, bool& did_split)
{
    did_split = false;
    const u64 entry = pdpt[index];
    if ((entry & PAGE_PRESENT) == 0 || (entry & PAGE_HUGE) == 0) {
        return true;
    }

    u64* pd = allocate_table();
    if (pd == nullptr) {
        return false;
    }

    const u64 base = entry & PAGE_ADDRESS_MASK;
    const u64 attributes = inherited_flags(entry);
    for (usize slot = 0; slot < TABLE_ENTRIES; ++slot) {
        pd[slot] = (base + static_cast<u64>(slot) * TWO_MIB) | attributes |
                   PAGE_HUGE;
    }

    pdpt[index] = table_address(pd) | TABLE_FLAGS | (entry & PAGE_USER);
    did_split = true;
    return true;
}

// Exercises the API on a private 2 MiB virtual region. The huge mapping is
// pointed at 2 MiB-aligned physical memory that is only translated, never
// accessed; the 4 KiB page inside it is backed by a real allocated frame and
// is read and written. All tables created here are returned afterwards.
bool self_test()
{
    bool passed = false;
    u64 page_frame = 0;

    do {
        if (!map_huge_page(TEST_VIRTUAL, TEST_PHYSICAL,
                           PAGE_PRESENT | PAGE_WRITABLE)) {
            break;
        }

        u64 physical = 0;
        if (!translate(TEST_VIRTUAL, physical) || physical != TEST_PHYSICAL) {
            break;
        }
        if (!translate(TEST_VIRTUAL + TWO_MIB - PAGE_SIZE, physical) ||
            physical != TEST_PHYSICAL + TWO_MIB - PAGE_SIZE) {
            break;
        }

        page_frame = memory::allocate_frame();
        if (page_frame == 0) {
            break;
        }
        if (!map_page(TEST_VIRTUAL + 3 * PAGE_SIZE, page_frame,
                      PAGE_PRESENT | PAGE_WRITABLE)) {
            break;
        }
        if (!translate(TEST_VIRTUAL + 3 * PAGE_SIZE, physical) ||
            physical != page_frame) {
            break;
        }
        // The split must preserve the other translations of the huge entry.
        if (!translate(TEST_VIRTUAL + 2 * PAGE_SIZE, physical) ||
            physical != TEST_PHYSICAL + 2 * PAGE_SIZE) {
            break;
        }

        volatile u64* cell = reinterpret_cast<volatile u64*>(
            static_cast<uptr>(TEST_VIRTUAL + 3 * PAGE_SIZE));
        *cell = TEST_PATTERN;
        if (*cell != TEST_PATTERN) {
            break;
        }

        if (!unmap_page(TEST_VIRTUAL + 3 * PAGE_SIZE)) {
            break;
        }
        if (translate(TEST_VIRTUAL + 3 * PAGE_SIZE, physical)) {
            break;
        }

        const u64 removed = unmap_range(TEST_VIRTUAL, TWO_MIB);
        if (removed != TABLE_ENTRIES - 1 ||
            translate(TEST_VIRTUAL, physical)) {
            break;
        }

        passed = true;
    } while (false);

    if (!passed) {
        (void)unmap_range(TEST_VIRTUAL, TWO_MIB);
    }
    if (page_frame != 0) {
        memory::release_frame(page_frame);
    }
    return passed;
}

} // namespace

bool initialize(const BootInfo& boot_info)
{
    if (g_active) {
        return false;
    }

    g_nx = cpu_enable_nx();

    u64* pml4 = allocate_table();
    u64* low_pdpt = allocate_table();
    u64* low_pd = allocate_table();
    u64* high_pdpt = allocate_table();
    u64* high_pd = allocate_table();
    if (pml4 == nullptr || low_pdpt == nullptr || low_pd == nullptr ||
        high_pdpt == nullptr || high_pd == nullptr) {
        return false;
    }

    pml4[pml4_index(0)] = table_address(low_pdpt) | TABLE_FLAGS;
    low_pdpt[pdpt_index(0)] = table_address(low_pd) | TABLE_FLAGS;
    pml4[pml4_index(HIGHER_HALF_BASE)] = table_address(high_pdpt) | TABLE_FLAGS;
    high_pdpt[pdpt_index(HIGHER_HALF_BASE)] = table_address(high_pd) | TABLE_FLAGS;

    // Both subtrees describe the same first 1 GiB with 2 MiB pages. They are
    // deliberately separate so that splitting or tearing down one alias never
    // mutates the other.
    for (usize index = 0; index < TABLE_ENTRIES; ++index) {
        const u64 physical = static_cast<u64>(index) * TWO_MIB;
        low_pd[index] = physical | TABLE_FLAGS | PAGE_HUGE;
        high_pd[index] = physical | TABLE_FLAGS | PAGE_HUGE;
    }

    g_pml4 = pml4;
    g_active = true;

    // Map the UEFI linear framebuffer into the new tree before installing
    // it. The console uses the physical address as an identity-style virtual
    // address, so the framebuffer must stay reachable after CR3 changes.
    constexpr u64 MAX_FRAMEBUFFER_BYTES = 64ULL * 1024 * 1024;
    const u64 framebuffer_address = boot_info.framebuffer_address;
    const u64 framebuffer_size = boot_info.framebuffer_size;
    u64 framebuffer_start = 0;
    if (framebuffer_address != 0 && framebuffer_size != 0) {
        if (framebuffer_size > MAX_FRAMEBUFFER_BYTES) {
            return false;
        }
        framebuffer_start = framebuffer_address & ~static_cast<u64>(PAGE_SIZE - 1);
        const u64 framebuffer_end =
            (framebuffer_address + framebuffer_size + PAGE_SIZE - 1) &
            ~static_cast<u64>(PAGE_SIZE - 1);
        const u64 flags = PAGE_PRESENT | PAGE_WRITABLE | PAGE_CACHE_DISABLE |
                          PAGE_WRITE_THROUGH;
        for (u64 address = framebuffer_start; address < framebuffer_end;
             address += PAGE_SIZE) {
            if (!map_page(address, address, flags)) {
                return false;
            }
        }
    }

    cpu_write_cr3(table_address(pml4));

    u64 physical = 0;
    if (!translate(KERNEL_ENTRY_VIRTUAL, physical) ||
        physical != KERNEL_PHYSICAL_BASE) {
        return false;
    }
    if (!translate(0, physical) || physical != 0) {
        return false;
    }
    if (!translate(HIGHER_HALF_BASE, physical) || physical != 0) {
        return false;
    }
    if (framebuffer_start != 0 &&
        (!translate(framebuffer_start, physical) ||
         physical != framebuffer_start)) {
        return false;
    }

    return self_test();
}

bool map_page(u64 virtual_address, u64 physical_address, u64 flags)
{
    if (!g_active || (virtual_address & OFFSET_MASK_4K) != 0 ||
        (physical_address & OFFSET_MASK_4K) != 0) {
        return false;
    }

    const u64 leaf_flags = (flags & ~PAGE_HUGE) | PAGE_PRESENT;
    u64* pdpt = ensure_table(g_pml4, pml4_index(virtual_address), leaf_flags);
    if (pdpt == nullptr) {
        return false;
    }

    bool split = false;
    bool split_here = false;
    if (!split_page_directory_pointer(pdpt, pdpt_index(virtual_address),
                                      split_here)) {
        return false;
    }
    split = split || split_here;

    u64* pd = ensure_table(pdpt, pdpt_index(virtual_address), leaf_flags);
    if (pd == nullptr) {
        return false;
    }
    if (!split_page_directory(pd, pd_index(virtual_address), split_here)) {
        return false;
    }
    split = split || split_here;

    u64* pt = ensure_table(pd, pd_index(virtual_address), leaf_flags);
    if (pt == nullptr) {
        return false;
    }

    // A split huge page leaves every leaf present, so an existing entry is
    // replaced rather than rejected.
    u64& entry = pt[pt_index(virtual_address)];
    entry = (physical_address & PAGE_ADDRESS_MASK) | leaf_flags;
    flush_translation(virtual_address, split);
    return true;
}

bool map_huge_page(u64 virtual_address, u64 physical_address, u64 flags)
{
    if (!g_active || (virtual_address & OFFSET_MASK_2M) != 0 ||
        (physical_address & OFFSET_MASK_2M) != 0) {
        return false;
    }

    const u64 leaf_flags =
        (flags & ~PAGE_HUGE) | PAGE_HUGE | PAGE_PRESENT;
    u64* pdpt = ensure_table(g_pml4, pml4_index(virtual_address), leaf_flags);
    if (pdpt == nullptr) {
        return false;
    }

    bool split = false;
    bool split_here = false;
    if (!split_page_directory_pointer(pdpt, pdpt_index(virtual_address),
                                      split_here)) {
        return false;
    }
    split = split || split_here;

    u64* pd = ensure_table(pdpt, pdpt_index(virtual_address), leaf_flags);
    if (pd == nullptr) {
        return false;
    }

    u64& entry = pd[pd_index(virtual_address)];
    if ((entry & PAGE_PRESENT) != 0) {
        return false;
    }

    entry = (physical_address & PAGE_ADDRESS_MASK) | leaf_flags;
    flush_translation(virtual_address, split);
    return true;
}

bool map_range(u64 virtual_address, u64 physical_address, u64 size, u64 flags)
{
    if ((virtual_address & OFFSET_MASK_4K) != 0 ||
        (physical_address & OFFSET_MASK_4K) != 0) {
        return false;
    }
    if (size == 0) {
        return true;
    }
    if (size - 1 > ~virtual_address || size > ~0ULL - (PAGE_SIZE - 1)) {
        return false;
    }

    const u64 rounded = (size + PAGE_SIZE - 1) & ~static_cast<u64>(PAGE_SIZE - 1);
    for (u64 offset = 0; offset < rounded; offset += PAGE_SIZE) {
        if (!map_page(virtual_address + offset, physical_address + offset,
                      flags)) {
            return false;
        }
    }
    return true;
}

bool unmap_page(u64 virtual_address)
{
    if (!g_active || (virtual_address & OFFSET_MASK_4K) != 0) {
        return false;
    }

    u64& pml4_entry = g_pml4[pml4_index(virtual_address)];
    if ((pml4_entry & PAGE_PRESENT) == 0) {
        return false;
    }
    u64* pdpt = table_from_entry(pml4_entry);

    bool split = false;
    bool split_here = false;
    if (!split_page_directory_pointer(pdpt, pdpt_index(virtual_address),
                                      split_here)) {
        return false;
    }
    split = split || split_here;

    u64& pdpt_entry = pdpt[pdpt_index(virtual_address)];
    if ((pdpt_entry & PAGE_PRESENT) == 0) {
        return false;
    }
    u64* pd = table_from_entry(pdpt_entry);

    if (!split_page_directory(pd, pd_index(virtual_address), split_here)) {
        return false;
    }
    split = split || split_here;

    u64& pd_entry = pd[pd_index(virtual_address)];
    if ((pd_entry & PAGE_PRESENT) == 0) {
        return false;
    }
    u64* pt = table_from_entry(pd_entry);

    u64& entry = pt[pt_index(virtual_address)];
    if ((entry & PAGE_PRESENT) == 0) {
        return false;
    }
    entry = 0;

    // Each page table below the PML4 belongs to exactly one parent in this
    // design, so an empty table can always be returned to the allocator.
    if (table_is_empty(pt)) {
        const u64 pt_frame = table_address(pt);
        pd_entry = 0;
        memory::release_frame(pt_frame);
        --g_table_frames;

        if (table_is_empty(pd)) {
            const u64 pd_frame = table_address(pd);
            pdpt_entry = 0;
            memory::release_frame(pd_frame);
            --g_table_frames;
        }
    }

    flush_translation(virtual_address, split);
    return true;
}

u64 unmap_range(u64 virtual_address, u64 size)
{
    if ((virtual_address & OFFSET_MASK_4K) != 0 || size == 0 ||
        size - 1 > ~virtual_address || size > ~0ULL - (PAGE_SIZE - 1)) {
        return 0;
    }

    const u64 rounded = (size + PAGE_SIZE - 1) & ~static_cast<u64>(PAGE_SIZE - 1);
    u64 removed = 0;
    for (u64 offset = 0; offset < rounded; offset += PAGE_SIZE) {
        if (unmap_page(virtual_address + offset)) {
            ++removed;
        }
    }
    return removed;
}

bool translate(u64 virtual_address, u64& physical_address)
{
    if (!g_active) {
        return false;
    }

    const u64 pml4_entry = g_pml4[pml4_index(virtual_address)];
    if ((pml4_entry & PAGE_PRESENT) == 0) {
        return false;
    }

    const u64 pdpt_entry = table_from_entry(pml4_entry)[pdpt_index(virtual_address)];
    if ((pdpt_entry & PAGE_PRESENT) == 0) {
        return false;
    }
    if ((pdpt_entry & PAGE_HUGE) != 0) {
        physical_address =
            (pdpt_entry & PAGE_ADDRESS_MASK) + (virtual_address & OFFSET_MASK_1G);
        return true;
    }

    const u64 pd_entry = table_from_entry(pdpt_entry)[pd_index(virtual_address)];
    if ((pd_entry & PAGE_PRESENT) == 0) {
        return false;
    }
    if ((pd_entry & PAGE_HUGE) != 0) {
        physical_address =
            (pd_entry & PAGE_ADDRESS_MASK) + (virtual_address & OFFSET_MASK_2M);
        return true;
    }

    const u64 entry = table_from_entry(pd_entry)[pt_index(virtual_address)];
    if ((entry & PAGE_PRESENT) == 0) {
        return false;
    }

    physical_address =
        (entry & PAGE_ADDRESS_MASK) + (virtual_address & OFFSET_MASK_4K);
    return true;
}

bool nx_enabled()
{
    return g_nx;
}

bool is_mapped(u64 virtual_address)
{
    u64 physical = 0;
    return translate(virtual_address, physical);
}

u64 pml4_frame()
{
    return g_pml4 == nullptr ? 0 : table_address(g_pml4);
}

u64 table_frames()
{
    return static_cast<u64>(g_table_frames);
}

} // namespace vmm
} // namespace cu
