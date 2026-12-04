#pragma once

#include "AMD64/usb.hpp"

// Minimal xHCI (USB 3.0) host-controller driver for a HID boot-protocol
// mouse. It uses polled command/event rings and a single interrupt endpoint.
namespace cu {
namespace xhci {

void initialize();
bool mouse_available();
bool poll_mouse(usb::MouseReport&);

} // namespace xhci
} // namespace cu
