#include "console.hpp"
#include "lib.hpp"
#include "serial.hpp"
#include "types.hpp"

namespace cu {
namespace console {

namespace {

// The PL011 serial terminal has no geometry query, so the console keeps the
// conventional 80x25 grid.
constexpr usize COLUMNS = 80;
constexpr usize ROWS = 25;

usize g_row = 0;
usize g_column = 0;
u8 g_attribute = 0x07;
Sink g_sink = nullptr;
void* g_sink_context = nullptr;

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

void serial_sgr(Color foreground, Color background)
{
    serial::write("\x1b[");
    serial_uint(ansi_foreground(foreground));
    serial::put(';');
    serial_uint(ansi_background(background));
    serial::put('m');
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
    (void)boot_info;
    serial::initialize();
    g_row = 0;
    g_column = 0;
    g_attribute = 0x07;
    reset_color();
}

void clear()
{
    serial::write("\x1b[2J\x1b[H");
    g_row = 0;
    g_column = 0;
}

void set_color(Color foreground, Color background)
{
    g_attribute = static_cast<u8>(foreground) |
                  static_cast<u8>(static_cast<u8>(background) << 4);
    serial_sgr(foreground, background);
}

void reset_color()
{
    g_attribute = 0x07;
    serial::write("\x1b[0m");
}

void put(char value)
{
    if (g_sink != nullptr) {
        g_sink(g_sink_context, value, g_attribute);
        return;
    }

    switch (value) {
    case '\n':
        serial::write("\r\n");
        g_column = 0;
        if (g_row + 1 < ROWS) {
            ++g_row;
        }
        break;
    case '\r':
        serial::put('\r');
        g_column = 0;
        break;
    case '\b':
        serial::write("\b \b");
        if (g_column != 0) {
            --g_column;
        }
        break;
    default:
        serial::put(value);
        if (++g_column >= COLUMNS) {
            g_column = 0;
            if (g_row + 1 < ROWS) {
                ++g_row;
            }
        }
        break;
    }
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
    if (row >= ROWS) {
        row = ROWS - 1;
    }
    if (column >= COLUMNS) {
        column = COLUMNS - 1;
    }
    g_row = row;
    g_column = column;
    serial_escape(row, column);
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
    return COLUMNS;
}

usize rows()
{
    return ROWS;
}

void draw_text(usize row, usize column, const char* text, usize length,
               Color foreground, Color background)
{
    if (text == nullptr || length == 0 || row >= ROWS ||
        column >= COLUMNS) {
        return;
    }
    usize available = COLUMNS - column;
    if (length > available) {
        length = available;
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
    if (top > bottom || left > right || top >= ROWS || left >= COLUMNS) {
        return;
    }
    if (bottom >= ROWS) {
        bottom = ROWS - 1;
    }
    if (right >= COLUMNS) {
        right = COLUMNS - 1;
    }
    char spaces[COLUMNS];
    for (usize index = 0; index < COLUMNS; ++index) {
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
