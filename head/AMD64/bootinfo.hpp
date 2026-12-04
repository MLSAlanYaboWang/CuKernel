#pragma once

#include "AMD64/types.hpp"

namespace cu {

// "CuK1" in little-endian byte order.
constexpr u32 BOOTINFO_MAGIC = 0x314B7543U;
constexpr u32 BOOTINFO_VERSION = 2;

// Linear framebuffer pixel formats, matching EFI_GRAPHICS_PIXEL_FORMAT.
constexpr u32 FRAMEBUFFER_RGBX = 0;
constexpr u32 FRAMEBUFFER_BGRX = 1;
constexpr u32 FRAMEBUFFER_BITMASK = 2;
constexpr u32 FRAMEBUFFER_BLT_ONLY = 3;

// Both structures are written by the stage-2 loader in low memory and are
// immutable once kernel_main() starts.
struct MemoryMapEntry {
    u64 base;
    u64 length;
    u32 type;
    u32 acpi_extended_attributes;
} __attribute__((packed));

struct BootInfo {
    u32 magic;
    u32 version;
    u64 memory_map_address;
    u32 memory_map_count;
    u32 boot_drive;
    u64 kernel_physical_address;
    u64 kernel_image_size;
    u64 higher_half_base;

    // Linear framebuffer supplied by UEFI GOP or the BIOS VBE mode setter.
    // All fields are zero when the firmware offered no supported mode, in
    // which case the console uses the legacy VGA text buffer instead.
    u64 framebuffer_address;
    u64 framebuffer_size;
    u32 framebuffer_width;
    u32 framebuffer_height;
    u32 framebuffer_pixels_per_scanline;
    u32 framebuffer_format;
} __attribute__((packed));

static_assert(sizeof(MemoryMapEntry) == 24, "firmware E820 entry layout changed");
static_assert(sizeof(BootInfo) == 80, "boot information ABI changed");

constexpr u32 MEMORY_TYPE_USABLE = 1;
constexpr u32 MEMORY_TYPE_RESERVED = 2;

} // namespace cu
