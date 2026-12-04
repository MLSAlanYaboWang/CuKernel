#pragma once

#include "bootinfo.hpp"
#include "types.hpp"

namespace cu {
namespace memory {

void initialize(const BootInfo&);

u64 allocate_frame();
void release_frame(u64);

usize total_bytes();
usize usable_bytes();
usize free_frames();

u32 map_count();
const MemoryMapEntry* map_entry(u32);

} // namespace memory
} // namespace cu
