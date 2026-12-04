#pragma once

#include "AMD64/bootinfo.hpp"

namespace cu {
namespace gui {

// True when the active firmware handoff carries a drawable linear
// framebuffer. The GUI is only available on the AMD64 target.
bool available(const BootInfo&);

// Takes over the display with a small desktop, window, and pointer demo.
// Returns when the user presses Esc or the serial console sends it.
void run(const BootInfo&);

} // namespace gui
} // namespace cu
