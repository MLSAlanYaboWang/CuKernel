#pragma once

#include "AMD64/interrupts.hpp"
#include "AMD64/types.hpp"

namespace cu {
namespace user {

constexpr u64 SYSCALL_VECTOR = 0x80;

struct RunResult {
    bool loaded;
    bool faulted;
    u64 exit_code;
};

// Loads and runs a CuEx file from the mounted filesystem.
bool run(const char* path);

// Loads and runs a CuEx or PoEx image that is already in memory (used by the
// shell's RunImage command and by test harnesses that preload a file).
bool run_image(const u8* blob, usize size);

// Process entry point: runs one image with a pre-joined argument string and
// reports the exit status to the caller.  Only one image is in ring 3 at a
// time; concurrent callers yield until the active program exits.
bool run_image_ex(const u8* blob, usize size, const char* arguments,
                  RunResult& result);

bool available();

// Dispatches an int 0x80 from ring 3.
void syscall(InterruptFrame*);

// Handles an exception raised in ring 3 and returns to the shell.
void fault(InterruptFrame*);

} // namespace user
} // namespace cu
