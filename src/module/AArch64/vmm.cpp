#include "lib.hpp"
#include "memory.hpp"
#include "types.hpp"
#include "vmm.hpp"

namespace cu {
namespace vmm {

namespace {

constexpr u64 DESC_TABLE = 0x3;
constexpr u64 DESC_BLOCK = 0x1;
constexpr u64 DESC_PAGE = 0x3;
constexpr u64 ATTR_AF = 1ULL << 10;
constexpr u64 ATTR_SH_INNER = 3ULL << 8;
constexpr u64 ATTR_NORMAL = 0ULL << 2;
constexpr u64 ATTR_DEVICE = 1ULL << 2;
constexpr u64 ATTR_PXN = 1ULL << 53;
constexpr u64 ATTR_UXN = 1ULL << 54;
constexpr u64 ATTR_READ_ONLY = 1ULL << 7;

constexpr u64 MASK_1G = 0x0000FFFFC0000000ULL;
constexpr u64 MASK_2M = 0x0000FFFFFFE00000ULL;
constexpr u64 MASK_4K = 0x0000FFFFFFFFF000ULL;

constexpr u64 IDENTITY_BYTES = MEMORY_MANAGED_LIMIT;
constexpr u64 GIB = 1ULL << 30;
constexpr u64 SCRATCH = 4ULL * GIB;
constexpr u64 BLOCK_SCRATCH = 5ULL * GIB;

uptr g_root0 = 0;
uptr g_root1 = 0;
u64 g_table_frames = 0;

u64* as_table(u64 descriptor)
{
    return reinterpret_cast<u64*>(
        static_cast<uptr>(descriptor & MASK_4K));
}

u64* allocate_table()
{
    const u64 frame = memory::allocate_frame();
    if (frame == 0) {
        return nullptr;
    }
    memset(reinterpret_cast<void*>(static_cast<uptr>(frame)), 0, PAGE_SIZE);
    ++g_table_frames;
    return reinterpret_cast<u64*>(static_cast<uptr>(frame));
}

u32 level_index(u64 address, u32 level)
{
    return static_cast<u32>((address >> (12 + 9 * (3 - level))) & 0x1FF);
}

u64 make_attributes(u64 flags)
{
    u64 attributes = ATTR_AF;

    if ((flags & PAGE_CACHE_DISABLE) != 0) {
        attributes |= ATTR_DEVICE | ATTR_PXN | ATTR_UXN;
    } else {
        attributes |= ATTR_NORMAL | ATTR_SH_INNER;
        if ((flags & PAGE_USER) == 0) {
            attributes |= ATTR_UXN;
        }
    }

    if ((flags & PAGE_USER) != 0) {
        // AP[1] grants EL0 access; AP[2] selects read-only.
        attributes |= 1ULL << 6;
    }
    if ((flags & PAGE_WRITABLE) == 0) {
        attributes |= ATTR_READ_ONLY;
    }
    if ((flags & PAGE_NO_EXECUTE) != 0) {
        attributes |= ATTR_PXN | ATTR_UXN;
    }

    return attributes;
}

u64 make_page(u64 physical, u64 flags)
{
    return (physical & MASK_4K) | DESC_PAGE | make_attributes(flags);
}

u64 make_block(u64 physical, u64 flags)
{
    return (physical & MASK_2M) | DESC_BLOCK | make_attributes(flags);
}

u64 make_table(u64* table)
{
    return reinterpret_cast<uptr>(table) | DESC_TABLE;
}

bool entry_valid(u64 entry)
{
    return (entry & 1) != 0;
}

bool entry_is_block(u64 entry)
{
    return (entry & 3) == 1;
}

u64* root_for(u64 address)
{
    const uptr root = (address >> 63) != 0 ? g_root1 : g_root0;
    return reinterpret_cast<u64*>(root);
}

void flush_tlb(u64 address)
{
    asm volatile("dsb ishst" ::: "memory");
    asm volatile("tlbi vae1is, %0" ::"r"(address >> 12) : "memory");
    asm volatile("dsb ish" ::: "memory");
    asm volatile("isb");
}

// Replaces a 1 GiB or 2 MiB block entry with the next-level table that maps
// the same range with finer entries.
bool split_block(u64* entry, u32 level)
{
    const u64 block = *entry;
    const u64 mask = level == 1 ? MASK_1G : MASK_2M;
    const u64 address = block & mask;
    const u64 child_step = level == 1 ? (1ULL << 21) : (1ULL << 12);
    const u64 child_kind = level == 1 ? DESC_BLOCK : DESC_PAGE;

    u64 attributes = block & ~mask;
    attributes &= ~static_cast<u64>(3);
    attributes |= child_kind;

    u64* table = allocate_table();
    if (table == nullptr) {
        return false;
    }
    for (u32 index = 0; index < 512; ++index) {
        table[index] = attributes | (address + child_step * index);
    }

    *entry = make_table(table);
    return true;
}

u64* ensure_table(u64* entry, u32 level)
{
    if (!entry_valid(*entry)) {
        u64* table = allocate_table();
        if (table == nullptr) {
            return nullptr;
        }
        *entry = make_table(table);
        return table;
    }

    if (entry_is_block(*entry)) {
        if (level == 0 || !split_block(entry, level)) {
            return nullptr;
        }
    }

    return as_table(*entry);
}

bool map_one_gib(u64 virtual_address, u64 physical_address, u64 flags)
{
    u64* root = root_for(virtual_address);
    u64* level1 = ensure_table(&root[level_index(virtual_address, 0)], 0);
    if (level1 == nullptr) {
        return false;
    }

    u64* entry = &level1[level_index(virtual_address, 1)];
    if (entry_valid(*entry)) {
        return false;
    }
    *entry = (physical_address & MASK_1G) | DESC_BLOCK | make_attributes(flags);
    return true;
}

bool table_is_empty(const u64* table)
{
    for (u32 index = 0; index < 512; ++index) {
        if (table[index] != 0) {
            return false;
        }
    }
    return true;
}

bool self_test()
{
    // 4 KiB map, access, translate, and unmap.
    u64 frame = memory::allocate_frame();
    if (frame == 0) {
        return false;
    }
    if (!map_page(SCRATCH, frame, DEFAULT_FLAGS)) {
        memory::release_frame(frame);
        return false;
    }

    u64 physical = 0;
    if (!translate(SCRATCH, physical) || physical != frame) {
        return false;
    }
    volatile u64* scratch =
        reinterpret_cast<volatile u64*>(static_cast<uptr>(SCRATCH));
    *scratch = 0x1122334455667788ULL;
    if (*scratch != 0x1122334455667788ULL) {
        return false;
    }
    if (!unmap_page(SCRATCH)) {
        return false;
    }
    if (translate(SCRATCH, physical)) {
        return false;
    }
    memory::release_frame(frame);

    // 2 MiB block, then force a split by mapping a page inside it.
    if (!map_huge_page(BLOCK_SCRATCH, 0x40000000ULL, DEFAULT_FLAGS)) {
        return false;
    }
    const u64 split_frame = memory::allocate_frame();
    if (split_frame == 0) {
        return false;
    }
    if (!map_page(BLOCK_SCRATCH + PAGE_SIZE, split_frame, DEFAULT_FLAGS)) {
        memory::release_frame(split_frame);
        return false;
    }
    if (!translate(BLOCK_SCRATCH, physical) || physical != 0x40000000ULL) {
        return false;
    }
    if (!translate(BLOCK_SCRATCH + PAGE_SIZE, physical) ||
        physical != split_frame) {
        return false;
    }
    volatile u64* split = reinterpret_cast<volatile u64*>(
        static_cast<uptr>(BLOCK_SCRATCH + PAGE_SIZE));
    *split = 0x55AA5AA5ULL;
    if (*split != 0x55AA5AA5ULL) {
        return false;
    }

    if (!unmap_page(BLOCK_SCRATCH + PAGE_SIZE)) {
        return false;
    }
    memory::release_frame(split_frame);
    (void)unmap_range(BLOCK_SCRATCH, TWO_MIB);
    return true;
}

} // namespace

bool initialize(const BootInfo& boot_info)
{
    (void)boot_info;
    g_table_frames = 0;
    uptr root0 = reinterpret_cast<uptr>(allocate_table());
    uptr root1 = reinterpret_cast<uptr>(allocate_table());
    if (root0 == 0 || root1 == 0) {
        return false;
    }
    g_root0 = root0;
    g_root1 = root1;

    for (u64 offset = 0; offset < IDENTITY_BYTES; offset += GIB) {
        const u64 flags = offset == 0
                              ? (DEFAULT_FLAGS | PAGE_CACHE_DISABLE |
                                 PAGE_NO_EXECUTE)
                              : DEFAULT_FLAGS;
        if (!map_one_gib(offset, offset, flags)) {
            return false;
        }
    }

    u64 tcr = 0;
    asm volatile("mrs %0, tcr_el1" : "=r"(tcr));
    tcr &= ~(1ULL << 23); // Enable TTBR1 walks.
    asm volatile("msr tcr_el1, %0" ::"r"(tcr));
    asm volatile("msr ttbr0_el1, %0" ::"r"(g_root0));
    asm volatile("msr ttbr1_el1, %0" ::"r"(g_root1));
    asm volatile("dsb sy" ::: "memory");
    asm volatile("isb");
    asm volatile("tlbi vmalle1is" ::: "memory");
    asm volatile("dsb sy" ::: "memory");
    asm volatile("isb");

    // The UEFI GOP framebuffer may live above the 4 GiB identity window (or
    // inside it as normal RAM).  Map every page explicitly as device memory.
    if (boot_info.framebuffer_address != 0 && boot_info.framebuffer_size != 0) {
        const u64 count = (boot_info.framebuffer_size + PAGE_SIZE - 1) /
                          PAGE_SIZE;
        for (u64 page = 0; page < count; ++page) {
            const u64 address = boot_info.framebuffer_address + page * PAGE_SIZE;
            if (!map_page(address, address,
                          DEFAULT_FLAGS | PAGE_CACHE_DISABLE |
                              PAGE_NO_EXECUTE)) {
                return false;
            }
        }
    }

    return self_test();
}

bool map_page(u64 virtual_address, u64 physical_address, u64 flags)
{
    if ((virtual_address & (PAGE_SIZE - 1)) != 0 ||
        (physical_address & (PAGE_SIZE - 1)) != 0) {
        return false;
    }

    u64* table = root_for(virtual_address);
    for (u32 level = 0; level < 3; ++level) {
        table = ensure_table(&table[level_index(virtual_address, level)], level);
        if (table == nullptr) {
            return false;
        }
    }

    table[level_index(virtual_address, 3)] =
        make_page(physical_address, flags);
    flush_tlb(virtual_address);
    return true;
}

bool map_huge_page(u64 virtual_address, u64 physical_address, u64 flags)
{
    if ((virtual_address & (TWO_MIB - 1)) != 0 ||
        (physical_address & (TWO_MIB - 1)) != 0) {
        return false;
    }

    u64* table = root_for(virtual_address);
    for (u32 level = 0; level < 2; ++level) {
        table = ensure_table(&table[level_index(virtual_address, level)], level);
        if (table == nullptr) {
            return false;
        }
    }

    u64* entry = &table[level_index(virtual_address, 2)];
    if (entry_valid(*entry)) {
        return false;
    }
    *entry = make_block(physical_address, flags);
    flush_tlb(virtual_address);
    return true;
}

bool map_range(u64 virtual_address, u64 physical_address, u64 size, u64 flags)
{
    if (size == 0) {
        return false;
    }
    for (u64 offset = 0; offset < size; offset += PAGE_SIZE) {
        if (!map_page(virtual_address + offset, physical_address + offset,
                      flags)) {
            return false;
        }
    }
    return true;
}

bool unmap_page(u64 virtual_address)
{
    u64* table = root_for(virtual_address);
    u64* tables[4] = {table, nullptr, nullptr, nullptr};
    u64* entries[3] = {nullptr, nullptr, nullptr};

    for (u32 level = 0; level < 3; ++level) {
        entries[level] = &table[level_index(virtual_address, level)];
        if (!entry_valid(*entries[level])) {
            return false;
        }
        if (entry_is_block(*entries[level])) {
            if (level == 0 || !split_block(entries[level], level)) {
                return false;
            }
        }
        table = as_table(*entries[level]);
        tables[level + 1] = table;
    }

    u64* page = &table[level_index(virtual_address, 3)];
    if (!entry_valid(*page)) {
        return false;
    }
    *page = 0;
    flush_tlb(virtual_address);

    for (i32 level = 3; level >= 1; --level) {
        if (!table_is_empty(tables[level])) {
            break;
        }
        *entries[level - 1] = 0;
        memory::release_frame(
            reinterpret_cast<uptr>(tables[level]));
        --g_table_frames;
    }
    return true;
}

u64 unmap_range(u64 virtual_address, u64 size)
{
    u64 removed = 0;
    for (u64 offset = 0; offset < size; offset += PAGE_SIZE) {
        if (unmap_page(virtual_address + offset)) {
            ++removed;
        }
    }
    return removed;
}

bool translate(u64 virtual_address, u64& physical_address)
{
    u64* table = root_for(virtual_address);
    for (u32 level = 0; level < 3; ++level) {
        const u64 entry = table[level_index(virtual_address, level)];
        if (!entry_valid(entry)) {
            return false;
        }
        if (entry_is_block(entry)) {
            if (level == 1) {
                physical_address =
                    (entry & MASK_1G) + (virtual_address & (GIB - 1));
                return true;
            }
            if (level == 2) {
                physical_address =
                    (entry & MASK_2M) + (virtual_address & (TWO_MIB - 1));
                return true;
            }
            return false;
        }
        table = as_table(entry);
    }

    const u64 entry = table[level_index(virtual_address, 3)];
    if (!entry_valid(entry)) {
        return false;
    }
    physical_address = (entry & MASK_4K) + (virtual_address & (PAGE_SIZE - 1));
    return true;
}

bool is_mapped(u64 virtual_address)
{
    u64 physical = 0;
    return translate(virtual_address, physical);
}

u64 pml4_frame()
{
    return static_cast<u64>(g_root0);
}

u64 table_frames()
{
    return g_table_frames;
}

} // namespace vmm
} // namespace cu
