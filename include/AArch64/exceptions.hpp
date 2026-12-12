#pragma once

#include "types.hpp"

namespace cu {

// Saved register state pushed by the exception vector stubs. The assembly
// stores x0..x30 at offsets 0..240, then ELR and SPSR.
struct ExceptionFrame {
    u64 x[31];
    u64 elr;
    u64 spsr;
};

enum class ExceptionKind : u64 {
    Synchronous = 0,
    Irq = 1,
    Fiq = 2,
    SError = 3,
};

} // namespace cu

extern "C" {

void aarch64_exception_dispatch(cu::ExceptionFrame*);
void aarch64_irq_dispatch(cu::ExceptionFrame*);
void aarch64_fiq_dispatch(cu::ExceptionFrame*);
void aarch64_serror_dispatch(cu::ExceptionFrame*);

} // extern "C"
