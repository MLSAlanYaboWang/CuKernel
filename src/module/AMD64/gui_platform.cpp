#include "gui_platform.hpp"
#include "AMD64/mouse.hpp"
#include "AMD64/types.hpp"

namespace cu {
namespace gui {
namespace platform {

const char* title()
{
    return "CuKernel Desktop";
}

const char* framebuffer_label()
{
    return "LFB";
}

const char* video_line()
{
    return "linear framebuffer";
}

const char* console_line()
{
    return "text over framebuffer";
}

const char* kernel_line()
{
    return "stage 2, higher half";
}

const char* boot_line()
{
    return "CuK1 v2";
}

const char* pointer_description()
{
    return mouse::description();
}

bool pointer_available()
{
    return true;
}

void initialize_pointer(u32 width, u32 height)
{
    // The kernel initializes the pointer during boot. Re-running the 8042
    // handshake with interrupts enabled would race with the packet stream.
    if (!mouse::available()) {
        mouse::initialize();
    }
    mouse::set_bounds(width, height);
    mouse::warp(static_cast<i32>(width / 2), static_cast<i32>(height / 2));
}

void warp_pointer(i32 x, i32 y)
{
    mouse::warp(x, y);
}

PointerState pointer()
{
    const mouse::State state = mouse::state();
    return PointerState{state.x, state.y, state.left};
}

} // namespace platform
} // namespace gui
} // namespace cu
