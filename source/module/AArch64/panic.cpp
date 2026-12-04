#include "console.hpp"
#include "cpu.hpp"
#include "exceptions.hpp"
#include "gic.hpp"
#include "panic.hpp"
#include "timer.hpp"
#include "types.hpp"

namespace cu {

[[noreturn]] void panic(const char* format, ...)
{
    cpu_cli();
    console::set_color(console::Color::LightRed, console::Color::Black);
    console::write("\n*** CUKERNEL PANIC ***\n");

    va_list arguments;
    __builtin_va_start(arguments, format);
    console::vprintf(format, arguments);
    __builtin_va_end(arguments);

    console::write("\nSystem halted.\n");
    cpu_halt_forever();
}

} // namespace cu

extern "C" void aarch64_exception_dispatch(cu::ExceptionFrame* frame)
{
    cu::u64 esr = 0;
    cu::u64 far = 0;
    asm volatile("mrs %0, esr_el1" : "=r"(esr));
    asm volatile("mrs %0, far_el1" : "=r"(far));

    cpu_cli();
    cu::console::set_color(cu::console::Color::LightRed,
                           cu::console::Color::Black);
    cu::console::write("\n*** CUKERNEL EXCEPTION ***\n");
    cu::console::printf(
        "esr=0x%llx far=0x%llx elr=0x%llx spsr=0x%llx\n",
        static_cast<unsigned long long>(esr),
        static_cast<unsigned long long>(far),
        static_cast<unsigned long long>(frame->elr),
        static_cast<unsigned long long>(frame->spsr));

    for (cu::u32 index = 0; index + 3 < 31; index += 4) {
        cu::console::printf(
            "x%u=0x%llx x%u=0x%llx x%u=0x%llx x%u=0x%llx\n",
            static_cast<unsigned int>(index),
            static_cast<unsigned long long>(frame->x[index]),
            static_cast<unsigned int>(index + 1),
            static_cast<unsigned long long>(frame->x[index + 1]),
            static_cast<unsigned int>(index + 2),
            static_cast<unsigned long long>(frame->x[index + 2]),
            static_cast<unsigned int>(index + 3),
            static_cast<unsigned long long>(frame->x[index + 3]));
    }
    cu::console::printf("x28=0x%llx x29=0x%llx x30=0x%llx\n",
                        static_cast<unsigned long long>(frame->x[28]),
                        static_cast<unsigned long long>(frame->x[29]),
                        static_cast<unsigned long long>(frame->x[30]));
    cu::console::write("\nSystem halted.\n");
    cpu_halt_forever();
}

extern "C" void aarch64_irq_dispatch(cu::ExceptionFrame* frame)
{
    (void)frame;
    const cu::u32 interrupt = cu::gic::acknowledge();
    if (interrupt == cu::gic::SPURIOUS_INTERRUPT) {
        return;
    }
    if (interrupt == cu::gic::TIMER_INTERRUPT) {
        cu::timer::handle_interrupt();
    }
    cu::gic::end(interrupt);
}

extern "C" void aarch64_fiq_dispatch(cu::ExceptionFrame* frame)
{
    (void)frame;
    cpu_cli();
    cu::console::write("\n*** CUKERNEL: unexpected FIQ ***\n");
    cpu_halt_forever();
}

extern "C" void aarch64_serror_dispatch(cu::ExceptionFrame* frame)
{
    (void)frame;
    cpu_cli();
    cu::console::write("\n*** CUKERNEL: system error ***\n");
    cpu_halt_forever();
}
