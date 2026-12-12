#include "AMD64/cpu.hpp"
#include "AMD64/hid.hpp"
#include "AMD64/lib.hpp"
#include "AMD64/memory.hpp"
#include "AMD64/types.hpp"
#include "AMD64/xhci.hpp"
#include "timer.hpp"
#include "AMD64/io.hpp"
#include "AMD64/serial.hpp"
#include "AMD64/usb.hpp"

namespace cu {
namespace usb {

namespace {

constexpr u16 PCI_ADDRESS = 0xCF8;
constexpr u16 PCI_DATA = 0xCFC;

constexpr u16 UHCI_COMMAND = 0x00;
constexpr u16 UHCI_STATUS = 0x02;
constexpr u16 UHCI_INTERRUPT = 0x04;
constexpr u16 UHCI_FRAME_NUMBER = 0x06;
constexpr u16 UHCI_FRAME_LIST = 0x08;
constexpr u16 UHCI_SOF_MODIFY = 0x0C;
constexpr u16 UHCI_PORT1 = 0x10;
constexpr u16 UHCI_PORT2 = 0x12;

constexpr u16 UHCI_CMD_RUN = 0x0001;
constexpr u16 UHCI_CMD_RESET = 0x0002;
constexpr u16 UHCI_CMD_CONFIGURE = 0x0040;
constexpr u16 UHCI_CMD_MAX_PACKET = 0x0080;
constexpr u16 UHCI_STATUS_HALTED = 0x0010;

constexpr u16 PORT_CONNECTED = 0x0001;
constexpr u16 PORT_CONNECT_CHANGE = 0x0002;
constexpr u16 PORT_ENABLED = 0x0004;
constexpr u16 PORT_ENABLE_CHANGE = 0x0008;
constexpr u16 PORT_RESET = 0x0200;
constexpr u16 PORT_LINE_D_MINUS = 0x0040;
constexpr u16 PORT_LINE_D_PLUS = 0x0080;

constexpr u32 TD_ACTIVE = 0x00800000U;
constexpr u32 TD_SHORT_PACKET = 0x20000000U;
constexpr u32 TD_LOW_SPEED = 0x04000000U;
constexpr u32 TD_ERROR_MASK = 0x00760000U;
constexpr u32 TD_ACTUAL_MASK = 0x000007FFU;

constexpr u8 PID_SETUP = 0x2D;
constexpr u8 PID_IN = 0x69;
constexpr u8 PID_OUT = 0xE1;

constexpr u32 FRAME_LIST_ENTRIES = 1024;

// Offsets inside the schedule page. Everything is 16-byte aligned.
constexpr u32 CONTROL_QH = 0x000;
constexpr u32 INTERRUPT_QH = 0x010;
constexpr u32 SETUP_PACKET = 0x020;
constexpr u32 CONFIG_BUFFER = 0x030;
constexpr usize CONFIG_CAPACITY = 256;
constexpr u32 REPORT_BUFFER = 0x140;
constexpr usize REPORT_CAPACITY = 16;
constexpr u32 SCRATCH_BUFFER = 0x150;
constexpr u32 REPORT_DESC_BUFFER = 0x800;
constexpr u32 MOUSE_TD = 0x180;
constexpr u32 TD_POOL = 0x200;
constexpr u32 TD_POOL_COUNT = 48;
constexpr u32 TD_SIZE = 32;

u16 g_io_base = 0;
u64 g_frame_list_phys = 0;
u64 g_schedule_phys = 0;

bool g_mouse = false;
bool g_low_speed = false;
u8 g_address = 0;
u8 g_endpoint = 0;
u8 g_max_packet = 8;
u8 g_toggle = 0;

u32 pci_read32(u8 bus, u8 device, u8 function, u8 offset)
{
    io_outl(PCI_ADDRESS, 0x80000000U | (static_cast<u32>(bus) << 16) |
                              (static_cast<u32>(device) << 11) |
                              (static_cast<u32>(function) << 8) |
                              (offset & 0xFC));
    return io_inl(PCI_DATA);
}

void pci_write32(u8 bus, u8 device, u8 function, u8 offset, u32 value)
{
    io_outl(PCI_ADDRESS, 0x80000000U | (static_cast<u32>(bus) << 16) |
                              (static_cast<u32>(device) << 11) |
                              (static_cast<u32>(function) << 8) |
                              (offset & 0xFC));
    io_outl(PCI_DATA, value);
}

void pci_write16(u8 bus, u8 device, u8 function, u8 offset, u16 value)
{
    io_outl(PCI_ADDRESS, 0x80000000U | (static_cast<u32>(bus) << 16) |
                              (static_cast<u32>(device) << 11) |
                              (static_cast<u32>(function) << 8) |
                              (offset & 0xFC));
    io_outw(PCI_DATA + static_cast<u16>(offset & 0x02), value);
}

u16 reg_read16(u16 offset)
{
    return io_inw(static_cast<u16>(g_io_base + offset));
}

void reg_write16(u16 offset, u16 value)
{
    io_outw(static_cast<u16>(g_io_base + offset), value);
}

void reg_write32(u16 offset, u32 value)
{
    io_outl(static_cast<u16>(g_io_base + offset), value);
}

void delay_ms(u32 milliseconds)
{
    const u64 frequency = timer::frequency();
    u64 wait = (static_cast<u64>(milliseconds) * frequency + 999) / 1000;
    if (wait == 0) {
        wait = 1;
    }
    const u64 start = timer::ticks();
    u64 guard = 0;
    while (timer::ticks() - start < wait) {
        cpu_pause();
        if ((++guard & 0xFFFFU) == 0) {
            io_wait();
        }
        if (guard > 200000000ULL) {
            break;
        }
    }
}

volatile u8* schedule()
{
    return reinterpret_cast<volatile u8*>(
        static_cast<uptr>(g_schedule_phys));
}

volatile u32* frame_list()
{
    return reinterpret_cast<volatile u32*>(
        static_cast<uptr>(g_frame_list_phys));
}

u32 physical(volatile void* pointer)
{
    return static_cast<u32>(reinterpret_cast<uptr>(pointer));
}

volatile u32* td_at(u32 index)
{
    return reinterpret_cast<volatile u32*>(
        reinterpret_cast<uptr>(schedule()) + TD_POOL + index * TD_SIZE);
}

volatile u32* mouse_td()
{
    return reinterpret_cast<volatile u32*>(
        reinterpret_cast<uptr>(schedule()) + MOUSE_TD);
}

void write_td(u32 index, u32 next, u32 status, u32 token, u32 buffer)
{
    volatile u32* td = td_at(index);
    td[0] = next;
    td[1] = status;
    td[2] = token;
    td[3] = buffer;
    td[4] = 0;
    td[5] = 0;
    td[6] = 0;
    td[7] = 0;
}

void build_schedule(u32 control_qh_physical, u32 interrupt_qh_physical)
{
    volatile u32* frames = frame_list();
    for (u32 index = 0; index < FRAME_LIST_ENTRIES; ++index) {
        // Alternate the two queues so neither depends on Vf semantics and
        // the interrupt endpoint is polled at 500 Hz.
        const u32 head = (index & 1U) == 0 ? control_qh_physical
                                           : interrupt_qh_physical;
        frames[index] = head | 0x02;
    }
    volatile u32* control = reinterpret_cast<volatile u32*>(
        reinterpret_cast<uptr>(schedule()) + CONTROL_QH);
    control[0] = 0x01;
    control[1] = 0x01;
    control[2] = 0;
    control[3] = 0;

    volatile u32* interrupt = reinterpret_cast<volatile u32*>(
        reinterpret_cast<uptr>(schedule()) + INTERRUPT_QH);
    interrupt[0] = 0x01;
    interrupt[1] = 0x01;
    interrupt[2] = 0;
    interrupt[3] = 0;
}

void set_control_head(u32 td_physical)
{
    volatile u32* control = reinterpret_cast<volatile u32*>(
        reinterpret_cast<uptr>(schedule()) + CONTROL_QH);
    control[1] = td_physical;
}

void set_interrupt_head(u32 td_physical)
{
    volatile u32* interrupt = reinterpret_cast<volatile u32*>(
        reinterpret_cast<uptr>(schedule()) + INTERRUPT_QH);
    interrupt[1] = td_physical;
}

bool wait_for_td(volatile u32* td)
{
    const u64 start = timer::ticks();
    const u64 limit = timer::frequency() * 2; // two seconds
    u64 guard = 0;
    while ((td[1] & TD_ACTIVE) != 0) {
        if (timer::ticks() - start >= limit) {
            return false;
        }
        cpu_pause();
        if ((++guard & 0x3FFU) == 0) {
            io_wait();
        }
        if (guard > 500000000ULL) {
            return false;
        }
    }
    return (td[1] & TD_ERROR_MASK) == 0;
}

u32 make_token(u8 pid, u8 address, u8 endpoint, bool toggle, u16 length)
{
    // The 11-bit maximum-length field is 1-based: n - 1. A zero-length
    // packet is encoded as 0x7FF.
    const u32 encoded =
        (static_cast<u32>(length) - 1U) & 0x07FFU;
    return static_cast<u32>(pid) | (static_cast<u32>(address) << 8) |
           (static_cast<u32>(endpoint) << 15) |
           (toggle ? (1U << 19) : 0U) | (encoded << 21);
}

u32 td_flags()
{
    return TD_ACTIVE | (g_low_speed ? TD_LOW_SPEED : 0);
}

bool control_transfer(u8 address, u8 max_packet, const u8* setup,
                      u8* data, u16 length)
{
    if (setup == nullptr || max_packet == 0) {
        return false;
    }
    const bool device_to_host = (setup[0] & 0x80) != 0;
    const u32 chunks = length == 0
                           ? 0
                           : (static_cast<u32>(length) + max_packet - 1) /
                                 max_packet;
    if (chunks + 2 > TD_POOL_COUNT) {
        return false;
    }

    set_control_head(0x01);
    memset(reinterpret_cast<void*>(
               reinterpret_cast<uptr>(schedule()) + TD_POOL),
           0, TD_POOL_COUNT * TD_SIZE);

    volatile u8* setup_buffer =
        schedule() + SETUP_PACKET;
    for (u32 index = 0; index < 8; ++index) {
        setup_buffer[index] = setup[index];
    }

    const u32 setup_physical = physical(setup_buffer);
    u32 index = 0;
    // SETUP stage: DATA0, eight bytes.
    write_td(index, 0, td_flags(), make_token(PID_SETUP, address, 0, false, 8),
             setup_physical);

    if (chunks != 0) {
        const u32 data_physical = physical(data);
        for (u32 chunk = 0; chunk < chunks; ++chunk) {
            const u32 offset = chunk * max_packet;
            u32 count = static_cast<u32>(length) - offset;
            if (count > max_packet) {
                count = max_packet;
            }
            const bool toggle = (chunk & 1U) == 0;
            const u8 pid = device_to_host ? PID_IN : PID_OUT;
            u32 status = td_flags();
            if (device_to_host) {
                status |= TD_SHORT_PACKET;
            }
            write_td(1 + chunk, 0, status,
                     make_token(pid, address, 0, toggle,
                                static_cast<u16>(count)),
                     data_physical + offset);
        }
        index = 1 + chunks;
    } else {
        index = 1;
    }

    // STATUS stage uses the opposite direction and DATA1.
    const u8 status_pid = device_to_host ? PID_OUT : PID_IN;
    write_td(index, 0x01, td_flags(),
             make_token(status_pid, address, 0, true, 0),
             physical(schedule() + SCRATCH_BUFFER));
    const u32 last = chunks + 1;
    for (u32 link = 0; link < last; ++link) {
        td_at(link)[0] = physical(td_at(link + 1));
    }

    volatile u32* last_td = td_at(last);
    set_control_head(physical(td_at(0)));
    if (!wait_for_td(last_td)) {
        set_control_head(0x01);
        return false;
    }

    for (u32 check = 0; check <= last; ++check) {
        if ((td_at(check)[1] & TD_ERROR_MASK) != 0) {
            set_control_head(0x01);
            return false;
        }
    }
    set_control_head(0x01);
    return true;
}

u16 read_u16(const u8* buffer)
{
    return static_cast<u16>(buffer[0]) |
           static_cast<u16>(static_cast<u16>(buffer[1]) << 8);
}

// Set to true to mirror PCI/enumeration/report-descriptor details to COM1.
constexpr bool USB_TRACE = false;
constexpr bool USB_REPORT_TRACE = false;
u32 g_report_trace_count;
u32 g_poll_trace_count;

void trace(const char* text)
{
    if (USB_TRACE) {
        serial::write(text);
    }
}

void serial_hex(u8 value)
{
    const char* digits = "0123456789abcdef";
    char text[3];
    text[0] = digits[(value >> 4) & 0x0F];
    text[1] = digits[value & 0x0F];
    text[2] = '\0';
    serial::write(text);
}

void log_config(const u8* buffer, u16 total)
{
    trace("usb: cfg");
    for (u16 offset = 0; offset + 2 <= total;) {
        const u8 length = buffer[offset];
        const u8 type = buffer[offset + 1];
        if (length < 2 || offset + length > total) {
            break;
        }
        serial::write(" ");
        serial_hex(length);
        serial_hex(type);
        if (type == 4 && length >= 9) {
            serial::write("/if");
            serial_hex(buffer[offset + 5]);
            serial_hex(buffer[offset + 6]);
            serial_hex(buffer[offset + 7]);
        } else if (type == 5 && length >= 7) {
            serial::write("/ep");
            serial_hex(buffer[offset + 2]);
            serial_hex(buffer[offset + 3]);
            serial_hex(buffer[offset + 4]);
            serial_hex(buffer[offset + 5]);
        } else if (type == 0x21 && length >= 9) {
            serial::write("/hid");
            serial_hex(buffer[offset + 5]);
            serial_hex(buffer[offset + 6]);
            serial_hex(buffer[offset + 7]);
            serial_hex(buffer[offset + 8]);
        }
        offset = static_cast<u16>(offset + length);
    }
    serial::write("\n");
}

void make_setup(u8* setup, u8 request_type, u8 request, u16 value, u16 index,
                u16 length)
{
    setup[0] = request_type;
    setup[1] = request;
    setup[2] = static_cast<u8>(value & 0xFF);
    setup[3] = static_cast<u8>(value >> 8);
    setup[4] = static_cast<u8>(index & 0xFF);
    setup[5] = static_cast<u8>(index >> 8);
    setup[6] = static_cast<u8>(length & 0xFF);
    setup[7] = static_cast<u8>(length >> 8);
}

u8* config_buffer()
{
    return reinterpret_cast<u8*>(
        reinterpret_cast<uptr>(schedule()) + CONFIG_BUFFER);
}

u8* report_desc_buffer()
{
    return reinterpret_cast<u8*>(
        reinterpret_cast<uptr>(schedule()) + REPORT_DESC_BUFFER);
}

bool set_address(u8 address)
{
    u8 setup[8];
    make_setup(setup, 0x00, 0x05, address, 0, 0);
    return control_transfer(0, 8, setup, nullptr, 0);
}

bool set_configuration(u8 address, u8 max_packet, u8 value)
{
    u8 setup[8];
    make_setup(setup, 0x00, 0x09, value, 0, 0);
    return control_transfer(address, max_packet, setup, nullptr, 0);
}

bool hid_set_protocol(u8 address, u8 max_packet, u8 interface)
{
    u8 setup[8];
    make_setup(setup, 0x21, 0x0B, 0, interface, 0);
    return control_transfer(address, max_packet, setup, nullptr, 0);
}

bool hid_set_idle(u8 address, u8 max_packet, u8 interface)
{
    u8 setup[8];
    make_setup(setup, 0x21, 0x0A, 0, interface, 0);
    return control_transfer(address, max_packet, setup, nullptr, 0);
}

bool get_descriptor(u8 address, u8 max_packet, u8 type, u8 index,
                    u16 length, u8* destination)
{
    u8 setup[8];
    make_setup(setup, 0x80, 0x06,
               static_cast<u16>(type) << 8 | index, 0, length);
    return control_transfer(address, max_packet, setup, destination, length);
}

bool get_report_descriptor(u8 address, u8 max_packet, u8 interface,
                           u16 length, u8* destination)
{
    u8 setup[8];
    make_setup(setup, 0x81, 0x06, 0x2200, interface, length);
    return control_transfer(address, max_packet, setup, destination, length);
}

using MouseLayout = hid::MouseLayout;
using hid::extract_bits;
using hid::make_boot_layout;
using hid::normalize_axis;
using hid::parse_mouse_report;
using hid::sign_extend;

MouseLayout g_layout;

bool arm_mouse_endpoint()
{
    u16 length = g_max_packet;
    if (g_layout.valid && g_layout.report_bytes != 0) {
        length = g_layout.report_bytes;
    }
    if (length < 3) {
        length = 3;
    }
    if (length > REPORT_CAPACITY) {
        length = REPORT_CAPACITY;
    }
    volatile u32* td = mouse_td();
    td[0] = 0x01;
    td[1] = td_flags() | TD_SHORT_PACKET;
    td[2] = make_token(PID_IN, g_address, g_endpoint, g_toggle != 0, length);
    td[3] = physical(schedule() + REPORT_BUFFER);
    td[4] = 0;
    td[5] = 0;
    td[6] = 0;
    td[7] = 0;
    set_interrupt_head(physical(td));
    return true;
}

bool enumerate(u8 address, u8& endpoint, u8& endpoint_packet)
{
    u8* buffer = config_buffer();

    if (!get_descriptor(0, 8, 1, 0, 8, buffer)) {
        trace("usb: enum dev desc(8) failed\n");
        return false;
    }
    if (buffer[0] < 8 || buffer[1] != 1) {
        trace("usb: enum bad dev desc(8)\n");
        return false;
    }
    u8 max_packet = buffer[7];
    if (max_packet != 8 && max_packet != 16 && max_packet != 32 &&
        max_packet != 64) {
        max_packet = 8;
    }

    if (!set_address(address)) {
        trace("usb: enum set_address failed\n");
        return false;
    }
    delay_ms(5);

    if (!get_descriptor(address, max_packet, 1, 0, 18, buffer)) {
        trace("usb: enum dev desc(18) failed\n");
        return false;
    }
    if (buffer[0] < 18 || buffer[1] != 1) {
        trace("usb: enum bad dev desc(18)\n");
        return false;
    }

    if (!get_descriptor(address, max_packet, 2, 0, 9, buffer)) {
        trace("usb: enum config desc(9) failed\n");
        return false;
    }
    if (buffer[0] < 9 || buffer[1] != 2) {
        trace("usb: enum bad config desc(9)\n");
        return false;
    }
    u16 total = read_u16(buffer + 2);
    if (total < 9) {
        trace("usb: enum config total too small\n");
        return false;
    }
    if (total > CONFIG_CAPACITY) {
        total = CONFIG_CAPACITY;
    }
    if (!get_descriptor(address, max_packet, 2, 0, total, buffer)) {
        trace("usb: enum config desc(total) failed\n");
        return false;
    }
    if (USB_TRACE) {
        log_config(buffer, total);
    }

    struct Candidate {
        u8 interface_number;
        u8 protocol;
        u8 endpoint;
        u8 packet;
        u16 report_length;
        bool has_endpoint;
    };
    constexpr u32 MAX_CANDIDATES = 4;
    Candidate candidates[MAX_CANDIDATES] = {};
    u32 candidate_count = 0;
    Candidate* current = nullptr;
    u8 config_value = 0;

    for (u16 offset = 0; offset + 2 <= total;) {
        const u8 length = buffer[offset];
        const u8 type = buffer[offset + 1];
        if (length < 2 || offset + length > total) {
            break;
        }
        if (type == 2 && length >= 9) {
            config_value = buffer[offset + 5];
        } else if (type == 4 && length >= 9) {
            current = nullptr;
            if (buffer[offset + 5] == 3 &&
                candidate_count < MAX_CANDIDATES) {
                Candidate& candidate = candidates[candidate_count++];
                candidate = Candidate{};
                candidate.interface_number = buffer[offset + 2];
                // Protocol 2 is a boot mouse; protocol 0 means the device
                // only declares a report descriptor (VMware's virtual mouse).
                candidate.protocol = buffer[offset + 7];
                candidate.packet = 8;
                current = &candidate;
            }
        } else if (type == 5 && length >= 7 && current != nullptr &&
                   !current->has_endpoint) {
            const u8 endpoint_address = buffer[offset + 2];
            const u8 attributes = buffer[offset + 3];
            if ((endpoint_address & 0x80) != 0 &&
                (attributes & 0x03) == 0x03) {
                u16 packet = read_u16(buffer + offset + 4) & 0x07FF;
                if (packet == 0) {
                    packet = 8;
                }
                if (packet > REPORT_CAPACITY) {
                    packet = REPORT_CAPACITY;
                }
                current->endpoint = endpoint_address & 0x0F;
                current->packet = static_cast<u8>(packet);
                current->has_endpoint = true;
            }
        } else if (type == 0x21 && length >= 9 && current != nullptr) {
            current->report_length = read_u16(buffer + offset + 7);
        }
        offset = static_cast<u16>(offset + length);
    }

    if (candidate_count == 0 || config_value == 0) {
        trace("usb: enum no HID interface\n");
        return false;
    }

    if (!set_configuration(address, max_packet, config_value)) {
        trace("usb: enum set_configuration failed\n");
        return false;
    }

    Candidate* selected = nullptr;
    MouseLayout layout{};
    bool boot_fallback = false;

    // Parse report descriptors first: this covers boot mice in report
    // protocol as well as absolute tablets (VMware's virtual mouse and
    // QEMU's usb-tablet both declare absolute X/Y axes).
    u8* report = report_desc_buffer();
    for (u32 index = 0; index < candidate_count; ++index) {
        Candidate& candidate = candidates[index];
        if (!candidate.has_endpoint) {
            continue;
        }
        u32 length = candidate.report_length;
        if (length == 0 || length > 256) {
            length = 256;
        }
        memset(report, 0, length);
        if (!get_report_descriptor(address, max_packet,
                                   candidate.interface_number,
                                   static_cast<u16>(length), report)) {
            trace("usb: rdesc read failed\n");
            continue;
        }
        MouseLayout parsed{};
        if (parse_mouse_report(report, length, parsed)) {
            layout = parsed;
            selected = &candidate;
            break;
        }
    }
    // If no descriptor parsed, fall back to the boot-protocol layout for a
    // protocol-2 interface (3-byte relative report).
    if (selected == nullptr) {
        for (u32 index = 0; index < candidate_count; ++index) {
            if (candidates[index].has_endpoint &&
                candidates[index].protocol == 2) {
                make_boot_layout(layout);
                selected = &candidates[index];
                boot_fallback = true;
                break;
            }
        }
    }
    if (selected == nullptr) {
        trace("usb: no usable HID mouse\n");
        return false;
    }

    if (boot_fallback) {
        (void)hid_set_protocol(address, max_packet, selected->interface_number);
    }
    (void)hid_set_idle(address, max_packet, selected->interface_number);
    g_layout = layout;
    endpoint = selected->endpoint;
    endpoint_packet = selected->packet;
    if (USB_TRACE) {
        serial::write("usb: HID mouse iface ");
        serial_hex(selected->interface_number);
        serial::write(" proto ");
        serial_hex(selected->protocol);
        serial::write(layout.x_relative ? " relative\n" : " absolute\n");
    }
    return true;
}

bool reset_port(u16 port_offset, bool& low_speed)
{
    u16 status = reg_read16(port_offset);
    if ((status & PORT_CONNECTED) == 0) {
        trace("usb: port has no device\n");
        return false;
    }

    reg_write16(port_offset, PORT_CONNECT_CHANGE | PORT_ENABLE_CHANGE);
    delay_ms(10);
    status = reg_read16(port_offset);
    reg_write16(port_offset, static_cast<u16>(status | PORT_RESET));
    delay_ms(50);
    status = reg_read16(port_offset);
    reg_write16(port_offset, static_cast<u16>(status & ~PORT_RESET));
    delay_ms(20);

    for (u32 attempt = 0; attempt < 50; ++attempt) {
        status = reg_read16(port_offset);
        if ((status & PORT_ENABLED) != 0) {
            break;
        }
        delay_ms(2);
    }
    if ((status & PORT_ENABLED) == 0) {
        reg_write16(port_offset, static_cast<u16>(status | PORT_ENABLED));
        delay_ms(10);
        status = reg_read16(port_offset);
        if ((status & PORT_ENABLED) == 0) {
            return false;
        }
    }

    low_speed = (status & PORT_LINE_D_MINUS) != 0 &&
                (status & PORT_LINE_D_PLUS) == 0;
    return true;
}

void stop_controller()
{
    u16 command = reg_read16(UHCI_COMMAND);
    reg_write16(UHCI_COMMAND, static_cast<u16>(command & ~UHCI_CMD_RUN));
    for (u32 spin = 0; spin < 100000; ++spin) {
        if ((reg_read16(UHCI_STATUS) & UHCI_STATUS_HALTED) != 0) {
            break;
        }
        io_wait();
    }
    reg_write32(UHCI_FRAME_LIST, 0);
}

void release_pages()
{
    if (g_frame_list_phys != 0) {
        memory::release_frame(g_frame_list_phys);
        g_frame_list_phys = 0;
    }
    if (g_schedule_phys != 0) {
        memory::release_frame(g_schedule_phys);
        g_schedule_phys = 0;
    }
}

bool start_controller()
{
    stop_controller();
    reg_write16(UHCI_STATUS, 0xFFFF);
    reg_write16(UHCI_INTERRUPT, 0);
    reg_write16(UHCI_COMMAND, UHCI_CMD_RESET);
    for (u32 spin = 0; spin < 100000; ++spin) {
        if ((reg_read16(UHCI_COMMAND) & UHCI_CMD_RESET) == 0) {
            break;
        }
        io_wait();
    }

    reg_write32(UHCI_FRAME_LIST,
                static_cast<u32>(g_frame_list_phys));
    reg_write16(UHCI_FRAME_NUMBER, 0);
    io_outb(static_cast<u16>(g_io_base + UHCI_SOF_MODIFY), 0x40);
    reg_write16(UHCI_STATUS, 0xFFFF);
    reg_write16(UHCI_COMMAND,
                UHCI_CMD_RUN | UHCI_CMD_CONFIGURE | UHCI_CMD_MAX_PACKET);
    delay_ms(20);
    if ((reg_read16(UHCI_STATUS) & UHCI_STATUS_HALTED) != 0) {
        return false;
    }
    return true;
}

bool find_controller(u16& io_base)
{
    for (u32 bus = 0; bus < 8; ++bus) {
        for (u32 device = 0; device < 32; ++device) {
            for (u32 function = 0; function < 8; ++function) {
                const u8 b = static_cast<u8>(bus);
                const u8 d = static_cast<u8>(device);
                const u8 f = static_cast<u8>(function);
                const u32 vendor = pci_read32(b, d, f, 0x00);
                if ((vendor & 0xFFFF) == 0xFFFF) {
                    if (function == 0) {
                        break;
                    }
                    continue;
                }
                const u32 class_code = pci_read32(b, d, f, 0x08);
                if (((class_code >> 24) & 0xFF) != 0x0C ||
                    ((class_code >> 16) & 0xFF) != 0x03 ||
                    ((class_code >> 8) & 0xFF) != 0x00) {
                    continue;
                }
                trace("usb: UHCI class match\n");

                u32 command = pci_read32(b, d, f, 0x04);
                pci_write32(b, d, f, 0x04, command | 0x0005U);
                // Clear the USB legacy SMI/trap bits before taking over.
                pci_write16(b, d, f, 0xC0, 0xAF00);

                const u32 bar4 = pci_read32(b, d, f, 0x20);
                if ((bar4 & 0x01) == 0) {
                    trace("usb: UHCI BAR4 is not an I/O BAR\n");
                    continue;
                }
                io_base = static_cast<u16>(bar4 & ~0x1FU);
                if (io_base == 0) {
                    trace("usb: UHCI BAR4 is zero\n");
                    continue;
                }
                trace("usb: UHCI found\n");
                return true;
            }
        }
    }
    return false;
}

} // namespace

void initialize_uhci()
{
    g_mouse = false;
    g_low_speed = false;
    g_address = 0;
    g_endpoint = 0;
    g_max_packet = 8;
    g_toggle = 0;
    g_layout = MouseLayout{};

    if (!find_controller(g_io_base)) {
        trace("usb: no UHCI controller\n");
        return;
    }

    g_frame_list_phys = memory::allocate_frame();
    g_schedule_phys = memory::allocate_frame();
    if (g_frame_list_phys == 0 || g_schedule_phys == 0) {
        trace("usb: UHCI frame allocation failed\n");
        release_pages();
        return;
    }
    memset(reinterpret_cast<void*>(
               static_cast<uptr>(g_frame_list_phys)),
           0, 4096);
    memset(reinterpret_cast<void*>(
               static_cast<uptr>(g_schedule_phys)),
           0, 4096);

    const u32 control_qh =
        static_cast<u32>(g_schedule_phys + CONTROL_QH);
    const u32 interrupt_qh =
        static_cast<u32>(g_schedule_phys + INTERRUPT_QH);
    build_schedule(control_qh, interrupt_qh);

    if (!start_controller()) {
        trace("usb: UHCI start failed\n");
        stop_controller();
        release_pages();
        return;
    }
    trace("usb: UHCI started\n");

    const u16 ports[2] = {UHCI_PORT1, UHCI_PORT2};
    for (u32 index = 0; index < 2; ++index) {
        bool low_speed = false;
        if (!reset_port(ports[index], low_speed)) {
            trace(index == 0 ? "usb: port1 reset failed\n"
                             : "usb: port2 reset failed\n");
            continue;
        }
        trace(index == 0 ? "usb: port1 reset ok\n"
                         : "usb: port2 reset ok\n");
        g_low_speed = low_speed;
        delay_ms(100);
        const u8 address = static_cast<u8>(index + 1);
        u8 endpoint = 0;
        u8 endpoint_packet = 8;
        if (!enumerate(address, endpoint, endpoint_packet)) {
            trace(index == 0 ? "usb: port1 enumerate failed\n"
                             : "usb: port2 enumerate failed\n");
            continue;
        }
        trace("usb: HID mouse enumerated\n");
        g_address = address;
        g_endpoint = endpoint;
        g_max_packet = endpoint_packet;
        g_toggle = 0;
        arm_mouse_endpoint();
        g_mouse = true;
        return;
    }

    stop_controller();
    release_pages();
}

void initialize()
{
    initialize_uhci();
    if (!g_mouse) {
        xhci::initialize();
    }
}

bool mouse_available()
{
    return g_mouse || xhci::mouse_available();
}

bool poll_mouse(MouseReport& report)
{
    if (!g_mouse) {
        return xhci::poll_mouse(report);
    }

    volatile u32* td = mouse_td();
    const u32 status = td[1];
    if ((status & TD_ACTIVE) != 0) {
        if (USB_REPORT_TRACE && (++g_poll_trace_count & 0x3FFF) == 0) {
            serial::write("usb: rpt waiting\n");
        }
        return false;
    }
    if ((status & TD_ERROR_MASK) != 0) {
        // Re-arm after a transient error; a stalled endpoint will keep
        // failing and simply leave the USB pointer idle.
        if (USB_REPORT_TRACE && g_report_trace_count < 100) {
            ++g_report_trace_count;
            serial::write("usb: rpt error st=");
            serial_hex(static_cast<u8>(status >> 24));
            serial_hex(static_cast<u8>(status >> 16));
            serial_hex(static_cast<u8>(status >> 8));
            serial_hex(static_cast<u8>(status));
            serial::write("\n");
        }
        g_toggle = 0;
        arm_mouse_endpoint();
        return false;
    }

    const u32 actual = (status + 1) & TD_ACTUAL_MASK;
    if (USB_REPORT_TRACE && g_report_trace_count < 100) {
        ++g_report_trace_count;
        serial::write("usb: rpt st=");
        serial_hex(static_cast<u8>(status >> 24));
        serial_hex(static_cast<u8>(status >> 16));
        serial_hex(static_cast<u8>(status >> 8));
        serial_hex(static_cast<u8>(status));
        serial::write(" a=");
        serial_hex(static_cast<u8>(actual >> 4));
        serial_hex(static_cast<u8>(actual));
        serial::write(" [");
        const u8* raw = const_cast<const u8*>(
            static_cast<const volatile u8*>(schedule() + REPORT_BUFFER));
        for (u32 index = 0; index < 8; ++index) {
            serial_hex(raw[index]);
            serial::write(" ");
        }
        serial::write("]\n");
    }
    bool have_report = false;
    if (g_layout.valid) {
        const u32 required_bytes = hid::required_bytes(g_layout);
        if (actual >= required_bytes) {
            const u8* data = const_cast<const u8*>(
                static_cast<const volatile u8*>(schedule() + REPORT_BUFFER));
            bool usable = true;
            if (g_layout.uses_report_id &&
                data[0] != g_layout.report_id) {
                usable = false;
            }
            if (usable) {
                const u32 buttons = g_layout.button_count != 0
                    ? extract_bits(data, g_layout.button_bit_offset,
                                   g_layout.button_count)
                    : 0;
                report.left = (buttons & 0x01) != 0;
                report.right = (buttons & 0x02) != 0;
                report.middle = (buttons & 0x04) != 0;

                const u32 raw_x = extract_bits(data, g_layout.x_bit_offset,
                                               g_layout.x_bits);
                const u32 raw_y = extract_bits(data, g_layout.y_bit_offset,
                                               g_layout.y_bits);
                const i32 x_value = g_layout.x_signed
                    ? sign_extend(raw_x, g_layout.x_bits)
                    : static_cast<i32>(raw_x);
                const i32 y_value = g_layout.y_signed
                    ? sign_extend(raw_y, g_layout.y_bits)
                    : static_cast<i32>(raw_y);
                if (g_layout.x_relative) {
                    report.dx = x_value;
                } else {
                    report.absolute = true;
                    report.x = normalize_axis(x_value, g_layout.x_min,
                                              g_layout.x_max);
                }
                if (g_layout.y_relative) {
                    report.dy = y_value;
                } else {
                    report.absolute = true;
                    report.y = normalize_axis(y_value, g_layout.y_min,
                                              g_layout.y_max);
                }
                have_report = true;
            }
        }
    } else if (actual >= 3) {
        const u8* data = const_cast<const u8*>(
            static_cast<const volatile u8*>(schedule() + REPORT_BUFFER));
        const u8 buttons = data[0];
        report.dx = static_cast<i32>(data[1]);
        report.dy = static_cast<i32>(data[2]);
        if (report.dx >= 0x80) {
            report.dx -= 0x100;
        }
        if (report.dy >= 0x80) {
            report.dy -= 0x100;
        }
        report.left = (buttons & 0x01) != 0;
        report.right = (buttons & 0x02) != 0;
        report.middle = (buttons & 0x04) != 0;
        have_report = true;
    }

    g_toggle ^= 1;
    arm_mouse_endpoint();
    return have_report;
}

} // namespace usb
} // namespace cu
