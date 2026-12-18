#include "gui_platform.hpp"
#include "types.hpp"

namespace cu {
namespace gui {
namespace platform {

namespace {
i32 g_width = 0;
i32 g_height = 0;
} // namespace

const char* title()
{
    return "CuKernel Desktop (AArch64 UEFI)";
}

const char* framebuffer_label()
{
    return "GOP";
}

const char* video_line()
{
    return "UEFI GOP framebuffer";
}

const char* console_line()
{
    return "PL011 serial";
}

const char* kernel_line()
{
    return "AArch64 identity map";
}

const char* boot_line()
{
    return "CuK1 v2 (BootInfo)";
}

const char* pointer_description()
{
    return "none (virt has no HID)";
}

bool pointer_available()
{
    return false;
}

void initialize_pointer(u32 width, u32 height)
{
    g_width = static_cast<i32>(width);
    g_height = static_cast<i32>(height);
}

void warp_pointer(i32 x, i32 y)
{
    (void)x;
    (void)y;
}

PointerState pointer()
{
    return PointerState{g_width / 2, g_height / 2, false};
}

} // namespace platform
} // namespace gui
} // namespace cu
