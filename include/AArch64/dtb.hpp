#pragma once

#include "bootinfo.hpp"
#include "types.hpp"

namespace cu {
namespace dtb {

// Converts the flattened device tree supplied by firmware into the same
// BootInfo memory map contract the AMD64 loaders use. Usable memory regions
// become MEMORY_TYPE_USABLE entries and the device tree itself becomes a
// reserved entry. Returns false if the blob is missing or malformed.
bool parse(const void*, BootInfo&, MemoryMapEntry*, u32, u32&);

// Whether the most recent parse() succeeded.
bool parse_ok();

// True when the kernel was entered through a BootInfo handoff (AArch64 UEFI)
// rather than a device tree.
void mark_external_handoff();
bool external_handoff();

// The blob pointer supplied to the most recent parse() call.
uptr last_blob();

} // namespace dtb
} // namespace cu
