#pragma once

#include "AMD64/types.hpp"

// Minimal UHCI host-controller driver for a USB HID boot-protocol mouse.
// Enumeration uses polled control transfers; the interrupt endpoint is left
// armed in the UHCI schedule and drained by poll_mouse().
namespace cu {
namespace usb {

struct MouseReport {
    i32 dx;
    i32 dy;
    bool left;
    bool right;
    bool middle;
};

// Scans PCI for a UHCI controller, resets it, enumerates the first connected
// port, and leaves the boot mouse interrupt endpoint armed. Safe to call
// once during boot; failure leaves the USB mouse unavailable.
void initialize();

bool mouse_available();

// Drains at most one completed HID report and re-arms the interrupt transfer.
// Returns true when a report was consumed.
bool poll_mouse(MouseReport&);

} // namespace usb
} // namespace cu
