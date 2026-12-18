#pragma once

#include "AMD64/bootinfo.hpp"

namespace cu {
namespace gui {

// True when the active firmware handoff carries a drawable linear
// framebuffer.
bool available(const BootInfo&);

// Selects a CuCm whose resource/*.cuic members provide the desktop icons.
// Pass null to clear the pack.  The pack is read when the desktop starts.
void set_icon_pack(const char* path);

// Takes over the display with the CooperOS desktop (icons, Start menu,
// taskbar clock, draggable windows, three themes, and System/Files/Network/
// Controls apps).  Loads Courier.CuFt or a TrueType face from the data
// volume when present, otherwise the embedded Courier.CuFt.  Returns when the
// user presses Esc, chooses Exit in the Start menu, or the serial console
// sends Esc.
void run(const BootInfo&);

} // namespace gui
} // namespace cu
