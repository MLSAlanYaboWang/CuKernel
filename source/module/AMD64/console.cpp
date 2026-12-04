#include "AMD64/console.hpp"
#include "AMD64/io.hpp"
#include "AMD64/lib.hpp"
#include "AMD64/serial.hpp"
#include "AMD64/types.hpp"
#include "font10x16.hpp"

namespace cu {
namespace console {

namespace {

constexpr uptr VGA_TEXT_BUFFER = 0xB8000;
constexpr u16 VGA_INDEX_PORT = 0x3D4;
constexpr u16 VGA_DATA_PORT = 0x3D5;

// Legacy VGA text mode is fixed at 80x25. The UEFI framebuffer backend uses
// as many 10x16 glyph cells as fit, bounded by the static cell buffer.
constexpr usize VGA_COLUMNS = 80;
constexpr usize VGA_ROWS = 25;
constexpr usize MAX_COLUMNS = 256;
constexpr usize MAX_ROWS = 145;

volatile u16* const g_text = reinterpret_cast<volatile u16*>(VGA_TEXT_BUFFER);
usize g_row = 0;
usize g_column = 0;
usize g_columns = VGA_COLUMNS;
usize g_rows = VGA_ROWS;
u8 g_attribute = 0x0F;

volatile u32* g_framebuffer = nullptr;
usize g_fb_width = 0;
usize g_fb_height = 0;
usize g_fb_stride = 0;
u32 g_fb_format = 0;
usize g_fb_cursor_row = 0;
usize g_fb_cursor_column = 0;

Sink g_sink = nullptr;
void* g_sink_context = nullptr;

// Cell buffer sized for the largest supported text grid and rendered to
// either the VGA text buffer or the UEFI linear framebuffer.
u16 g_cells[MAX_ROWS * MAX_COLUMNS];

constexpr u32 VGA_PALETTE[16] = {
    0x000000, 0x0000AA, 0x00AA00, 0x00AAAA, 0xAA0000, 0xAA00AA,
    0xAA5500, 0xAAAAAA, 0x555555, 0x5555FF, 0x55FF55, 0x55FFFF,
    0xFF5555, 0xFF55FF, 0xFFFF55, 0xFFFFFF,
};

u8 make_attribute(Color foreground, Color background)
{
    return static_cast<u8>(foreground) |
           static_cast<u8>(static_cast<u8>(background) << 4);
}

u16 make_cell(char character, u8 attribute)
{
    return static_cast<u16>(static_cast<u8>(character)) |
           (static_cast<u16>(attribute) << 8);
}

u32 framebuffer_color(u8 index)
{
    const u32 rgb = VGA_PALETTE[index & 0x0F];
    const u32 red = (rgb >> 16) & 0xFF;
    const u32 green = (rgb >> 8) & 0xFF;
    const u32 blue = rgb & 0xFF;
    if (g_fb_format == FRAMEBUFFER_BGRX) {
        return 0xFF000000U | (red << 16) | (green << 8) | blue;
    }
    return 0xFF000000U | (blue << 16) | (green << 8) | red;
}

void framebuffer_pixel(usize x, usize y, u32 color)
{
    if (x < g_fb_width && y < g_fb_height) {
        g_framebuffer[y * g_fb_stride + x] = color;
    }
}

void framebuffer_clear_all(u32 color)
{
    if (g_framebuffer == nullptr) {
        return;
    }
    for (usize y = 0; y < g_fb_height; ++y) {
        for (usize x = 0; x < g_fb_width; ++x) {
            g_framebuffer[y * g_fb_stride + x] = color;
        }
    }
}

void serial_uint(u32 value)
{
    char digits[12];
    u32 count = 0;
    do {
        digits[count++] = static_cast<char>('0' + (value % 10));
        value /= 10;
    } while (value != 0);
    while (count != 0) {
        serial::put(digits[--count]);
    }
}

void serial_escape(usize row, usize column)
{
    serial::write("\x1b[");
    serial_uint(static_cast<u32>(row + 1));
    serial::put(';');
    serial_uint(static_cast<u32>(column + 1));
    serial::put('H');
}

u32 ansi_foreground(Color color)
{
    const u8 index = static_cast<u8>(color);
    return index < 8 ? 30U + index : 90U + (index - 8);
}

u32 ansi_background(Color color)
{
    const u8 index = static_cast<u8>(color);
    return index < 8 ? 40U + index : 100U + (index - 8);
}

void serial_sgr(Color foreground, Color background)
{
    serial::write("\x1b[");
    serial_uint(ansi_foreground(foreground));
    serial::put(';');
    serial_uint(ansi_background(background));
    serial::put('m');
}

void render_cell(usize row, usize column)
{
    const usize index = row * g_columns + column;
    const u16 cell = g_cells[index];
    if (g_framebuffer == nullptr) {
        g_text[index] = cell;
        return;
    }

    const u8 character = static_cast<u8>(cell & 0xFF);
    const u8 attribute = static_cast<u8>(cell >> 8);
    const u32 foreground = framebuffer_color(attribute & 0x0F);
    const u32 background = framebuffer_color((attribute >> 4) & 0x0F);
    const usize glyph_index =
        (character >= 0x20 && character < 0x80)
            ? static_cast<usize>(character - 0x20)
            : static_cast<usize>('?' - 0x20);
    const usize x0 = column * font::GLYPH_WIDTH;
    const usize y0 = row * font::GLYPH_HEIGHT;

    for (usize y = 0; y < font::GLYPH_HEIGHT; ++y) {
        const u16 bits = font::GLYPHS[glyph_index][y];
        for (usize x = 0; x < font::GLYPH_WIDTH; ++x) {
            const bool set = (bits & static_cast<u16>(1U << x)) != 0;
            framebuffer_pixel(x0 + x, y0 + y, set ? foreground : background);
        }
    }

    if (row == g_fb_cursor_row && column == g_fb_cursor_column) {
        for (usize x = 0; x < font::GLYPH_WIDTH; ++x) {
            framebuffer_pixel(x0 + x, y0 + font::GLYPH_HEIGHT - 1,
                              foreground);
        }
    }
}

void render_all()
{
    for (usize row = 0; row < g_rows; ++row) {
        for (usize column = 0; column < g_columns; ++column) {
            render_cell(row, column);
        }
    }
}

void update_cursor()
{
    if (g_framebuffer != nullptr) {
        const usize previous_row = g_fb_cursor_row;
        const usize previous_column = g_fb_cursor_column;
        g_fb_cursor_row = g_row;
        g_fb_cursor_column = g_column;
        if (previous_row < g_rows && previous_column < g_columns) {
            render_cell(previous_row, previous_column);
        }
        if (g_row < g_rows && g_column < g_columns) {
            render_cell(g_row, g_column);
        }
        return;
    }

    const u16 position = static_cast<u16>(g_row * g_columns + g_column);
    io_outb(VGA_INDEX_PORT, 0x0F);
    io_outb(VGA_DATA_PORT, static_cast<u8>(position & 0xFF));
    io_outb(VGA_INDEX_PORT, 0x0E);
    io_outb(VGA_DATA_PORT, static_cast<u8>((position >> 8) & 0xFF));
}

void scroll()
{
    while (g_row >= g_rows) {
        for (usize row = 1; row < g_rows; ++row) {
            for (usize column = 0; column < g_columns; ++column) {
                g_cells[(row - 1) * g_columns + column] =
                    g_cells[row * g_columns + column];
            }
        }
        for (usize column = 0; column < g_columns; ++column) {
            g_cells[(g_rows - 1) * g_columns + column] =
                make_cell(' ', g_attribute);
        }
        --g_row;
    }

    if (g_framebuffer != nullptr) {
        g_fb_cursor_row = g_row;
        g_fb_cursor_column = g_column;
    }
    render_all();
}

void emit_spaces(u32 count)
{
    for (u32 index = 0; index < count; ++index) {
        put(' ');
    }
}

char digit_character(u32 digit, bool uppercase)
{
    if (digit < 10) {
        return static_cast<char>('0' + digit);
    }
    return static_cast<char>((uppercase ? 'A' : 'a') + (digit - 10));
}

void emit_unsigned(u64 value, u32 base, bool negative, u32 width,
                   bool zero_pad, bool uppercase)
{
    char digits[24];
    u32 digit_count = 0;

    do {
        const u32 digit = static_cast<u32>(value % base);
        digits[digit_count++] = digit_character(digit, uppercase);
        value /= base;
    } while (value != 0);

    const u32 sign_count = negative ? 1 : 0;
    const u32 total = digit_count + sign_count;
    const u32 padding = width > total ? width - total : 0;

    if (!zero_pad) {
        emit_spaces(padding);
    }
    if (negative) {
        put('-');
    }
    if (zero_pad) {
        for (u32 index = 0; index < padding; ++index) {
            put('0');
        }
    }

    while (digit_count != 0) {
        put(digits[--digit_count]);
    }
}

void emit_pointer(u64 value)
{
    write("0x");
    for (i32 shift = 60; shift >= 0; shift -= 4) {
        put(digit_character(static_cast<u32>((value >> shift) & 0xF), false));
    }
}

} // namespace

void initialize(const BootInfo* boot_info)
{
    g_framebuffer = nullptr;
    g_fb_width = 0;
    g_fb_height = 0;
    g_fb_stride = 0;
    g_fb_format = 0;
    g_columns = VGA_COLUMNS;
    g_rows = VGA_ROWS;

    if (boot_info != nullptr && boot_info->magic == BOOTINFO_MAGIC &&
        boot_info->version == BOOTINFO_VERSION &&
        boot_info->framebuffer_address != 0 &&
        boot_info->framebuffer_size != 0 &&
        boot_info->framebuffer_width != 0 &&
        boot_info->framebuffer_height != 0 &&
        boot_info->framebuffer_pixels_per_scanline >=
            boot_info->framebuffer_width &&
        (boot_info->framebuffer_format == FRAMEBUFFER_RGBX ||
         boot_info->framebuffer_format == FRAMEBUFFER_BGRX)) {
        g_framebuffer = reinterpret_cast<volatile u32*>(
            static_cast<uptr>(boot_info->framebuffer_address));
        g_fb_width = boot_info->framebuffer_width;
        g_fb_height = boot_info->framebuffer_height;
        g_fb_stride = boot_info->framebuffer_pixels_per_scanline;
        g_fb_format = boot_info->framebuffer_format;

        usize columns = g_fb_width / font::GLYPH_WIDTH;
        usize rows = g_fb_height / font::GLYPH_HEIGHT;
        if (columns > MAX_COLUMNS) {
            columns = MAX_COLUMNS;
        }
        if (rows > MAX_ROWS) {
            rows = MAX_ROWS;
        }
        g_columns = columns == 0 ? 1 : columns;
        g_rows = rows == 0 ? 1 : rows;
    }

    g_row = 0;
    g_column = 0;
    g_fb_cursor_row = 0;
    g_fb_cursor_column = 0;
    g_attribute = make_attribute(Color::LightGray, Color::Black);
    framebuffer_clear_all(framebuffer_color(0));
    clear();
}

void clear()
{
    for (usize index = 0; index < g_columns * g_rows; ++index) {
        g_cells[index] = make_cell(' ', g_attribute);
    }
    g_row = 0;
    g_column = 0;
    g_fb_cursor_row = 0;
    g_fb_cursor_column = 0;
    render_all();
    update_cursor();
}

void set_color(Color foreground, Color background)
{
    g_attribute = make_attribute(foreground, background);
}

void reset_color()
{
    g_attribute = make_attribute(Color::LightGray, Color::Black);
}

void put(char value)
{
    if (g_sink != nullptr) {
        g_sink(g_sink_context, value, g_attribute);
        return;
    }

    if (value == '\n') {
        serial::put('\r');
        serial::put('\n');
    } else {
        serial::put(value);
    }

    switch (value) {
    case '\n':
        g_column = 0;
        ++g_row;
        scroll();
        break;
    case '\r':
        g_column = 0;
        break;
    case '\b':
        if (g_column != 0) {
            --g_column;
            g_cells[g_row * g_columns + g_column] =
                make_cell(' ', g_attribute);
            render_cell(g_row, g_column);
            serial::write(" \b");
        }
        break;
    case '\t':
        do {
            put(' ');
        } while ((g_column % 4) != 0);
        break;
    default:
        if (static_cast<u8>(value) >= 0x20) {
            g_cells[g_row * g_columns + g_column] =
                make_cell(value, g_attribute);
            render_cell(g_row, g_column);
            ++g_column;
            if (g_column >= g_columns) {
                g_column = 0;
                ++g_row;
                scroll();
            }
        }
        break;
    }

    update_cursor();
}

void write(const char* text)
{
    if (text == nullptr) {
        return;
    }
    while (*text != '\0') {
        put(*text++);
    }
}

void write_line(const char* text)
{
    write(text);
    put('\n');
}

void vprintf(const char* format, va_list arguments)
{
    if (format == nullptr) {
        return;
    }

    va_list args;
    __builtin_va_copy(args, arguments);

    const char* cursor = format;
    while (*cursor != '\0') {
        if (*cursor != '%') {
            put(*cursor++);
            continue;
        }

        ++cursor;
        if (*cursor == '%') {
            put('%');
            ++cursor;
            continue;
        }

        bool zero_pad = false;
        if (*cursor == '0') {
            zero_pad = true;
            ++cursor;
        }

        u32 width = 0;
        while (*cursor >= '0' && *cursor <= '9') {
            width = width * 10 + static_cast<u32>(*cursor - '0');
            ++cursor;
        }

        u32 long_count = 0;
        while (*cursor == 'l') {
            ++long_count;
            ++cursor;
        }
        bool size_type = false;
        if (*cursor == 'z') {
            size_type = true;
            ++cursor;
        }

        const char specifier = *cursor;
        if (specifier == '\0') {
            break;
        }
        ++cursor;

        switch (specifier) {
        case 'c': {
            const char value = static_cast<char>(__builtin_va_arg(args, int));
            if (width > 1) {
                emit_spaces(width - 1);
            }
            put(value);
            break;
        }
        case 's': {
            const char* value = __builtin_va_arg(args, const char*);
            if (value == nullptr) {
                value = "(null)";
            }
            const usize length = strlen(value);
            if (width > length) {
                emit_spaces(static_cast<u32>(width - length));
            }
            write(value);
            break;
        }
        case 'd':
        case 'i': {
            i64 value;
            if (size_type) {
                value = static_cast<i64>(__builtin_va_arg(args, isize));
            } else if (long_count >= 1) {
                value = __builtin_va_arg(args, i64);
            } else {
                value = static_cast<i64>(__builtin_va_arg(args, int));
            }
            const bool negative = value < 0;
            const u64 magnitude = negative
                                      ? 0ULL - static_cast<u64>(value)
                                      : static_cast<u64>(value);
            emit_unsigned(magnitude, 10, negative, width, zero_pad, false);
            break;
        }
        case 'u':
        case 'x':
        case 'X': {
            u64 value;
            if (size_type) {
                value = static_cast<u64>(__builtin_va_arg(args, usize));
            } else if (long_count >= 1) {
                value = __builtin_va_arg(args, u64);
            } else {
                value = static_cast<u64>(__builtin_va_arg(args, unsigned int));
            }
            const u32 base = specifier == 'u' ? 10U : 16U;
            emit_unsigned(value, base, false, width, zero_pad, specifier == 'X');
            break;
        }
        case 'p':
            emit_pointer(__builtin_va_arg(args, uptr));
            break;
        default:
            put('%');
            put(specifier);
            break;
        }
    }

    __builtin_va_end(args);
}

void printf(const char* format, ...)
{
    va_list arguments;
    __builtin_va_start(arguments, format);
    vprintf(format, arguments);
    __builtin_va_end(arguments);
}

void set_cursor(usize row, usize column)
{
    if (row >= g_rows) {
        row = g_rows - 1;
    }
    if (column >= g_columns) {
        column = g_columns - 1;
    }
    g_row = row;
    g_column = column;
    serial_escape(row, column);
    update_cursor();
}

usize cursor_row()
{
    return g_row;
}

usize cursor_column()
{
    return g_column;
}

usize columns()
{
    return g_columns;
}

usize rows()
{
    return g_rows;
}

void draw_text(usize row, usize column, const char* text, usize length,
               Color foreground, Color background)
{
    if (text == nullptr || length == 0 || row >= g_rows ||
        column >= g_columns) {
        return;
    }
    usize available = g_columns - column;
    if (length > available) {
        length = available;
    }

    const u8 attribute = make_attribute(foreground, background);
    for (usize index = 0; index < length; ++index) {
        char value = text[index];
        if (value < 0x20 || static_cast<u8>(value) >= 0x7F) {
            value = ' ';
        }
        const usize cell_index = row * g_columns + column + index;
        g_cells[cell_index] = make_cell(value, attribute);
        render_cell(row, column + index);
    }

    serial_escape(row, column);
    serial_sgr(foreground, background);
    for (usize index = 0; index < length; ++index) {
        char value = text[index];
        if (value < 0x20 || static_cast<u8>(value) >= 0x7F) {
            value = ' ';
        }
        serial::put(value);
    }
    serial::write("\x1b[0m");
}

void fill_rect(usize top, usize left, usize bottom, usize right, char value,
               Color foreground, Color background)
{
    if (top > bottom || left > right || top >= g_rows || left >= g_columns) {
        return;
    }
    if (bottom >= g_rows) {
        bottom = g_rows - 1;
    }
    if (right >= g_columns) {
        right = g_columns - 1;
    }
    char spaces[MAX_COLUMNS];
    for (usize index = 0; index < MAX_COLUMNS; ++index) {
        spaces[index] = value;
    }
    const usize width = right - left + 1;
    for (usize row = top; row <= bottom; ++row) {
        draw_text(row, left, spaces, width, foreground, background);
    }
}

void set_sink(Sink sink, void* context)
{
    g_sink = sink;
    g_sink_context = context;
}

} // namespace console
} // namespace cu
