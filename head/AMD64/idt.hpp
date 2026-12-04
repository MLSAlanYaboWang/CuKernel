#pragma once

#include "AMD64/types.hpp"

namespace cu {
namespace idt {

constexpr usize ENTRY_COUNT = 256;

struct IdtPointer {
    u16 limit;
    u64 base;
} __attribute__((packed));

void initialize();
void set_gate(u8, u64, u16, u8, u8);

} // namespace idt
} // namespace cu
