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

// Loads and runs a CuEx file from the mounted filesystem.  `arguments` are
// placed on the initial user stack as a NUL-terminated argv vector, with
// `argument_count` entries; argv[0] is normally the program path.
bool run(const char* path, const char* const* arguments = nullptr,
         u32 argument_count = 0);

// Loads and runs a CuEx or PoEx image that is already in memory (used by the
// shell's RunImage command and by test harnesses that preload a file).
bool run_image(const u8* blob, usize size);

// Runs one image with an explicit argv vector and reports the exit status.
// Only one image is in ring 3 at a time; concurrent callers yield until the
// active program exits.
bool run_image_argv(const u8* blob, usize size,
                    const char* const* arguments, u32 argument_count,
                    RunResult& result);

// Compatibility entry point: `arguments` is a space-separated string that is
// split into an argv vector before the image starts.
bool run_image_ex(const u8* blob, usize size, const char* arguments,
                  RunResult& result);

bool available();

// Dispatches an int 0x80 from ring 3.
void syscall(InterruptFrame*);

// Handles an exception raised in ring 3 and returns to the shell.
void fault(InterruptFrame*);

} // namespace user
} // namespace cu
