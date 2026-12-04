#pragma once

#include "AMD64/types.hpp"

namespace cu {

// Register snapshot placed by source/module/interrupts.asm. The processor
// frame follows it when an interrupt arrives from ring 0.
struct InterruptFrame {
    u64 r15;
    u64 r14;
    u64 r13;
    u64 r12;
    u64 r11;
    u64 r10;
    u64 r9;
    u64 r8;
    u64 rbp;
    u64 rdi;
    u64 rsi;
    u64 rdx;
    u64 rcx;
    u64 rbx;
    u64 rax;
    u64 vector;
    u64 error_code;
    u64 rip;
    u64 cs;
    u64 rflags;
};

static_assert(sizeof(InterruptFrame) == 20 * sizeof(u64),
              "interrupt frame must match the assembly stack layout");

namespace interrupts {
constexpr u64 EXCEPTION_COUNT = 32;
constexpr u64 IRQ_COUNT = 16;
constexpr u64 VECTOR_TIMER = 32;
constexpr u64 VECTOR_KEYBOARD = 33;

const char* exception_name(u64);

} // namespace interrupts

} // namespace cu

extern "C" void interrupt_dispatch(cu::InterruptFrame*) noexcept;
