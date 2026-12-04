#include "AMD64/io.hpp"
#include "AMD64/pit.hpp"
#include "AMD64/types.hpp"

namespace cu {
namespace pit {

namespace {

constexpr u16 CHANNEL_0 = 0x40;
constexpr u16 COMMAND = 0x43;
constexpr u32 INPUT_FREQUENCY = 1193182;
constexpr u8 MODE_SQUARE_WAVE = 0x36;

volatile u64 g_ticks = 0;
u32 g_frequency = 100;

} // namespace

void initialize(u32 frequency_hz)
{
    if (frequency_hz == 0) {
        frequency_hz = 100;
    }

    u32 divisor = INPUT_FREQUENCY / frequency_hz;
    if (divisor == 0) {
        divisor = 1;
    }
    if (divisor > 0xFFFF) {
        divisor = 0xFFFF;
    }

    g_frequency = frequency_hz;
    g_ticks = 0;

    io_outb(COMMAND, MODE_SQUARE_WAVE);
    io_outb(CHANNEL_0, static_cast<u8>(divisor & 0xFF));
    io_outb(CHANNEL_0, static_cast<u8>((divisor >> 8) & 0xFF));
}

void handle_interrupt()
{
    g_ticks = g_ticks + 1;
}

u64 ticks()
{
    return g_ticks;
}

u32 frequency()
{
    return g_frequency;
}

} // namespace pit
} // namespace cu
