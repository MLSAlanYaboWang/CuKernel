#pragma once

#include "AMD64/types.hpp"

namespace cu {
namespace gdt {

constexpr u16 KERNEL_CODE_SELECTOR = 0x08;
constexpr u16 KERNEL_DATA_SELECTOR = 0x10;
constexpr u16 USER_CODE_SELECTOR = 0x18;
constexpr u16 USER_DATA_SELECTOR = 0x20;
constexpr u16 TSS_SELECTOR = 0x28;

struct GdtPointer {
    u16 limit;
    u64 base;
} __attribute__((packed));

void initialize();

u64 kernel_stack_top();
u64 double_fault_stack_top();

} // namespace gdt
} // namespace cu
