#include "AMD64/io.hpp"
#include "AMD64/mouse.hpp"
#include "AMD64/types.hpp"
#include "AMD64/usb.hpp"

namespace cu {
namespace mouse {

namespace {

constexpr u16 DATA_PORT = 0x60;
constexpr u16 STATUS_PORT = 0x64;
constexpr u16 COMMAND_PORT = 0x64;

constexpr u8 STATUS_OUTPUT_FULL = 0x01;
constexpr u8 STATUS_INPUT_FULL = 0x02;
constexpr u8 STATUS_AUX_DATA = 0x20;

constexpr u32 IO_TIMEOUT = 100000;

volatile i32 g_x = 512;
volatile i32 g_y = 384;
volatile i32 g_width = 1024;
volatile i32 g_height = 768;
volatile bool g_left = false;
volatile bool g_right = false;
volatile bool g_middle = false;
volatile bool g_available = false;

u8 g_packet[3];
u8 g_cycle = 0;

bool wait_input_clear()
{
    for (u32 attempt = 0; attempt < IO_TIMEOUT; ++attempt) {
        if ((io_inb(STATUS_PORT) & STATUS_INPUT_FULL) == 0) {
            return true;
        }
    }
    return false;
}

bool wait_output_full()
{
    for (u32 attempt = 0; attempt < IO_TIMEOUT; ++attempt) {
        if ((io_inb(STATUS_PORT) & STATUS_OUTPUT_FULL) != 0) {
            return true;
        }
    }
    return false;
}

u8 read_data()
{
    return io_inb(DATA_PORT);
}

bool write_command(u8 command)
{
    if (!wait_input_clear()) {
        return false;
    }
    io_outb(COMMAND_PORT, command);
    return true;
}

bool write_aux(u8 value)
{
    if (!write_command(0xD4)) {
        return false;
    }
    if (!wait_input_clear()) {
        return false;
    }
    io_outb(DATA_PORT, value);
    return true;
}

bool aux_command(u8 value)
{
    if (!write_aux(value)) {
        return false;
    }
    if (!wait_output_full()) {
        return false;
    }
    return read_data() == 0xFA;
}

void drain_output()
{
    for (u32 attempt = 0; attempt < 64; ++attempt) {
        if ((io_inb(STATUS_PORT) & STATUS_OUTPUT_FULL) == 0) {
            break;
        }
        (void)io_inb(DATA_PORT);
    }
}

void clamp_position()
{
    if (g_x < 0) {
        g_x = 0;
    }
    if (g_y < 0) {
        g_y = 0;
    }
    if (g_x >= g_width) {
        g_x = g_width > 0 ? g_width - 1 : 0;
    }
    if (g_y >= g_height) {
        g_y = g_height > 0 ? g_height - 1 : 0;
    }
}

} // namespace

void initialize()
{
    g_available = false;
    g_cycle = 0;
    g_left = false;
    g_right = false;
    g_middle = false;

    // Disable both devices while the controller is reconfigured.
    (void)write_command(0xAD);
    (void)write_command(0xA7);
    drain_output();

    if (!write_command(0x20)) {
        return;
    }
    if (!wait_output_full()) {
        return;
    }
    u8 config = read_data();
    config |= 0x03;   // keyboard and auxiliary interrupts
    config &= 0xDF;   // auxiliary clock enabled
    if (!write_command(0x60) || !wait_input_clear()) {
        return;
    }
    io_outb(DATA_PORT, config);

    (void)write_command(0xAE); // enable keyboard
    (void)write_command(0xA8); // enable auxiliary device
    drain_output();

    if (!aux_command(0xF6)) { // set defaults
        return;
    }
    if (!aux_command(0xE8)) { // resolution, followed by a data byte
        return;
    }
    (void)write_aux(0x03);
    if (!wait_output_full() || read_data() != 0xFA) {
        return;
    }
    if (!aux_command(0xF3)) { // sample rate
        return;
    }
    (void)write_aux(0x64);    // 100 packets per second
    if (!wait_output_full() || read_data() != 0xFA) {
        return;
    }
    if (!aux_command(0xF4)) { // enable data reporting
        return;
    }

    clamp_position();
    g_available = true;
}

void handle_interrupt()
{
    const u8 status = io_inb(STATUS_PORT);
    if ((status & (STATUS_OUTPUT_FULL | STATUS_AUX_DATA)) !=
        (STATUS_OUTPUT_FULL | STATUS_AUX_DATA)) {
        return;
    }

    const u8 value = io_inb(DATA_PORT);
    if (g_cycle == 0 && (value & 0x08) == 0) {
        return;
    }
    g_packet[g_cycle++] = value;
    if (g_cycle < 3) {
        return;
    }
    g_cycle = 0;

    const u8 flags = g_packet[0];
    if ((flags & 0xC0) != 0) {
        // X or Y overflow: drop the packet rather than jump.
        return;
    }

    i32 delta_x = static_cast<i32>(g_packet[1]);
    i32 delta_y = static_cast<i32>(g_packet[2]);
    if ((flags & 0x10) != 0) {
        delta_x -= 0x100;
    }
    if ((flags & 0x20) != 0) {
        delta_y -= 0x100;
    }

    g_x += delta_x;
    g_y -= delta_y;
    clamp_position();
    g_left = (flags & 0x01) != 0;
    g_right = (flags & 0x02) != 0;
    g_middle = (flags & 0x04) != 0;
}

bool available()
{
    return g_available || usb::mouse_available();
}

const char* description()
{
    const bool ps2 = g_available;
    const bool usb_mouse = usb::mouse_available();
    if (ps2 && usb_mouse) {
        return "PS/2 + USB HID";
    }
    if (usb_mouse) {
        return "USB HID";
    }
    if (ps2) {
        return "PS/2 IRQ12";
    }
    return "unavailable";
}

State state()
{
    usb::MouseReport report{};
    if (usb::poll_mouse(report)) {
        if (report.absolute) {
            // Report-protocol tablets send absolute positions in 0..32767.
            if (g_width > 1) {
                g_x = static_cast<i32>(
                    static_cast<i64>(report.x) * (g_width - 1) / 32767);
            } else {
                g_x = 0;
            }
            if (g_height > 1) {
                g_y = static_cast<i32>(
                    static_cast<i64>(report.y) * (g_height - 1) / 32767);
            } else {
                g_y = 0;
            }
        } else {
            // USB HID relative reports use screen-style axes: X grows to the
            // right and Y grows downward, so both deltas add directly.  The
            // PS/2 path is up-positive and subtracts Y in handle_interrupt().
            g_x += report.dx;
            g_y += report.dy;
        }
        clamp_position();
        g_left = report.left;
        g_right = report.right;
        g_middle = report.middle;
    }

    State snapshot;
    snapshot.x = g_x;
    snapshot.y = g_y;
    snapshot.left = g_left;
    snapshot.right = g_right;
    snapshot.middle = g_middle;
    return snapshot;
}

void set_bounds(u32 width, u32 height)
{
    g_width = width == 0 ? 1 : static_cast<i32>(width);
    g_height = height == 0 ? 1 : static_cast<i32>(height);
    clamp_position();
}

void warp(i32 x, i32 y)
{
    g_x = x;
    g_y = y;
    clamp_position();
}

} // namespace mouse
} // namespace cu
