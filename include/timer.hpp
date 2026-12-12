#pragma once

#include "types.hpp"

// Architecture-neutral timer service. The implementation behind it differs:
// the AMD64 path drives the 8254 PIT, and the AArch64 path uses the generic
// counter. `ticks` advances at `frequency` Hz.
namespace cu {
namespace timer {

void initialize(u32 frequency);
u32 frequency();
u64 ticks();
u64 counter();
void handle_interrupt();

} // namespace timer
} // namespace cu
