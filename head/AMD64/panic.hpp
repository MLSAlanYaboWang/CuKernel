#pragma once

#include "AMD64/interrupts.hpp"
#include "AMD64/types.hpp"

namespace cu {

[[noreturn]] void panic(const char*, ...);
[[noreturn]] void panic_with_frame(const InterruptFrame&);

} // namespace cu
