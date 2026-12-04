#pragma once

#include "AMD64/interrupts.hpp"
#include "AMD64/types.hpp"

namespace cu {
namespace user {

constexpr u64 SYSCALL_VECTOR = 0x80;

// Loads and runs a CuEx file from the mounted FAT32 volume.
bool run(const char* path);

// Dispatches an int 0x80 from ring 3.
void syscall(InterruptFrame*);

// Handles an exception raised in ring 3 and returns to the shell.
void fault(InterruptFrame*);

} // namespace user
} // namespace cu
