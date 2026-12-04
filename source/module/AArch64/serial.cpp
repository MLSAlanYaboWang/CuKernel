#include "serial.hpp"
#include "types.hpp"

namespace cu {
namespace serial {

namespace {

// QEMU virt maps the PL011 at 0x09000000.
constexpr uptr UART_BASE = 0x09000000;
constexpr u32 DATA = 0x000;
constexpr u32 FLAG = 0x018;
constexpr u32 INTEGER_BAUD = 0x024;
constexpr u32 FRACTIONAL_BAUD = 0x028;
constexpr u32 LINE_CONTROL = 0x02C;
constexpr u32 CONTROL = 0x030;
constexpr u32 INTERRUPT_CLEAR = 0x044;

constexpr u32 FLAG_TX_FULL = 1U << 5;
constexpr u32 FLAG_RX_EMPTY = 1U << 4;
constexpr u32 CONTROL_ENABLE = 1U << 0;
constexpr u32 CONTROL_TX_ENABLE = 1U << 8;
constexpr u32 CONTROL_RX_ENABLE = 1U << 9;

bool g_ready = false;

u32 read_register(u32 offset)
{
    return *reinterpret_cast<volatile u32*>(UART_BASE + offset);
}

void write_register(u32 offset, u32 value)
{
    *reinterpret_cast<volatile u32*>(UART_BASE + offset) = value;
}

} // namespace

void initialize()
{
    write_register(CONTROL, 0);
    write_register(INTERRUPT_CLEAR, 0x7FF);
    // 115200 baud from a 24 MHz reference clock.
    write_register(INTEGER_BAUD, 13);
    write_register(FRACTIONAL_BAUD, 1);
    write_register(LINE_CONTROL, 0x70); // 8 data bits, FIFOs enabled.
    write_register(CONTROL, CONTROL_ENABLE | CONTROL_TX_ENABLE |
                               CONTROL_RX_ENABLE);
    asm volatile("dsb sy" ::: "memory");
    g_ready = true;
}

bool is_ready()
{
    return g_ready;
}

void put(char value)
{
    if (!g_ready) {
        return;
    }

    for (u32 attempt = 0; attempt < 100000; ++attempt) {
        if ((read_register(FLAG) & FLAG_TX_FULL) == 0) {
            write_register(DATA, static_cast<u32>(static_cast<u8>(value)));
            return;
        }
    }
}

void write(const char* text)
{
    if (text == nullptr) {
        return;
    }
    for (usize index = 0; text[index] != '\0'; ++index) {
        put(text[index]);
    }
}

bool poll(char& value)
{
    if (!g_ready || (read_register(FLAG) & FLAG_RX_EMPTY) != 0) {
        return false;
    }
    value = static_cast<char>(read_register(DATA) & 0xFF);
    return true;
}

} // namespace serial
} // namespace cu
