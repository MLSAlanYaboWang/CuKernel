#pragma once

#include "AMD64/types.hpp"

namespace cu {
namespace pit {

void initialize(u32);
void handle_interrupt();
u64 ticks();
u32 frequency();

} // namespace pit
} // namespace cu
