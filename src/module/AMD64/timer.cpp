#include "pit.hpp"
#include "timer.hpp"

namespace cu {
namespace timer {

void initialize(u32 frequency_hz)
{
    pit::initialize(frequency_hz);
}

u32 frequency()
{
    return pit::frequency();
}

u64 ticks()
{
    return pit::ticks();
}

u64 counter()
{
    return pit::ticks();
}

void handle_interrupt()
{
    pit::handle_interrupt();
}

} // namespace timer
} // namespace cu
