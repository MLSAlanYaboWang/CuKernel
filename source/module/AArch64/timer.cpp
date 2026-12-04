#include "gic.hpp"
#include "timer.hpp"
#include "types.hpp"

namespace cu {
namespace timer {

namespace {

u32 g_frequency = 0;
u64 g_start = 0;

u64 read_counter()
{
    u64 value = 0;
    asm volatile("isb; mrs %0, cntpct_el0" : "=r"(value));
    return value;
}

u64 counter_frequency()
{
    u64 value = 0;
    asm volatile("mrs %0, cntfrq_el0" : "=r"(value));
    return value;
}

void rearm(u64 ticks)
{
    asm volatile("msr cntp_tval_el0, %0" ::"r"(ticks));
    asm volatile("isb");
}

} // namespace

void initialize(u32 frequency_hz)
{
    g_frequency = frequency_hz;
    g_start = read_counter();

    const u64 source = counter_frequency();
    if (frequency_hz == 0 || source == 0) {
        return;
    }
    if (!gic::initialize()) {
        return;
    }

    gic::enable(gic::TIMER_INTERRUPT);
    rearm(source / frequency_hz);
    asm volatile("msr cntp_ctl_el0, %0" ::"r"(1ULL));
    asm volatile("isb");
}

u32 frequency()
{
    return g_frequency;
}

u64 ticks()
{
    const u64 source = counter_frequency();
    if (g_frequency == 0 || source == 0) {
        return 0;
    }
    return ((read_counter() - g_start) * g_frequency) / source;
}

u64 counter()
{
    return read_counter();
}

void handle_interrupt()
{
    const u64 source = counter_frequency();
    if (g_frequency != 0 && source != 0) {
        rearm(source / g_frequency);
    }
}

} // namespace timer
} // namespace cu
