#include "AMD64/framebuffer.hpp"
#include "AMD64/lib.hpp"
#include "AMD64/types.hpp"
#include "font10x16.hpp"

namespace cu {
namespace framebuffer {

namespace {

volatile u32* g_buffer = nullptr;
usize g_width = 0;
usize g_height = 0;
usize g_stride = 0;
u32 g_format = FRAMEBUFFER_RGBX;
const cufont::Font* g_font = nullptr;

u32 pack_rgbx(u8 red, u8 green, u8 blue)
{
    return 0xFF000000U | (static_cast<u32>(blue) << 16) |
           (static_cast<u32>(green) << 8) | static_cast<u32>(red);
}

u32 pack_bgrx(u8 red, u8 green, u8 blue)
{
    return 0xFF000000U | (static_cast<u32>(red) << 16) |
           (static_cast<u32>(green) << 8) | static_cast<u32>(blue);
}

} // namespace

bool initialize(const BootInfo* boot_info)
{
    g_buffer = nullptr;
    g_width = 0;
    g_height = 0;
    g_stride = 0;
    g_format = FRAMEBUFFER_RGBX;

    if (boot_info == nullptr || boot_info->magic != BOOTINFO_MAGIC ||
        boot_info->version != BOOTINFO_VERSION ||
        boot_info->framebuffer_address == 0 ||
        boot_info->framebuffer_size == 0 ||
        boot_info->framebuffer_width == 0 ||
        boot_info->framebuffer_height == 0 ||
        boot_info->framebuffer_pixels_per_scanline <
            boot_info->framebuffer_width ||
        (boot_info->framebuffer_format != FRAMEBUFFER_RGBX &&
         boot_info->framebuffer_format != FRAMEBUFFER_BGRX)) {
        return false;
    }

    g_buffer = reinterpret_cast<volatile u32*>(
        static_cast<uptr>(boot_info->framebuffer_address));
    g_width = boot_info->framebuffer_width;
    g_height = boot_info->framebuffer_height;
    g_stride = boot_info->framebuffer_pixels_per_scanline;
    g_format = boot_info->framebuffer_format;
    return true;
}

bool available()
{
    return g_buffer != nullptr;
}

usize width()
{
    return g_width;
}

usize height()
{
    return g_height;
}

usize stride()
{
    return g_stride;
}

u32 color(u8 red, u8 green, u8 blue)
{
    return g_format == FRAMEBUFFER_BGRX ? pack_bgrx(red, green, blue)
                                        : pack_rgbx(red, green, blue);
}

u32 pixel_at(isize x, isize y)
{
    if (g_buffer == nullptr || x < 0 || y < 0 ||
        static_cast<usize>(x) >= g_width ||
        static_cast<usize>(y) >= g_height) {
        return 0;
    }
    return g_buffer[static_cast<usize>(y) * g_stride +
                    static_cast<usize>(x)];
}

void pixel(isize x, isize y, u32 value)
{
    if (g_buffer == nullptr || x < 0 || y < 0 ||
        static_cast<usize>(x) >= g_width ||
        static_cast<usize>(y) >= g_height) {
        return;
    }
    g_buffer[static_cast<usize>(y) * g_stride +
             static_cast<usize>(x)] = value;
}

void fill_rect(isize x, isize y, usize width, usize height, u32 value)
{
    if (g_buffer == nullptr || width == 0 || height == 0) {
        return;
    }
    isize left = x < 0 ? 0 : x;
    isize top = y < 0 ? 0 : y;
    isize right = x + static_cast<isize>(width);
    isize bottom = y + static_cast<isize>(height);
    if (right > static_cast<isize>(g_width)) {
        right = static_cast<isize>(g_width);
    }
    if (bottom > static_cast<isize>(g_height)) {
        bottom = static_cast<isize>(g_height);
    }
    if (left >= right || top >= bottom) {
        return;
    }

    const usize count = static_cast<usize>(right - left);
    for (isize row = top; row < bottom; ++row) {
        volatile u32* destination =
            g_buffer + static_cast<usize>(row) * g_stride +
            static_cast<usize>(left);
        for (usize column = 0; column < count; ++column) {
            destination[column] = value;
        }
    }
}

void draw_rect(isize x, isize y, usize width, usize height, u32 value)
{
    if (width == 0 || height == 0) {
        return;
    }
    fill_rect(x, y, width, 1, value);
    fill_rect(x, y + static_cast<isize>(height) - 1, width, 1, value);
    fill_rect(x, y, 1, height, value);
    fill_rect(x + static_cast<isize>(width) - 1, y, 1, height, value);
}

void line(isize x0, isize y0, isize x1, isize y1, u32 value)
{
    isize dx = x1 > x0 ? x1 - x0 : x0 - x1;
    isize dy = y1 > y0 ? y1 - y0 : y0 - y1;
    const isize sx = x0 < x1 ? 1 : -1;
    const isize sy = y0 < y1 ? 1 : -1;
    isize error = dx - dy;

    for (;;) {
        pixel(x0, y0, value);
        if (x0 == x1 && y0 == y1) {
            break;
        }
        const isize doubled = error * 2;
        if (doubled > -dy) {
            error -= dy;
            x0 += sx;
        }
        if (doubled < dx) {
            error += dx;
            y0 += sy;
        }
    }
}

void set_text_font(const cufont::Font* font)
{
    g_font = font;
}

const cufont::Font* text_font()
{
    return g_font;
}

void draw_text(isize x, isize y, const char* text, u32 value, usize scale)
{
    if (text == nullptr || scale == 0) {
        return;
    }
    isize cursor_x = x;
    for (const char* scan = text; *scan != '\0'; ++scan) {
        u32 character = static_cast<u8>(*scan);
        if (character < 0x20 || character >= 0x7F) {
            character = '?';
        }
        if (g_font != nullptr) {
            const u8* glyph_data = cufont::glyph(*g_font, character);
            for (usize row = 0; row < g_font->cell_height; ++row) {
                const u16 bits = cufont::row_bits(
                    *g_font, glyph_data, static_cast<u32>(row));
                for (usize column = 0; column < g_font->cell_width;
                     ++column) {
                    if ((bits & static_cast<u16>(1U << column)) == 0) {
                        continue;
                    }
                    if (scale == 1) {
                        pixel(cursor_x + static_cast<isize>(column),
                              y + static_cast<isize>(row), value);
                    } else {
                        fill_rect(
                            cursor_x + static_cast<isize>(column * scale),
                            y + static_cast<isize>(row * scale), scale, scale,
                            value);
                    }
                }
            }
            cursor_x += static_cast<isize>(
                cufont::advance(*g_font, character) * scale);
            continue;
        }
        const usize glyph =
            static_cast<usize>(character - 0x20);
        for (usize row = 0; row < console::font::GLYPH_HEIGHT; ++row) {
            const u16 bits = console::font::GLYPHS[glyph][row];
            for (usize column = 0; column < console::font::GLYPH_WIDTH;
                 ++column) {
                if ((bits & static_cast<u16>(1U << column)) == 0) {
                    continue;
                }
                if (scale == 1) {
                    pixel(cursor_x + static_cast<isize>(column),
                          y + static_cast<isize>(row), value);
                } else {
                    fill_rect(cursor_x + static_cast<isize>(column * scale),
                              y + static_cast<isize>(row * scale), scale,
                              scale, value);
                }
            }
        }
        cursor_x += static_cast<isize>(console::font::GLYPH_WIDTH * scale);
    }
}

usize text_width(const char* text, usize scale)
{
    if (text == nullptr || scale == 0) {
        return 0;
    }
    if (g_font == nullptr) {
        return strlen(text) * console::font::GLYPH_WIDTH * scale;
    }
    usize total = 0;
    for (const char* scan = text; *scan != '\0'; ++scan) {
        u32 character = static_cast<u8>(*scan);
        if (character < 0x20 || character >= 0x7F) {
            character = '?';
        }
        total += cufont::advance(*g_font, character) * scale;
    }
    return total;
}

} // namespace framebuffer
} // namespace cu
