#pragma once

#include "AMD64/bootinfo.hpp"
#include "AMD64/types.hpp"
#include "cufont.hpp"

// Linear framebuffer primitives shared by the GUI. The console keeps its own
// text renderer; this interface draws raw pixels and glyphs using the same
// BootInfo geometry and pixel formats.
namespace cu {
namespace framebuffer {

// Validates the BootInfo framebuffer record and makes it the active surface.
// Returns false when the firmware did not supply a supported RGBX/BGRX mode.
bool initialize(const BootInfo*);

bool available();
usize width();
usize height();
usize stride();

// Packs an RGB triple for the active pixel format.
u32 color(u8 red, u8 green, u8 blue);

u32 pixel_at(isize x, isize y);
void pixel(isize x, isize y, u32 value);
void fill_rect(isize x, isize y, usize width, usize height, u32 value);
void draw_rect(isize x, isize y, usize width, usize height, u32 value);
void line(isize x0, isize y0, isize x1, isize y1, u32 value);

// Draws the embedded 10x16 console font with a transparent background.
void draw_text(isize x, isize y, const char* text, u32 value,
               usize scale = 1);
usize text_width(const char* text, usize scale = 1);

// Selects a CuFont for draw_text/text_width; null restores the 10x16
// console font.  The Font object must outlive its use.
void set_text_font(const cufont::Font* font);
const cufont::Font* text_font();

} // namespace framebuffer
} // namespace cu
