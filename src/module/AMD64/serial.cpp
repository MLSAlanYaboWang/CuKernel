#include "AMD64/io.hpp"
#include "AMD64/serial.hpp"

namespace cu {
namespace serial {

namespace {

constexpr u16 COM1 = 0x3F8;
constexpr u16 DATA = COM1 + 0;
constexpr u16 INTERRUPT_ENABLE = COM1 + 1;
constexpr u16 FIFO_CONTROL = COM1 + 2;
constexpr u16 LINE_CONTROL = COM1 + 3;
constexpr u16 MODEM_CONTROL = COM1 + 4;
constexpr u16 LINE_STATUS = COM1 + 5;

bool g_ready = false;

} // namespace

void initialize()
{
    io_outb(INTERRUPT_ENABLE, 0x00); // Polled operation.
    io_outb(LINE_CONTROL, 0x80);     // Enable divisor latch.
    io_outb(DATA, 0x01);             // 115200 baud.
    io_outb(INTERRUPT_ENABLE, 0x00);
    io_outb(LINE_CONTROL, 0x03);     // 8 data bits, no parity, one stop bit.
    io_outb(FIFO_CONTROL, 0xC7);     // Enable and clear FIFOs.
    io_outb(MODEM_CONTROL, 0x0B);    // DTR, RTS, and OUT2 asserted.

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
        if ((io_inb(LINE_STATUS) & 0x20) != 0) {
            io_outb(DATA, static_cast<u8>(value));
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
    if (!g_ready) {
        return false;
    }
    if ((io_inb(LINE_STATUS) & 0x01) == 0) {
        return false;
    }
    value = static_cast<char>(io_inb(DATA));
    return true;
}

} // namespace serial
} // namespace cu
