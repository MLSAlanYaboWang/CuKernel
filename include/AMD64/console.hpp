#pragma once

#include "AMD64/bootinfo.hpp"
#include "AMD64/types.hpp"

namespace cu {
namespace console {

enum class Color : u8 {
    Black = 0,
    Blue = 1,
    Green = 2,
    Cyan = 3,
    Red = 4,
    Magenta = 5,
    Brown = 6,
    LightGray = 7,
    DarkGray = 8,
    LightBlue = 9,
    LightGreen = 10,
    LightCyan = 11,
    LightRed = 12,
    LightMagenta = 13,
    Yellow = 14,
    White = 15,
};

// Uses the BootInfo linear framebuffer (UEFI GOP or BIOS VBE) when it carries
// a supported one; otherwise falls back to the legacy VGA text buffer.
void initialize(const BootInfo* = nullptr);
void clear();
void set_color(Color, Color = Color::Black);
void reset_color();
void put(char);
void write(const char*);
void write_line(const char*);
void vprintf(const char*, va_list);
void printf(const char*, ...);

// Random-access cell API used by the shell TUI. draw_text() writes a run of
// cells without moving the logical cursor; fill_rect() paints a rectangle.
// Both mirror to the serial port with ANSI cursor addressing.
void set_cursor(usize, usize);
usize cursor_row();
usize cursor_column();
void draw_text(usize, usize, const char*, usize, Color,
               Color = Color::Black);
void fill_rect(usize, usize, usize, usize, char, Color,
               Color = Color::Black);

// When a sink is installed, put() diverts characters to it instead of the
// display. The shell uses this to capture a worker terminal's output.
using Sink = void (*)(void*, char, u8);
void set_sink(Sink, void*);

// Logical text-grid size of the active backend. The framebuffer backend
// derives this from the GOP dimensions and the glyph cell size; the VGA text
// and serial backends report 80x25.
usize columns();
usize rows();

} // namespace console
} // namespace cu
