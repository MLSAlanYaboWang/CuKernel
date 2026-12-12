#pragma once

#include "AMD64/types.hpp"

// Minimal UHCI host-controller driver for USB HID mice.  Boot-protocol
// devices report relative deltas; report-protocol devices (for example
// VMware's virtual mouse and QEMU's usb-tablet) are parsed from their HID
// report descriptor and may report absolute axes.
namespace cu {
namespace usb {

struct MouseReport {
    i32 dx;          // relative motion for boot/relative reports
    i32 dy;
    i32 x;           // absolute position normalized to 0..32767
    i32 y;
    bool absolute;   // when true, use x/y instead of dx/dy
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
