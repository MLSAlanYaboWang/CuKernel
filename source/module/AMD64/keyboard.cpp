#include "AMD64/cpu.hpp"
#include "AMD64/io.hpp"
#include "AMD64/keyboard.hpp"
#include "AMD64/types.hpp"

namespace cu {
namespace keyboard {

namespace {

constexpr u16 DATA_PORT = 0x60;
constexpr u16 STATUS_PORT = 0x64;
constexpr usize BUFFER_SIZE = 256;

// Scan code set 1. Returning zero means the key has no text representation.
char character_for(u8 scancode, bool shifted)
{
    switch (scancode) {
    case 0x01:
        return 27;
    case 0x02:
        return shifted ? '!' : '1';
    case 0x03:
        return shifted ? '@' : '2';
    case 0x04:
        return shifted ? '#' : '3';
    case 0x05:
        return shifted ? '$' : '4';
    case 0x06:
        return shifted ? '%' : '5';
    case 0x07:
        return shifted ? '^' : '6';
    case 0x08:
        return shifted ? '&' : '7';
    case 0x09:
        return shifted ? '*' : '8';
    case 0x0A:
        return shifted ? '(' : '9';
    case 0x0B:
        return shifted ? ')' : '0';
    case 0x0C:
        return shifted ? '_' : '-';
    case 0x0D:
        return shifted ? '+' : '=';
    case 0x0E:
        return '\b';
    case 0x0F:
        return '\t';
    case 0x10:
        return shifted ? 'Q' : 'q';
    case 0x11:
        return shifted ? 'W' : 'w';
    case 0x12:
        return shifted ? 'E' : 'e';
    case 0x13:
        return shifted ? 'R' : 'r';
    case 0x14:
        return shifted ? 'T' : 't';
    case 0x15:
        return shifted ? 'Y' : 'y';
    case 0x16:
        return shifted ? 'U' : 'u';
    case 0x17:
        return shifted ? 'I' : 'i';
    case 0x18:
        return shifted ? 'O' : 'o';
    case 0x19:
        return shifted ? 'P' : 'p';
    case 0x1A:
        return shifted ? '{' : '[';
    case 0x1B:
        return shifted ? '}' : ']';
    case 0x1C:
        return '\n';
    case 0x1E:
        return shifted ? 'A' : 'a';
    case 0x1F:
        return shifted ? 'S' : 's';
    case 0x20:
        return shifted ? 'D' : 'd';
    case 0x21:
        return shifted ? 'F' : 'f';
    case 0x22:
        return shifted ? 'G' : 'g';
    case 0x23:
        return shifted ? 'H' : 'h';
    case 0x24:
        return shifted ? 'J' : 'j';
    case 0x25:
        return shifted ? 'K' : 'k';
    case 0x26:
        return shifted ? 'L' : 'l';
    case 0x27:
        return shifted ? ':' : ';';
    case 0x28:
        return shifted ? '"' : '\'';
    case 0x29:
        return shifted ? '~' : '`';
    case 0x2B:
        return shifted ? '|' : '\\';
    case 0x2C:
        return shifted ? 'Z' : 'z';
    case 0x2D:
        return shifted ? 'X' : 'x';
    case 0x2E:
        return shifted ? 'C' : 'c';
    case 0x2F:
        return shifted ? 'V' : 'v';
    case 0x30:
        return shifted ? 'B' : 'b';
    case 0x31:
        return shifted ? 'N' : 'n';
    case 0x32:
        return shifted ? 'M' : 'm';
    case 0x33:
        return shifted ? '<' : ',';
    case 0x34:
        return shifted ? '>' : '.';
    case 0x35:
        return shifted ? '?' : '/';
    case 0x39:
        return ' ';
    case 0x47:
        return '7';
    case 0x48:
        return '8';
    case 0x49:
        return '9';
    case 0x4A:
        return '-';
    case 0x4B:
        return '4';
    case 0x4C:
        return '5';
    case 0x4D:
        return '6';
    case 0x4E:
        return '+';
    case 0x4F:
        return '1';
    case 0x50:
        return '2';
    case 0x51:
        return '3';
    case 0x52:
        return '0';
    case 0x53:
        return '.';
    default:
        return 0;
    }
}

char g_buffer[BUFFER_SIZE];
volatile u16 g_head = 0;
volatile u16 g_tail = 0;

bool g_left_shift = false;
bool g_right_shift = false;
bool g_caps_lock = false;
bool g_extended = false;
u8 g_skip_scancodes = 0;

bool push(char value)
{
    const u16 next = static_cast<u16>((g_head + 1) % BUFFER_SIZE);
    if (next == g_tail) {
        return false;
    }
    g_buffer[g_head] = value;
    g_head = next;
    return true;
}

bool pop(char& value)
{
    if (g_tail == g_head) {
        return false;
    }
    value = g_buffer[g_tail];
    g_tail = static_cast<u16>((g_tail + 1) % BUFFER_SIZE);
    return true;
}

bool is_letter(char value)
{
    return (value >= 'a' && value <= 'z') || (value >= 'A' && value <= 'Z');
}

} // namespace

void initialize()
{
    g_head = 0;
    g_tail = 0;
    g_left_shift = false;
    g_right_shift = false;
    g_caps_lock = false;
    g_extended = false;
    g_skip_scancodes = 0;

    // Drain anything left by firmware.
    for (u32 index = 0; index < 32; ++index) {
        if ((io_inb(STATUS_PORT) & 0x01) == 0) {
            break;
        }
        (void)io_inb(DATA_PORT);
    }
}

void handle_interrupt()
{
    const u8 scancode = io_inb(DATA_PORT);

    if (g_skip_scancodes != 0) {
        --g_skip_scancodes;
        return;
    }
    if (scancode == 0xE1) {
        g_skip_scancodes = 2;
        return;
    }
    if (scancode == 0xE0) {
        g_extended = true;
        return;
    }

    if ((scancode & 0x80) != 0) {
        const u8 released = static_cast<u8>(scancode & 0x7F);
        if (released == 0x2A) {
            g_left_shift = false;
        } else if (released == 0x36) {
            g_right_shift = false;
        }
        g_extended = false;
        return;
    }

    if (g_extended) {
        // Arrow keys, keypad Enter, and other extended keys are not part of
        // the first-stage shell input contract.
        g_extended = false;
        return;
    }

    switch (scancode) {
    case 0x2A:
        g_left_shift = true;
        return;
    case 0x36:
        g_right_shift = true;
        return;
    case 0x3A:
        g_caps_lock = !g_caps_lock;
        return;
    default:
        break;
    }

    const bool shifted = g_left_shift || g_right_shift;
    char value = character_for(scancode, shifted);
    if (is_letter(value)) {
        const char lower =
            static_cast<char>(value >= 'a' ? value : value - 'A' + 'a');
        value = (shifted != g_caps_lock)
                    ? static_cast<char>(lower - 'a' + 'A')
                    : lower;
    }

    if (value != 0) {
        (void)push(value);
    }
}

bool poll(char& value)
{
    const u64 flags = cpu_save_flags();
    cpu_cli();
    const bool available = pop(value);
    cpu_restore_flags(flags);
    return available;
}

bool shift_down()
{
    return g_left_shift || g_right_shift;
}

bool caps_lock()
{
    return g_caps_lock;
}

} // namespace keyboard
} // namespace cu
