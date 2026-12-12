#pragma once

#include "bootinfo.hpp"
#include "types.hpp"

namespace cu {
namespace vmm {

// Architecture-neutral flags interpreted by the AArch64 table builder. They
// are deliberately not raw descriptor bits.
enum PageFlags : u64 {
    PAGE_PRESENT = 1ULL << 0,
    PAGE_WRITABLE = 1ULL << 1,
    PAGE_USER = 1ULL << 2,
    PAGE_CACHE_DISABLE = 1ULL << 3,
    PAGE_NO_EXECUTE = 1ULL << 4,
};

constexpr u64 PAGE_ADDRESS_MASK = 0x0000FFFFFFFFF000ULL;
constexpr u64 DEFAULT_FLAGS = PAGE_PRESENT | PAGE_WRITABLE;
constexpr const char* ROOT_REGISTER_NAME = "TTBR0";

// Builds kernel-owned translation tables that identity-map the first 4 GiB
// (with the peripheral window as device memory), installs them in TTBR0 and
// TTBR1, and runs an in-kernel self-test of the mapping, splitting, and
// unmapping paths. Call after memory::initialize.
bool initialize(const BootInfo&);

// Installs a 4 KiB mapping. Page tables are allocated from the frame
// allocator. If the target is covered by a 1 GiB or 2 MiB block, that block
// is split first, and an existing 4 KiB mapping is replaced.
bool map_page(u64, u64, u64 = DEFAULT_FLAGS);

// Installs a 2 MiB block mapping. Both addresses must be 2 MiB aligned and
// the virtual range must not already be mapped.
bool map_huge_page(u64, u64, u64 = DEFAULT_FLAGS);

// Installs mappings for [virtual_address, virtual_address + size). Physically
// contiguous with the virtual range. A partial failure leaves earlier pages
// mapped.
bool map_range(u64, u64, u64, u64 = DEFAULT_FLAGS);

// Removes a 4 KiB mapping, splitting a covering block first so unrelated
// pages stay mapped. Empty page tables are returned to the frame allocator;
// the top-level tables are retained.
bool unmap_page(u64);
u64 unmap_range(u64, u64);

bool translate(u64, u64&);
bool is_mapped(u64);

// Physical address of the active TTBR0 table and the number of page-table
// frames currently owned by this subsystem.
u64 pml4_frame();
u64 table_frames();

} // namespace vmm
} // namespace cu
