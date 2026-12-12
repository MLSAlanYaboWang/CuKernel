#include "thread.hpp"
#include "types.hpp"

namespace cu {
namespace thread {
extern "C" void thread_start();
} // namespace thread
} // namespace cu

extern "C" cu::u64 arch_thread_prepare(void* stack_top,
                                       cu::thread::Entry entry,
                                       void* argument)
{
    // thread_switch pops r15, r14, r13, r12, rbx, rbp, then returns to
    // thread_start. Build the frame from the highest address down.
    cu::u64* sp = static_cast<cu::u64*>(stack_top);
    *--sp = reinterpret_cast<cu::uptr>(&cu::thread::thread_start);
    *--sp = 0; // rbp
    *--sp = 0; // rbx
    *--sp = reinterpret_cast<cu::uptr>(argument);  // r12
    *--sp = reinterpret_cast<cu::uptr>(entry);     // r13
    *--sp = 0; // r14
    *--sp = 0; // r15
    return reinterpret_cast<cu::u64>(sp);
}
