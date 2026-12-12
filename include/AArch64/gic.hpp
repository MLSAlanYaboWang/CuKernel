#pragma once

#include "types.hpp"

namespace cu {
namespace gic {

// QEMU virt ARM GICv2 memory map.
constexpr uptr DISTRIBUTOR_BASE = 0x08000000;
constexpr uptr CPU_INTERFACE_BASE = 0x08010000;

// Non-secure EL1 physical timer PPI.
constexpr u32 TIMER_INTERRUPT = 30;
constexpr u32 SPURIOUS_INTERRUPT = 1023;

bool initialize();
u32 acknowledge();
void end(u32);
void enable(u32);
void disable(u32);

} // namespace gic
} // namespace cu
