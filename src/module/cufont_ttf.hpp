#pragma once

#include "cufont.hpp"

namespace cu {
namespace cufont {

constexpr u32 TTF_FIRST_CODEPOINT = 0x20;
constexpr u32 TTF_GLYPH_COUNT = 0x7F - 0x20; // ASCII 32..126
constexpr u32 TTF_CELL_WIDTH = 16;

// Rasterizes ASCII 32..126 from the first TrueType face in `blob` into
// `glyphs` (TTF_GLYPH_COUNT * 2 * pixel_height bytes; 16-bit little-endian
// rows with bit 0 = leftmost pixel) and `advances` (TTF_GLYPH_COUNT bytes).
// Returns false for unsupported outlines (for example CFF/OTTO) or malformed
// tables.  family/style are filled with printable fallback names.
bool ttf_rasterize_ascii(const u8* blob, usize size, u32 pixel_height,
                         u8* glyphs, usize glyph_capacity,
                         u8* advances, usize advance_capacity,
                         u16& ascent, u16& descent,
                         char* family, usize family_capacity,
                         char* style, usize style_capacity);

} // namespace cufont
} // namespace cu
