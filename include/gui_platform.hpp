#pragma once

#include "types.hpp"

// Platform hooks for the shared desktop compositor in src/module/gui.cpp.
// Each architecture supplies one implementation of these functions; the
// window manager, widgets, themes, and Start menu stay architecture-neutral.
namespace cu {
namespace gui {

struct PointerState {
    i32 x;
    i32 y;
    bool left;
};

namespace platform {

const char* title();
const char* framebuffer_label(); // "LFB" or "GOP"
const char* video_line();
const char* console_line();
const char* kernel_line();
const char* boot_line();
const char* pointer_description();

// True when the platform has a live pointer device the compositor can draw
// and follow.  AArch64 QEMU virt returns false (view-only desktop).
bool pointer_available();
void initialize_pointer(u32 width, u32 height);
void warp_pointer(i32 x, i32 y);
PointerState pointer();

} // namespace platform
} // namespace gui
} // namespace cu
