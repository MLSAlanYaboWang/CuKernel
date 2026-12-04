#pragma once

#include "AMD64/bootinfo.hpp"
#include "AMD64/types.hpp"

namespace cu {
namespace vmm {

// Bits in a 4-level x86-64 paging-structure entry (Intel SDM volume 3).
enum PageFlags : u64 {
    PAGE_PRESENT = 1ULL << 0,
    PAGE_WRITABLE = 1ULL << 1,
    PAGE_USER = 1ULL << 2,
    PAGE_WRITE_THROUGH = 1ULL << 3,
    PAGE_CACHE_DISABLE = 1ULL << 4,
    PAGE_ACCESSED = 1ULL << 5,
    PAGE_DIRTY = 1ULL << 6,
    PAGE_HUGE = 1ULL << 7,
    PAGE_GLOBAL = 1ULL << 8,
    PAGE_NO_EXECUTE = 1ULL << 63,
};

constexpr u64 PAGE_ADDRESS_MASK = 0x000FFFFFFFFFF000ULL;
constexpr u64 DEFAULT_FLAGS = PAGE_PRESENT | PAGE_WRITABLE;
constexpr const char* ROOT_REGISTER_NAME = "CR3";

// Builds a kernel-owned PML4 that mirrors the loader map (1 GiB identity and
// 1 GiB higher half), maps an optional UEFI framebuffer identity-style, then
// installs the PML4 in CR3 and runs an in-kernel self-test of the mapping,
// splitting, and unmapping paths. Call after memory::initialize.
bool initialize(const BootInfo&);

// Installs a 4 KiB mapping. Page tables are allocated from the frame
// allocator. If the target is covered by a 2 MiB or 1 GiB entry, that entry
// is split first, and an existing 4 KiB mapping is replaced.
bool map_page(u64, u64, u64 = DEFAULT_FLAGS);

// Installs a 2 MiB mapping. Both addresses must be 2 MiB aligned and the
// virtual range must not already be mapped.
bool map_huge_page(u64, u64, u64 = DEFAULT_FLAGS);

// Installs mappings for [virtual_address, virtual_address + size). Physically
// contiguous with the virtual range. A partial failure leaves earlier pages
// mapped.
bool map_range(u64, u64, u64, u64 = DEFAULT_FLAGS);

// Removes a 4 KiB mapping, splitting a covering huge entry first so unrelated
// pages stay mapped. Empty page tables are returned to the frame allocator;
// the PML4 and its PDPTs are retained.
bool unmap_page(u64);
u64 unmap_range(u64, u64);

bool translate(u64, u64&);
bool is_mapped(u64);

// True when EFER.NXE is active and PAGE_NO_EXECUTE is enforceable.
bool nx_enabled();

// Physical address of the active top-level table and the number of page-table
// frames currently owned by this subsystem.
u64 pml4_frame();
u64 table_frames();

} // namespace vmm
} // namespace cu
