#pragma once

#include "types.hpp"

// CuIc v1 — icon archive.  A `.cuic` is an MXA container with mandatory PNG
// members (32x32.png, 64x64.png, 128x128.png) and optional raw `CUIR` pixel
// members (32x32.rgba, ...).  The kernel has no PNG decoder, so the desktop
// reads the raw members; host tools always keep the PNGs for interchange.
namespace cu {
namespace cuic {

constexpr u32 RGBA_MAGIC = 0x52495543; // 'CUIR'
constexpr u32 RGBA_HEADER_SIZE = 16;
constexpr u32 SIZES[3] = {32, 64, 128};

struct Icon {
    u32 width;
    u32 height;
    const u8* pixels; // RGBA8888, top-down
};

// Extracts the nearest raw RGBA member at or above `requested_size` (falling
// back downward when no larger member exists) from the complete `.cuic`
// bytes in `container`.  The selected CUIR member is copied into `storage`,
// which must hold at least RGBA_HEADER_SIZE + size*size*4 bytes; `icon`
// points into it.
//
//     u8 buffer[128 * 128 * 4 + 16];
//     Icon icon;
//     cuic::load_rgba(container, size, 64, buffer, sizeof(buffer), icon);
bool load_rgba(const u8* container, usize container_size, u32 requested_size,
               u8* storage, usize storage_capacity, Icon& icon);

} // namespace cuic
} // namespace cu
