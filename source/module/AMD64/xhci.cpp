#include "AMD64/cpu.hpp"
#include "AMD64/hid.hpp"
#include "AMD64/io.hpp"
#include "AMD64/lib.hpp"
#include "AMD64/memory.hpp"
#include "AMD64/types.hpp"
#include "AMD64/vmm.hpp"
#include "AMD64/xhci.hpp"
#include "timer.hpp"

namespace cu {
namespace xhci {

namespace {

constexpr u16 PCI_ADDRESS = 0xCF8;
constexpr u16 PCI_DATA = 0xCFC;

constexpr u32 MAP_SIZE = 0x10000;
constexpr u32 RING_TRBS = 256;
constexpr u32 RING_LINK = RING_TRBS - 1;
constexpr u32 EVENT_TRBS = 256;

constexpr u32 USBCMD_RUN = 1U << 0;
constexpr u32 USBCMD_RESET = 1U << 1;
constexpr u32 USBCMD_INTE = 1U << 2;

constexpr u32 USBSTS_HALTED = 1U << 0;
constexpr u32 USBSTS_CNR = 1U << 11;

constexpr u32 PORT_CCS = 1U << 0;
constexpr u32 PORT_PED = 1U << 1;
constexpr u32 PORT_PR = 1U << 4;
constexpr u32 PORT_PP = 1U << 9;
constexpr u32 PORT_CSC = 1U << 17;
constexpr u32 PORT_PEC = 1U << 18;
constexpr u32 PORT_WRC = 1U << 19;
constexpr u32 PORT_OCC = 1U << 20;
constexpr u32 PORT_PRC = 1U << 21;
constexpr u32 PORT_PLC = 1U << 22;
constexpr u32 PORT_CEC = 1U << 23;
constexpr u32 PORT_CHANGE_BITS =
    PORT_CSC | PORT_PEC | PORT_WRC | PORT_OCC | PORT_PRC | PORT_PLC |
    PORT_CEC;

constexpr u32 TRB_LINK = 6;
constexpr u32 TRB_ENABLE_SLOT = 9;
constexpr u32 TRB_ADDRESS_DEVICE = 11;
constexpr u32 TRB_CONFIGURE_ENDPOINT = 12;
constexpr u32 TRB_EVALUATE_CONTEXT = 13;
constexpr u32 TRB_TRANSFER_EVENT = 32;
constexpr u32 TRB_COMMAND_COMPLETION = 33;

constexpr u32 COMPLETION_SUCCESS = 1;
constexpr u32 COMPLETION_SHORT_PACKET = 13;

u64 g_mmio_phys = 0;
volatile u8* g_mmio = nullptr;
u64 g_op = 0;
u64 g_runtime = 0;
u64 g_doorbell = 0;
u32 g_context_size = 32;
u32 g_max_slots = 0;
u32 g_max_ports = 0;

u64 g_dcbaa_phys = 0;
u64 g_command_ring_phys = 0;
u64 g_event_ring_phys = 0;
u64 g_erst_phys = 0;
u64 g_input_ctx_phys = 0;
u64 g_device_ctx_phys = 0;
u64 g_ep0_ring_phys = 0;
u64 g_interrupt_ring_phys = 0;
u64 g_report_phys = 0;
u64 g_scratch_array_phys = 0;

struct Ring {
    u64 physical;
    u32 index;
    u32 cycle;
};

Ring g_command_ring;
Ring g_ep0_ring;
Ring g_interrupt_ring;

u32 g_event_index = 0;
u32 g_event_cycle = 1;

u8 g_slot = 0;
u8 g_endpoint = 0;
u8 g_endpoint_packet = 8;
bool g_mouse = false;
hid::MouseLayout g_layout;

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

u32 read32(u64 offset)
{
    return *reinterpret_cast<volatile u32*>(
        reinterpret_cast<uptr>(g_mmio) + offset);
}

void write32(u64 offset, u32 value)
{
    *reinterpret_cast<volatile u32*>(
        reinterpret_cast<uptr>(g_mmio) + offset) = value;
}

void write64(u64 offset, u64 value)
{
    write32(offset, static_cast<u32>(value & 0xFFFFFFFFU));
    write32(offset + 4, static_cast<u32>(value >> 32));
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

u64 allocate_frame()
{
    const u64 frame = memory::allocate_frame();
    if (frame != 0) {
        memset(reinterpret_cast<void*>(static_cast<uptr>(frame)), 0, 4096);
    }
    return frame;
}

volatile u32* ring_words(u64 physical)
{
    return reinterpret_cast<volatile u32*>(
        static_cast<uptr>(physical));
}

void ring_write(Ring& ring, u32 d0, u32 d1, u32 d2, u32 d3)
{
    volatile u32* trb = ring_words(ring.physical) + ring.index * 4;
    trb[0] = d0;
    trb[1] = d1;
    trb[2] = d2;
    trb[3] = d3;
    ++ring.index;
}

void ring_link_update(Ring& ring)
{
    volatile u32* trb =
        ring_words(ring.physical) + RING_LINK * 4;
    trb[0] = static_cast<u32>(ring.physical);
    trb[1] = static_cast<u32>(ring.physical >> 32);
    trb[2] = 0;
    trb[3] = (ring.cycle & 1U) | (TRB_LINK << 10) | (1U << 1);
}

void ring_init(Ring& ring, u64 physical)
{
    memset(reinterpret_cast<void*>(static_cast<uptr>(physical)), 0, 4096);
    ring.physical = physical;
    ring.index = 0;
    ring.cycle = 1;
    ring_link_update(ring);
}

void ring_wrap(Ring& ring)
{
    ring.index = 0;
    ring.cycle ^= 1U;
    ring_link_update(ring);
}

bool ring_ensure(Ring& ring, u32 count, bool transfer)
{
    if (count > RING_LINK) {
        return false;
    }
    if (ring.index >= RING_LINK) {
        ring_wrap(ring);
    }
    if (ring.index + count > RING_LINK) {
        if (!transfer) {
            return false;
        }
        // Fill the tail with No-Op transfer TRBs so the host controller
        // never sees a gap before the link TRB.
        while (ring.index < RING_LINK) {
            ring_write(ring, 0, 0, 0,
                       (ring.cycle & 1U) | (8U << 10));
        }
        ring_wrap(ring);
    }
    return true;
}

void doorbell(u32 slot, u32 target)
{
    write32(g_doorbell + slot * 4, target);
}

bool event_next(u32& d0, u32& d1, u32& d2, u32& d3, u32 timeout_ms)
{
    const u64 frequency = timer::frequency();
    u64 wait = timeout_ms == 0
                   ? 0
                   : (static_cast<u64>(timeout_ms) * frequency + 999) / 1000;
    if (timeout_ms != 0 && wait == 0) {
        wait = 1;
    }
    const u64 start = timer::ticks();
    u64 guard = 0;
    for (;;) {
        volatile u32* trb =
            ring_words(g_event_ring_phys) + g_event_index * 4;
        const u32 flags = trb[3];
        if ((flags & 1U) == (g_event_cycle & 1U)) {
            d0 = trb[0];
            d1 = trb[1];
            d2 = trb[2];
            d3 = trb[3];
            ++g_event_index;
            if (g_event_index >= EVENT_TRBS) {
                g_event_index = 0;
                g_event_cycle ^= 1U;
            }
            write64(g_runtime + 0x20 + 0x18,
                    (g_event_ring_phys +
                     static_cast<u64>(g_event_index) * 16) |
                        (1ULL << 3));
            return true;
        }
        if (timer::ticks() - start >= wait) {
            return false;
        }
        cpu_pause();
        if ((++guard & 0xFFFU) == 0) {
            io_wait();
        }
        if (guard > 200000000ULL) {
            return false;
        }
    }
}

bool command_wait(u32& slot_id)
{
    for (;;) {
        u32 d0 = 0;
        u32 d1 = 0;
        u32 d2 = 0;
        u32 d3 = 0;
        if (!event_next(d0, d1, d2, d3, 1000)) {
            return false;
        }
        (void)d0;
        (void)d1;
        const u32 type = (d3 >> 10) & 0x3F;
        if (type == TRB_COMMAND_COMPLETION) {
            const u32 code = (d2 >> 24) & 0xFF;
            slot_id = (d3 >> 24) & 0xFF;
            return code == COMPLETION_SUCCESS;
        }
    }
}

bool command(u32 type, u64 parameter, u32 slot, u32& slot_out)
{
    if (!ring_ensure(g_command_ring, 1, false)) {
        return false;
    }
    ring_write(g_command_ring,
               static_cast<u32>(parameter & 0xFFFFFFFFU),
               static_cast<u32>(parameter >> 32), 0,
               (g_command_ring.cycle & 1U) | (type << 10) |
                   ((slot & 0xFFU) << 24));
    doorbell(0, 0);
    return command_wait(slot_out);
}

volatile u32* context_at(u64 base, u32 offset)
{
    return reinterpret_cast<volatile u32*>(
        static_cast<uptr>(base + offset));
}

void setup_slot_context(u32 entries, u32 speed, u32 port, u32 address)
{
    volatile u32* slot = context_at(g_input_ctx_phys, 32);
    slot[0] = (speed << 20) | ((entries & 0x1FU) << 27);
    slot[1] = (port & 0xFFU) << 16;
    slot[2] = 0;
    slot[3] = (address & 0xFFU);
    for (u32 index = 4; index < g_context_size / 4; ++index) {
        slot[index] = 0;
    }
}

void setup_ep_context(u32 dci, u32 type, u32 packet, u32 interval,
                      u64 ring_physical)
{
    const u32 offset =
        32 + g_context_size + (dci - 1) * g_context_size;
    volatile u32* ep = context_at(g_input_ctx_phys, offset);
    ep[0] = (interval & 0xFFU) << 16;
    ep[1] = (3U << 1) | ((type & 0x7U) << 3) |
            ((packet & 0xFFFFU) << 16);
    ep[2] = static_cast<u32>(ring_physical | 1U);
    ep[3] = static_cast<u32>(ring_physical >> 32);
    ep[4] = packet & 0xFFFFU;
    for (u32 index = 5; index < g_context_size / 4; ++index) {
        ep[index] = 0;
    }
}

void input_context_clear(bool add_slot, bool add_ep0, bool add_interrupt)
{
    memset(reinterpret_cast<void*>(
               static_cast<uptr>(g_input_ctx_phys)),
           0, 4096);
    volatile u32* icc = context_at(g_input_ctx_phys, 0);
    u32 add = 0;
    if (add_slot) {
        add |= 1U << 0;
    }
    if (add_ep0) {
        add |= 1U << 1;
    }
    if (add_interrupt) {
        add |= 1U << 3;
    }
    icc[0] = 0;
    icc[1] = add;
}

u64 input_context_phys()
{
    return g_input_ctx_phys;
}

bool enable_slot(u8& slot)
{
    u32 slot_id = 0;
    if (!command(TRB_ENABLE_SLOT, 0, 0, slot_id)) {
        return false;
    }
    if (slot_id == 0 || slot_id > g_max_slots) {
        return false;
    }
    slot = static_cast<u8>(slot_id);
    return true;
}

bool address_device(u8 slot, u32 speed, u32 port, u32 max_packet)
{
    memset(reinterpret_cast<void*>(
               static_cast<uptr>(g_device_ctx_phys)),
           0, 4096);
    volatile u64* dcbaa = reinterpret_cast<volatile u64*>(
        static_cast<uptr>(g_dcbaa_phys));
    dcbaa[slot] = g_device_ctx_phys;

    input_context_clear(true, true, false);
    setup_slot_context(1, speed, port, slot);
    setup_ep_context(1, 4, max_packet, 0, g_ep0_ring_phys);

    u32 slot_out = 0;
    return command(TRB_ADDRESS_DEVICE, input_context_phys(), slot, slot_out);
}

bool evaluate_context(u8 slot, u32 speed, u32 port, u32 max_packet)
{
    input_context_clear(true, true, false);
    setup_slot_context(1, speed, port, slot);
    setup_ep_context(1, 4, max_packet, 0, g_ep0_ring_phys);
    u32 slot_out = 0;
    return command(TRB_EVALUATE_CONTEXT, input_context_phys(), slot, slot_out);
}

bool configure_interrupt(u8 slot, u32 speed, u32 port, u8 endpoint,
                         u8 packet, u8 interval)
{
    input_context_clear(true, false, true);
    setup_slot_context(3, speed, port, slot);
    const u32 dci = 2U * endpoint + 1U;
    setup_ep_context(dci, 7, packet, interval, g_interrupt_ring_phys);
    u32 slot_out = 0;
    return command(TRB_CONFIGURE_ENDPOINT, input_context_phys(), slot,
                   slot_out);
}

bool transfer_wait(u8 slot, u8 endpoint, u32& length)
{
    for (;;) {
        u32 d0 = 0;
        u32 d1 = 0;
        u32 d2 = 0;
        u32 d3 = 0;
        if (!event_next(d0, d1, d2, d3, 1000)) {
            return false;
        }
        (void)d0;
        (void)d1;
        const u32 type = (d3 >> 10) & 0x3F;
        if (type != TRB_TRANSFER_EVENT) {
            continue;
        }
        const u32 event_slot = (d3 >> 24) & 0xFF;
        const u32 event_ep = (d3 >> 16) & 0x1F;
        if (event_slot != slot || event_ep != endpoint) {
            continue;
        }
        const u32 code = (d2 >> 24) & 0xFF;
        length = d2 & 0xFFFFFF;
        return code == COMPLETION_SUCCESS ||
               code == COMPLETION_SHORT_PACKET;
    }
}

bool control_transfer(u8 slot, u32 max_packet, const u8* setup, u8* data,
                      u16 length)
{
    (void)max_packet;
    const bool in = (setup[0] & 0x80) != 0;
    const u32 count = length == 0 ? 2 : 3;
    if (!ring_ensure(g_ep0_ring, count, true)) {
        return false;
    }
    const u32 start_index = g_ep0_ring.index;
    const u32 start_cycle = g_ep0_ring.cycle;
    const u32 trt = length == 0 ? 0 : (in ? 3U : 2U);
    // Keep the first TRB invisible until the whole TD is in the ring, so the
    // controller cannot execute a partially built control transfer.
    ring_write(g_ep0_ring,
               static_cast<u32>(setup[0]) |
                   (static_cast<u32>(setup[1]) << 8) |
                   (static_cast<u32>(setup[2]) << 16) |
                   (static_cast<u32>(setup[3]) << 24),
               static_cast<u32>(setup[4]) |
                   (static_cast<u32>(setup[5]) << 8) |
                   (static_cast<u32>(setup[6]) << 16) |
                   (static_cast<u32>(setup[7]) << 24),
               8U,
               ((start_cycle ^ 1U) & 1U) | (2U << 10) | (1U << 4) |
                   (1U << 6) | (trt << 16));
    if (length != 0) {
        const u64 buffer = reinterpret_cast<uptr>(data);
        ring_write(g_ep0_ring, static_cast<u32>(buffer),
                   static_cast<u32>(buffer >> 32),
                   static_cast<u32>(length),
                   (start_cycle & 1U) | (3U << 10) | (1U << 4) |
                       (in ? ((1U << 16) | (1U << 2)) : 0));
    }
    ring_write(g_ep0_ring, 0, 0, 0,
               (start_cycle & 1U) | (4U << 10) | (1U << 5) |
                   (in ? 0 : (1U << 16)));
    volatile u32* first = ring_words(g_ep0_ring.physical) +
                          start_index * 4 + 3;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    *first = (*first & ~1U) | (start_cycle & 1U);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    doorbell(slot, 1);
    u32 transferred = 0;
    return transfer_wait(slot, 1, transferred);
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

u16 read_u16(const u8* buffer)
{
    return static_cast<u16>(buffer[0]) |
           static_cast<u16>(static_cast<u16>(buffer[1]) << 8);
}

u8* report_buffer()
{
    return reinterpret_cast<u8*>(static_cast<uptr>(g_report_phys));
}

u8* descriptor_buffer()
{
    // Descriptors are only fetched before the interrupt endpoint is armed,
    // so they can share the report page.
    return reinterpret_cast<u8*>(static_cast<uptr>(g_report_phys));
}

u16 interrupt_length()
{
    u16 length = g_endpoint_packet;
    if (g_layout.valid && g_layout.report_bytes != 0) {
        length = g_layout.report_bytes;
    }
    if (length < 3) {
        length = 3;
    }
    if (length > 64) {
        length = 64;
    }
    return length;
}

bool arm_interrupt()
{
    if (!ring_ensure(g_interrupt_ring, 1, true)) {
        return false;
    }
    const u64 buffer = reinterpret_cast<uptr>(report_buffer());
    ring_write(g_interrupt_ring, static_cast<u32>(buffer),
               static_cast<u32>(buffer >> 32),
               static_cast<u32>(interrupt_length()),
               (g_interrupt_ring.cycle & 1U) | (1U << 10) | (1U << 5));
    const u32 dci = 2U * g_endpoint + 1U;
    doorbell(g_slot, dci);
    return true;
}

bool get_descriptor(u8 slot, u32 max_packet, u8 type, u8 index, u16 length,
                    u8* destination)
{
    u8 setup[8];
    make_setup(setup, 0x80, 0x06,
               static_cast<u16>(type) << 8 | index, 0, length);
    return control_transfer(slot, max_packet, setup, destination, length);
}

bool get_report_descriptor(u8 slot, u32 max_packet, u8 interface,
                           u16 length, u8* destination)
{
    u8 setup[8];
    make_setup(setup, 0x81, 0x06, 0x2200, interface, length);
    return control_transfer(slot, max_packet, setup, destination, length);
}

bool set_configuration(u8 slot, u32 max_packet, u8 value)
{
    u8 setup[8];
    make_setup(setup, 0x00, 0x09, value, 0, 0);
    return control_transfer(slot, max_packet, setup, nullptr, 0);
}

bool hid_set_protocol(u8 slot, u32 max_packet, u8 interface)
{
    u8 setup[8];
    make_setup(setup, 0x21, 0x0B, 0, interface, 0);
    return control_transfer(slot, max_packet, setup, nullptr, 0);
}

bool hid_set_idle(u8 slot, u32 max_packet, u8 interface)
{
    u8 setup[8];
    make_setup(setup, 0x21, 0x0A, 0, interface, 0);
    return control_transfer(slot, max_packet, setup, nullptr, 0);
}

bool enumerate(u8 slot, u32 speed, u32 port, u8& endpoint, u8& packet,
                u8& interval)
{
    u8* buffer = descriptor_buffer();
    u32 max_packet = speed >= 4 ? 512 : (speed == 3 ? 64 : 8);

    if (!get_descriptor(slot, max_packet, 1, 0, 8, buffer)) {
        return false;
    }
    if (buffer[0] < 8 || buffer[1] != 1) {
        return false;
    }
    const u8 device_packet = buffer[7];
    if (device_packet == 8 || device_packet == 16 || device_packet == 32 ||
        device_packet == 64) {
        max_packet = device_packet;
    }
    if (max_packet != (speed >= 4 ? 512 : (speed == 3 ? 64 : 8))) {
        if (!evaluate_context(slot, speed, port, max_packet)) {
        }
    }

    if (!get_descriptor(slot, max_packet, 1, 0, 18, buffer)) {
        return false;
    }
    if (buffer[0] < 18 || buffer[1] != 1) {
        return false;
    }

    if (!get_descriptor(slot, max_packet, 2, 0, 9, buffer)) {
        return false;
    }
    if (buffer[0] < 9 || buffer[1] != 2) {
        return false;
    }
    u16 total = read_u16(buffer + 2);
    if (total < 9) {
        return false;
    }
    if (total > 256) {
        total = 256;
    }
    if (!get_descriptor(slot, max_packet, 2, 0, total, buffer)) {
        return false;
    }

    constexpr u16 CONFIG_CAPACITY = 256;
    struct Candidate {
        u8 interface_number;
        u8 protocol;
        u8 endpoint;
        u8 packet;
        u8 interval;
        u16 report_length;
        bool has_endpoint;
    };
    constexpr u32 MAX_CANDIDATES = 4;
    Candidate candidates[MAX_CANDIDATES] = {};
    u32 candidate_count = 0;
    Candidate* current = nullptr;
    u8 config_value = 0;

    for (u16 offset = 0; offset + 2 <= total &&
                         offset + 2 <= CONFIG_CAPACITY;) {
        const u8 descriptor_length = buffer[offset];
        const u8 descriptor_type = buffer[offset + 1];
        if (descriptor_length < 2 ||
            offset + descriptor_length > total) {
            break;
        }
        if (descriptor_type == 2 && descriptor_length >= 9) {
            config_value = buffer[offset + 5];
        } else if (descriptor_type == 4 && descriptor_length >= 9) {
            current = nullptr;
            if (buffer[offset + 5] == 3 &&
                candidate_count < MAX_CANDIDATES) {
                Candidate& candidate = candidates[candidate_count++];
                candidate = Candidate{};
                candidate.interface_number = buffer[offset + 2];
                candidate.protocol = buffer[offset + 7];
                candidate.packet = 8;
                candidate.interval = 10;
                current = &candidate;
            }
        } else if (descriptor_type == 5 && descriptor_length >= 7 &&
                   current != nullptr && !current->has_endpoint) {
            const u8 address = buffer[offset + 2];
            const u8 attributes = buffer[offset + 3];
            if ((address & 0x80) != 0 && (attributes & 0x03) == 0x03) {
                u16 endpoint_packet = read_u16(buffer + offset + 4) & 0x7FF;
                if (endpoint_packet == 0) {
                    endpoint_packet = 8;
                }
                if (endpoint_packet > 64) {
                    endpoint_packet = 64;
                }
                current->endpoint = address & 0x0F;
                current->packet = static_cast<u8>(endpoint_packet);
                current->interval = buffer[offset + 6];
                if (current->interval == 0) {
                    current->interval = 10;
                }
                current->has_endpoint = true;
            }
        } else if (descriptor_type == 0x21 && descriptor_length >= 9 &&
                   current != nullptr) {
            current->report_length = read_u16(buffer + offset + 7);
        }
        offset = static_cast<u16>(offset + descriptor_length);
    }
    if (candidate_count == 0 || config_value == 0) {
        return false;
    }

    if (!set_configuration(slot, max_packet, config_value)) {
        return false;
    }

    Candidate* selected = nullptr;
    hid::MouseLayout layout{};
    bool boot_fallback = false;
    u8* report = descriptor_buffer();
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
        if (!get_report_descriptor(slot, max_packet,
                                   candidate.interface_number,
                                   static_cast<u16>(length), report)) {
            continue;
        }
        hid::MouseLayout parsed{};
        if (hid::parse_mouse_report(report, length, parsed)) {
            layout = parsed;
            selected = &candidate;
            break;
        }
    }
    if (selected == nullptr) {
        for (u32 index = 0; index < candidate_count; ++index) {
            if (candidates[index].has_endpoint &&
                candidates[index].protocol == 2) {
                hid::make_boot_layout(layout);
                selected = &candidates[index];
                boot_fallback = true;
                break;
            }
        }
    }
    if (selected == nullptr) {
        return false;
    }

    if (boot_fallback) {
        (void)hid_set_protocol(slot, max_packet, selected->interface_number);
    }
    (void)hid_set_idle(slot, max_packet, selected->interface_number);
    g_layout = layout;
    endpoint = selected->endpoint;
    packet = selected->packet;
    interval = selected->interval;
    return true;
}

u32 port_register(u32 port)
{
    return static_cast<u32>(g_op) + 0x400 + (port - 1) * 0x10;
}

bool reset_port(u32 port, u32& speed)
{
    const u64 reg = port_register(port);
    u32 status = read32(reg);
    if ((status & PORT_CCS) == 0) {
        return false;
    }
    if ((status & PORT_PP) == 0) {
        write32(reg, status | PORT_PP);
        delay_ms(20);
        status = read32(reg);
    }
    write32(reg, status | PORT_CHANGE_BITS);
    delay_ms(10);
    status = read32(reg);
    write32(reg, (status & ~PORT_CHANGE_BITS) | PORT_PR);
    for (u32 attempt = 0; attempt < 100; ++attempt) {
        status = read32(reg);
        if ((status & PORT_PRC) != 0 || (status & PORT_PED) != 0) {
            break;
        }
        delay_ms(5);
    }
    write32(reg, status | PORT_PRC);
    for (u32 attempt = 0; attempt < 100; ++attempt) {
        status = read32(reg);
        if ((status & PORT_PED) != 0) {
            break;
        }
        delay_ms(5);
    }
    if ((status & PORT_PED) == 0) {
        return false;
    }
    speed = (status >> 10) & 0x0F;
    if (speed == 0) {
        speed = 1;
    }
    return true;
}

void stop_controller()
{
    write32(g_op + 0x00, 0);
    for (u32 spin = 0; spin < 100000; ++spin) {
        if ((read32(g_op + 0x04) & USBSTS_HALTED) != 0) {
            break;
        }
        io_wait();
    }
}

bool start_controller()
{
    for (u32 spin = 0; spin < 100000; ++spin) {
        if ((read32(g_op + 0x04) & USBSTS_CNR) == 0) {
            break;
        }
        io_wait();
    }
    write32(g_op + 0x00, USBCMD_RESET);
    for (u32 spin = 0; spin < 100000; ++spin) {
        if ((read32(g_op + 0x00) & USBCMD_RESET) == 0) {
            break;
        }
        io_wait();
    }
    for (u32 spin = 0; spin < 100000; ++spin) {
        if ((read32(g_op + 0x04) & USBSTS_CNR) == 0) {
            break;
        }
        io_wait();
    }

    write32(g_op + 0x08, 1); // 4 KiB page size
    write32(g_op + 0x14, 0); // no doorbell coalescing
    write64(g_op + 0x30, g_dcbaa_phys);
    write32(g_op + 0x38, 1); // one slot
    write64(g_op + 0x18, g_command_ring_phys | 1U);

    const u64 runtime = g_runtime + 0x20;
    write32(static_cast<u64>(runtime + 0x00), 0);
    write32(static_cast<u64>(runtime + 0x08), 1);
    write64(static_cast<u64>(runtime + 0x10), g_erst_phys);
    write64(static_cast<u64>(runtime + 0x18), g_event_ring_phys);

    write32(g_op + 0x04, 0xFFFFFFFFU);
    write32(g_op + 0x00, USBCMD_RUN | USBCMD_INTE);
    delay_ms(20);
    for (u32 spin = 0; spin < 100000; ++spin) {
        const u32 status = read32(g_op + 0x04);
        if ((status & USBSTS_HALTED) == 0 &&
            (status & USBSTS_CNR) == 0) {
            return true;
        }
        io_wait();
    }
    return false;
}

void setup_scratchpads(u32 count)
{
    if (count == 0) {
        return;
    }
    if (count > 64) {
        count = 64;
    }
    g_scratch_array_phys = allocate_frame();
    if (g_scratch_array_phys == 0) {
        return;
    }
    volatile u64* array = reinterpret_cast<volatile u64*>(
        static_cast<uptr>(g_scratch_array_phys));
    for (u32 index = 0; index < count; ++index) {
        const u64 frame = allocate_frame();
        if (frame == 0) {
            break;
        }
        array[index] = frame;
    }
    volatile u64* dcbaa = reinterpret_cast<volatile u64*>(
        static_cast<uptr>(g_dcbaa_phys));
    dcbaa[g_max_slots + 1] = g_scratch_array_phys;
}

bool find_controller()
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
                    ((class_code >> 8) & 0xFF) != 0x30) {
                    continue;
                }

                u32 command = pci_read32(b, d, f, 0x04);
                pci_write32(b, d, f, 0x04, command | 0x0006U);

                const u32 bar0 = pci_read32(b, d, f, 0x10);
                if ((bar0 & 0x01) != 0) {
                    continue;
                }
                const u32 type = bar0 & 0x06;
                u64 base = bar0 & 0xFFFFFFF0U;
                if (type == 0x04) {
                    base |= static_cast<u64>(
                                pci_read32(b, d, f, 0x14)) << 32;
                }
                if (base == 0) {
                    continue;
                }
                g_mmio_phys = base & ~static_cast<u64>(0x0FFF);
                return true;
            }
        }
    }
    return false;
}

bool read_capabilities()
{
    const u8 cap_length =
        *reinterpret_cast<volatile u8*>(
            reinterpret_cast<uptr>(g_mmio) + 0x00);
    if (cap_length < 0x20) {
        return false;
    }
    g_op = cap_length;
    const u32 hcsparams1 = read32(0x04);
    g_max_slots = hcsparams1 & 0xFF;
    g_max_ports = (hcsparams1 >> 24) & 0xFF;
    const u32 hccparams1 = read32(0x10);
    g_context_size = ((hccparams1 >> 2) & 1U) != 0 ? 64 : 32;
    if (g_max_slots == 0 || g_max_ports == 0) {
        return false;
    }
    g_runtime = read32(0x18);
    g_doorbell = read32(0x14);
    return true;
}

bool allocate_structures()
{
    g_dcbaa_phys = allocate_frame();
    g_command_ring_phys = allocate_frame();
    g_event_ring_phys = allocate_frame();
    g_erst_phys = allocate_frame();
    g_input_ctx_phys = allocate_frame();
    g_device_ctx_phys = allocate_frame();
    g_ep0_ring_phys = allocate_frame();
    g_interrupt_ring_phys = allocate_frame();
    g_report_phys = allocate_frame();
    if (g_dcbaa_phys == 0 || g_command_ring_phys == 0 ||
        g_event_ring_phys == 0 || g_erst_phys == 0 ||
        g_input_ctx_phys == 0 || g_device_ctx_phys == 0 ||
        g_ep0_ring_phys == 0 || g_interrupt_ring_phys == 0 ||
        g_report_phys == 0) {
        return false;
    }

    ring_init(g_command_ring, g_command_ring_phys);
    ring_init(g_ep0_ring, g_ep0_ring_phys);
    ring_init(g_interrupt_ring, g_interrupt_ring_phys);

    volatile u32* erst = ring_words(g_erst_phys);
    erst[0] = static_cast<u32>(g_event_ring_phys);
    erst[1] = static_cast<u32>(g_event_ring_phys >> 32);
    erst[2] = EVENT_TRBS;
    erst[3] = 0;

    const u32 hcsparams2 = read32(0x08);
    setup_scratchpads((hcsparams2 >> 16) & 0x3FF);
    return true;
}

} // namespace

void initialize()
{
    g_mouse = false;
    g_slot = 0;
    g_endpoint = 0;
    g_endpoint_packet = 8;
    g_layout = hid::MouseLayout{};

    if (!find_controller()) {
        return;
    }
    const u64 map_base = g_mmio_phys;
    const u64 flags = vmm::PAGE_PRESENT | vmm::PAGE_WRITABLE |
                      vmm::PAGE_CACHE_DISABLE | vmm::PAGE_WRITE_THROUGH;
    if (!vmm::map_range(map_base, map_base, MAP_SIZE, flags)) {
        return;
    }
    g_mmio = reinterpret_cast<volatile u8*>(
        static_cast<uptr>(g_mmio_phys));
    if (!read_capabilities()) {
        return;
    }
    if (!allocate_structures()) {
        return;
    }
    stop_controller();
    if (!start_controller()) {
        stop_controller();
        return;
    }

    for (u32 port = 1; port <= g_max_ports && port <= 32; ++port) {
        u32 speed = 0;
        if (!reset_port(port, speed)) {
            continue;
        }
        u8 slot = 0;
        if (!enable_slot(slot)) {
            continue;
        }
        if (!address_device(slot, speed, port, speed >= 4 ? 512
                                             : (speed == 3 ? 64 : 8))) {
            continue;
        }
        u8 endpoint = 0;
        u8 packet = 8;
        u8 interval = 10;
        if (!enumerate(slot, speed, port, endpoint, packet, interval)) {
            continue;
        }
        if (!configure_interrupt(slot, speed, port, endpoint, packet,
                                 interval)) {
            continue;
        }
        g_slot = slot;
        g_endpoint = endpoint;
        g_endpoint_packet = packet;
        g_mouse = true;
        arm_interrupt();
        return;
    }
    stop_controller();
}

bool mouse_available()
{
    return g_mouse;
}

bool poll_mouse(usb::MouseReport& report)
{
    if (!g_mouse) {
        return false;
    }
    for (;;) {
        u32 d0 = 0;
        u32 d1 = 0;
        u32 d2 = 0;
        u32 d3 = 0;
        if (!event_next(d0, d1, d2, d3, 0)) {
            return false;
        }
        (void)d0;
        (void)d1;
        const u32 type = (d3 >> 10) & 0x3F;
        if (type != TRB_TRANSFER_EVENT) {
            continue;
        }
        const u32 slot = (d3 >> 24) & 0xFF;
        const u32 dci = 2U * g_endpoint + 1U;
        const u32 endpoint = (d3 >> 16) & 0x1F;
        if (slot != g_slot || endpoint != dci) {
            continue;
        }
        const u32 code = (d2 >> 24) & 0xFF;
        // The Transfer Event length field is the residual, not the number
        // of bytes the device returned.
        const u32 residual = d2 & 0xFFFFFF;
        const u32 requested = interrupt_length();
        const u32 actual = residual <= requested ? requested - residual : 0;
        bool have_report = false;
        if ((code == COMPLETION_SUCCESS ||
             code == COMPLETION_SHORT_PACKET) && actual >= 3) {
            const u8* data = report_buffer();
            report.absolute = false;
            report.x = 0;
            report.y = 0;
            report.dx = 0;
            report.dy = 0;
            if (g_layout.valid) {
                const u32 required = hid::required_bytes(g_layout);
                bool usable = actual >= required;
                if (usable && g_layout.uses_report_id &&
                    data[0] != g_layout.report_id) {
                    usable = false;
                }
                if (usable) {
                    const u32 buttons = g_layout.button_count != 0
                        ? hid::extract_bits(data, g_layout.button_bit_offset,
                                            g_layout.button_count)
                        : 0;
                    report.left = (buttons & 0x01) != 0;
                    report.right = (buttons & 0x02) != 0;
                    report.middle = (buttons & 0x04) != 0;
                    const u32 raw_x = hid::extract_bits(
                        data, g_layout.x_bit_offset, g_layout.x_bits);
                    const u32 raw_y = hid::extract_bits(
                        data, g_layout.y_bit_offset, g_layout.y_bits);
                    const i32 x_value = g_layout.x_signed
                        ? hid::sign_extend(raw_x, g_layout.x_bits)
                        : static_cast<i32>(raw_x);
                    const i32 y_value = g_layout.y_signed
                        ? hid::sign_extend(raw_y, g_layout.y_bits)
                        : static_cast<i32>(raw_y);
                    if (g_layout.x_relative) {
                        report.dx = x_value;
                    } else {
                        report.absolute = true;
                        report.x = hid::normalize_axis(
                            x_value, g_layout.x_min, g_layout.x_max);
                    }
                    if (g_layout.y_relative) {
                        report.dy = y_value;
                    } else {
                        report.absolute = true;
                        report.y = hid::normalize_axis(
                            y_value, g_layout.y_min, g_layout.y_max);
                    }
                    have_report = true;
                }
            } else {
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
        }
        arm_interrupt();
        if (have_report) {
            return true;
        }
    }
}

} // namespace xhci
} // namespace cu
