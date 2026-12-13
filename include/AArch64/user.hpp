#pragma once

#include "exceptions.hpp"
#include "types.hpp"

namespace cu {
namespace user {

struct RunResult {
    bool loaded;
    bool faulted;
    u64 exit_code;
};

bool run(const char* path);
bool run_image(const u8* blob, usize size);
bool run_image_ex(const u8* blob, usize size, const char* arguments,
                  RunResult& result);
bool available();

// Dispatches an SVC or fault taken from EL0.  Defined in user.cpp and called
// by the exception vector entry for lower-EL synchronous exceptions.
void syscall(ExceptionFrame*);
[[noreturn]] void fault(ExceptionFrame*);

} // namespace user
} // namespace cu

extern "C" {

// Enters EL0 with `entry`, `stack`, and the physical TTBR0 root.
cu::u64 user_enter(cu::u64 entry, cu::u64 stack, cu::u64 root);
[[noreturn]] void user_exit_to_kernel(cu::u64 code);

}
