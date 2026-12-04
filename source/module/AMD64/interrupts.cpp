#include "AMD64/interrupts.hpp"
#include "AMD64/keyboard.hpp"
#include "AMD64/mouse.hpp"
#include "AMD64/panic.hpp"
#include "AMD64/pic.hpp"
#include "AMD64/pit.hpp"
#include "AMD64/types.hpp"
#include "user.hpp"

namespace cu {
namespace interrupts {

namespace {

const char* const EXCEPTION_NAMES[32] = {
    "Divide Error",
    "Debug",
    "Non-maskable Interrupt",
    "Breakpoint",
    "Overflow",
    "BOUND Range Exceeded",
    "Invalid Opcode",
    "Device Not Available",
    "Double Fault",
    "Coprocessor Segment Overrun",
    "Invalid TSS",
    "Segment Not Present",
    "Stack-Segment Fault",
    "General Protection Fault",
    "Page Fault",
    "Reserved",
    "x87 Floating-Point Exception",
    "Alignment Check",
    "Machine Check",
    "SIMD Floating-Point Exception",
    "Virtualization Exception",
    "Control Protection Exception",
    "Reserved",
    "Reserved",
    "Reserved",
    "Reserved",
    "Reserved",
    "Reserved",
    "Hypervisor Injection Exception",
    "VMM Communication Exception",
    "Security Exception",
    "Reserved",
};

} // namespace

const char* exception_name(u64 vector)
{
    if (vector >= 32) {
        return "Unknown";
    }
    return EXCEPTION_NAMES[vector];
}

} // namespace interrupts
} // namespace cu

extern "C" void interrupt_dispatch(cu::InterruptFrame* frame) noexcept
{
    if (frame == nullptr) {
        return;
    }

    if (frame->vector == cu::user::SYSCALL_VECTOR) {
        cu::user::syscall(frame);
        return;
    }

    if (frame->vector < cu::interrupts::EXCEPTION_COUNT) {
        if ((frame->cs & 3) == 3) {
            cu::user::fault(frame);
            return;
        }
        cu::panic_with_frame(*frame);
    }

    if (frame->vector <
        cu::interrupts::EXCEPTION_COUNT + cu::interrupts::IRQ_COUNT) {
        const cu::u8 irq = static_cast<cu::u8>(
            frame->vector - cu::interrupts::VECTOR_TIMER);

        if (irq == cu::pic::IRQ_TIMER) {
            cu::pit::handle_interrupt();
        } else if (irq == cu::pic::IRQ_KEYBOARD) {
            cu::keyboard::handle_interrupt();
        } else if (irq == cu::pic::IRQ_MOUSE) {
            cu::mouse::handle_interrupt();
        }

        if (!cu::pic::is_spurious(irq)) {
            cu::pic::send_eoi(irq);
        }
        return;
    }

    cu::panic("unexpected interrupt vector %u", static_cast<unsigned int>(frame->vector));
}
