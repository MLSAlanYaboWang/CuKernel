#include "AMD64/console.hpp"
#include "AMD64/cpu.hpp"
#include "AMD64/interrupts.hpp"
#include "AMD64/panic.hpp"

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

[[noreturn]] void panic_with_frame(const InterruptFrame& frame)
{
    cpu_cli();
    console::set_color(console::Color::LightRed, console::Color::Black);
    console::write("\n*** CUKERNEL EXCEPTION ***\n");
    console::printf("vector %u: %s\nerror=0x%llx rip=0x%llx cs=0x%llx rflags=0x%llx\n",
                    static_cast<unsigned int>(frame.vector),
                    interrupts::exception_name(frame.vector),
                    static_cast<unsigned long long>(frame.error_code),
                    static_cast<unsigned long long>(frame.rip),
                    static_cast<unsigned long long>(frame.cs),
                    static_cast<unsigned long long>(frame.rflags));
    console::printf("cr2=0x%llx\n", static_cast<unsigned long long>(cpu_read_cr2()));
    console::printf("rax=0x%llx rbx=0x%llx rcx=0x%llx rdx=0x%llx\n",
                    static_cast<unsigned long long>(frame.rax),
                    static_cast<unsigned long long>(frame.rbx),
                    static_cast<unsigned long long>(frame.rcx),
                    static_cast<unsigned long long>(frame.rdx));
    console::printf("rsi=0x%llx rdi=0x%llx rbp=0x%llx\n",
                    static_cast<unsigned long long>(frame.rsi),
                    static_cast<unsigned long long>(frame.rdi),
                    static_cast<unsigned long long>(frame.rbp));
    console::printf("r8=0x%llx  r9=0x%llx  r10=0x%llx r11=0x%llx\n",
                    static_cast<unsigned long long>(frame.r8),
                    static_cast<unsigned long long>(frame.r9),
                    static_cast<unsigned long long>(frame.r10),
                    static_cast<unsigned long long>(frame.r11));
    console::printf("r12=0x%llx r13=0x%llx r14=0x%llx r15=0x%llx\n",
                    static_cast<unsigned long long>(frame.r12),
                    static_cast<unsigned long long>(frame.r13),
                    static_cast<unsigned long long>(frame.r14),
                    static_cast<unsigned long long>(frame.r15));
    console::write("\nSystem halted.\n");
    cpu_halt_forever();
}

} // namespace cu
