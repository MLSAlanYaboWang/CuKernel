#pragma once

#include "AMD64/types.hpp"

namespace cu {
namespace mouse {

struct State {
    i32 x;
    i32 y;
    bool left;
    bool right;
    bool middle;
};

// Initializes the 8042 auxiliary device for streaming packets on IRQ12.
void initialize();
void handle_interrupt();
bool available();

// Short source label for the GUI: "PS/2 IRQ12", "USB HID", both, or
// "unavailable".
const char* description();

// Snapshot of the accumulated position and button state. USB reports are
// drained here before the snapshot is taken.
State state();

// Restricts movement to the given screen size and centers the pointer.
void set_bounds(u32 width, u32 height);
void warp(i32 x, i32 y);

} // namespace mouse
} // namespace cu
