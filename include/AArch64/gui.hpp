#pragma once

#include "AArch64/bootinfo.hpp"

namespace cu {
namespace gui {

// The AArch64 UEFI path supplies a GOP framebuffer and shares the desktop
// compositor with AMD64 (icons, Start menu, themed windows, System/Files/
// Network/Controls apps).  There is still no pointer device on QEMU virt, so
// the desktop is view-only and serial Esc returns to the shell.
bool available(const BootInfo&);
void set_icon_pack(const char* path);
void run(const BootInfo&);

} // namespace gui
} // namespace cu
