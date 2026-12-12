#pragma once

#include "AArch64/bootinfo.hpp"

namespace cu {
namespace gui {

// The AArch64 port has no framebuffer or pointer device, so the desktop is
// unavailable and the shell reports that instead of switching modes.
bool available(const BootInfo&);
void run(const BootInfo&);

} // namespace gui
} // namespace cu
