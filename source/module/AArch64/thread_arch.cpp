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
    cu::u64* sp = static_cast<cu::u64*>(stack_top);
    *--sp = reinterpret_cast<cu::uptr>(&cu::thread::thread_start); // x30
    *--sp = 0; // x29
    *--sp = 0; // x28
    *--sp = 0; // x27
    *--sp = 0; // x26
    *--sp = 0; // x25
    *--sp = 0; // x24
    *--sp = 0; // x23
    *--sp = 0; // x22
    *--sp = 0; // x21
    *--sp = reinterpret_cast<cu::uptr>(entry);    // x20
    *--sp = reinterpret_cast<cu::uptr>(argument); // x19
    return reinterpret_cast<cu::u64>(sp);
}
