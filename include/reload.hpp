#pragma once

#include "bootinfo.hpp"

// Warm kernel reload. The image is staged outside the destination, the boot
// record and memory map are copied to stable pages (AMD64), or the device-tree
// pointer is handed to the new kernel (AArch64). A trampoline copies the image
// over the running kernel, installs a minimal page table where the kernel
// window needs it, and jumps to the entry. The new kernel then reinitializes
// every subsystem from refreshed boot data. Returns false if the source cannot
// be read or is not a CuKernel image.
namespace cu {
namespace reload {

bool kernel_image(const BootInfo&, const char* path);

} // namespace reload
} // namespace cu
