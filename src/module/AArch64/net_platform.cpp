#include "lib.hpp"
#include "net.hpp"
#include "types.hpp"

namespace cu {
namespace net {

namespace {

constexpr uptr MMIO_BASE = 0x0A000000;
constexpr u32 MMIO_STRIDE = 0x200;
constexpr u32 MMIO_SLOTS = 32;
constexpr u32 MAGIC_VALUE = 0x74726976U;
constexpr u32 DEVICE_ID_NET = 1;

constexpr u32 REG_MAGIC = 0x000;
constexpr u32 REG_VERSION = 0x004;
constexpr u32 REG_DEVICE_ID = 0x008;
constexpr u32 REG_DEVICE_FEATURES = 0x010;
constexpr u32 REG_DEVICE_FEATURES_SEL = 0x014;
constexpr u32 REG_DRIVER_FEATURES = 0x020;
constexpr u32 REG_DRIVER_FEATURES_SEL = 0x024;
constexpr u32 REG_GUEST_PAGE_SIZE = 0x028;
constexpr u32 REG_QUEUE_SEL = 0x030;
constexpr u32 REG_QUEUE_NUM_MAX = 0x034;
constexpr u32 REG_QUEUE_NUM = 0x038;
constexpr u32 REG_QUEUE_ALIGN = 0x03C;
constexpr u32 REG_QUEUE_PFN = 0x040;
constexpr u32 REG_QUEUE_READY = 0x044;
constexpr u32 REG_QUEUE_NOTIFY = 0x050;
constexpr u32 REG_INTERRUPT_STATUS = 0x060;
constexpr u32 REG_INTERRUPT_ACK = 0x064;
constexpr u32 REG_STATUS = 0x070;
constexpr u32 REG_QUEUE_DESC_LOW = 0x080;
constexpr u32 REG_QUEUE_DESC_HIGH = 0x084;
constexpr u32 REG_QUEUE_DRIVER_LOW = 0x090;
constexpr u32 REG_QUEUE_DRIVER_HIGH = 0x094;
constexpr u32 REG_QUEUE_DEVICE_LOW = 0x0A0;
constexpr u32 REG_QUEUE_DEVICE_HIGH = 0x0A4;
constexpr u32 REG_CONFIG = 0x100;

constexpr u32 STATUS_ACKNOWLEDGE = 1;
constexpr u32 STATUS_DRIVER = 2;
constexpr u32 STATUS_DRIVER_OK = 4;
constexpr u32 STATUS_FEATURES_OK = 8;

constexpr u32 FEATURE_MAC = 1u << 5;
constexpr u32 FEATURE_VERSION_1_HIGH = 1u;

constexpr u32 QUEUE_SIZE = 16;
constexpr u32 QUEUE_BYTES = 8192;
constexpr u32 DESC_BYTES = QUEUE_SIZE * 16;
constexpr u32 AVAIL_OFFSET = DESC_BYTES;
constexpr u32 USED_OFFSET = 4096;
constexpr u32 RX_CHAINS = 4;
constexpr u32 TX_DESC = RX_CHAINS * 2;
constexpr u32 NET_HEADER_LEGACY = 10;
constexpr u32 NET_HEADER_MODERN = 12;
constexpr u32 FRAME_BYTES = 2048;
constexpr u32 SPIN_LIMIT = 10000000;

struct Descriptor {
    u64 address;
    u32 length;
    u16 flags;
    u16 next;
} __attribute__((packed));

struct UsedElem {
    u32 id;
    u32 length;
} __attribute__((packed));

struct VirtioNet {
    uptr base;
    u32 version;
    u32 header_bytes;
    Link link;
    alignas(4096) u8 rx_queue[QUEUE_BYTES];
    alignas(4096) u8 tx_queue[QUEUE_BYTES];
    alignas(64) u8 rx_header[RX_CHAINS][NET_HEADER_MODERN];
    alignas(64) u8 rx_data[RX_CHAINS][FRAME_BYTES];
    alignas(64) u8 tx_header[NET_HEADER_MODERN];
    alignas(64) u8 tx_data[FRAME_BYTES];
    u16 last_used_rx;
    volatile u8 tx_status;
};

VirtioNet g_device;
bool g_present = false;

u32 read32(uptr base, u32 offset)
{
    return *reinterpret_cast<volatile u32*>(base + offset);
}

void write32(uptr base, u32 offset, u32 value)
{
    *reinterpret_cast<volatile u32*>(base + offset) = value;
}

Descriptor* descriptors(u8* queue)
{
    return reinterpret_cast<Descriptor*>(queue);
}

volatile u16* available_index(u8* queue)
{
    return reinterpret_cast<volatile u16*>(queue + AVAIL_OFFSET + 2);
}

volatile u16* available_ring(u8* queue)
{
    return reinterpret_cast<volatile u16*>(queue + AVAIL_OFFSET + 4);
}

volatile u16* used_index(u8* queue)
{
    return reinterpret_cast<volatile u16*>(queue + USED_OFFSET + 2);
}

UsedElem* used_ring(u8* queue)
{
    return reinterpret_cast<UsedElem*>(queue + USED_OFFSET + 4);
}

bool setup_queue(VirtioNet& device, u32 index, u8* queue)
{
    write32(device.base, REG_QUEUE_SEL, index);
    if (read32(device.base, REG_QUEUE_NUM_MAX) < QUEUE_SIZE) {
        return false;
    }
    write32(device.base, REG_QUEUE_NUM, QUEUE_SIZE);
    const uptr physical = reinterpret_cast<uptr>(queue);
    if (device.version >= 2) {
        write32(device.base, REG_QUEUE_READY, 0);
        write32(device.base, REG_QUEUE_DESC_LOW, static_cast<u32>(physical));
        write32(device.base, REG_QUEUE_DESC_HIGH,
                static_cast<u32>(physical >> 32));
        write32(device.base, REG_QUEUE_DRIVER_LOW,
                static_cast<u32>(physical + AVAIL_OFFSET));
        write32(device.base, REG_QUEUE_DRIVER_HIGH,
                static_cast<u32>((physical + AVAIL_OFFSET) >> 32));
        write32(device.base, REG_QUEUE_DEVICE_LOW,
                static_cast<u32>(physical + USED_OFFSET));
        write32(device.base, REG_QUEUE_DEVICE_HIGH,
                static_cast<u32>((physical + USED_OFFSET) >> 32));
        write32(device.base, REG_QUEUE_READY, 1);
    } else {
        write32(device.base, REG_GUEST_PAGE_SIZE, PAGE_SIZE);
        write32(device.base, REG_QUEUE_ALIGN, 4096);
        write32(device.base, REG_QUEUE_PFN,
                static_cast<u32>(physical >> 12));
    }
    return true;
}

void publish(u8* queue, u16 head)
{
    volatile u16* index = available_index(queue);
    volatile u16* ring = available_ring(queue);
    ring[static_cast<u16>(*index) % QUEUE_SIZE] = head;
    asm volatile("dmb ish" ::: "memory");
    *index = static_cast<u16>(*index + 1);
    asm volatile("dmb ish" ::: "memory");
}

void notify(VirtioNet& device, u32 queue_index)
{
    write32(device.base, REG_QUEUE_NOTIFY, queue_index);
}

void submit_rx(VirtioNet& device, u32 chain)
{
    Descriptor* desc = descriptors(device.rx_queue);
    const u32 header_desc = chain * 2;
    const u32 data_desc = header_desc + 1;
    desc[header_desc].address =
        reinterpret_cast<uptr>(device.rx_header[chain]);
    desc[header_desc].length = device.header_bytes;
    desc[header_desc].flags = 1; // NEXT
    desc[header_desc].next = static_cast<u16>(data_desc);
    desc[data_desc].address =
        reinterpret_cast<uptr>(device.rx_data[chain]);
    desc[data_desc].length = FRAME_BYTES;
    desc[data_desc].flags = 2; // WRITE
    desc[data_desc].next = 0;
    publish(device.rx_queue, static_cast<u16>(header_desc));
}

usize receive_frame(Link* link, void* data, usize capacity)
{
    auto* device = static_cast<VirtioNet*>(link->context);
    if (device == nullptr || !g_present || data == nullptr || capacity == 0) {
        return 0;
    }
    volatile u16* used = used_index(device->rx_queue);
    if (*used == device->last_used_rx) {
        return 0;
    }
    asm volatile("dmb ish" ::: "memory");
    UsedElem* ring = used_ring(device->rx_queue);
    const UsedElem elem = ring[device->last_used_rx % QUEUE_SIZE];
    device->last_used_rx = static_cast<u16>(device->last_used_rx + 1);
    const u32 chain = elem.id / 2;
    if (chain >= RX_CHAINS || elem.length <= device->header_bytes) {
        submit_rx(*device, chain < RX_CHAINS ? chain : 0);
        return 0;
    }
    usize bytes = elem.length - device->header_bytes;
    if (bytes > capacity) {
        bytes = capacity;
    }
    memcpy(data, device->rx_data[chain] + device->header_bytes, bytes);
    submit_rx(*device, chain);
    notify(*device, 0);
    const u32 interrupt = read32(device->base, REG_INTERRUPT_STATUS);
    if (interrupt != 0) {
        write32(device->base, REG_INTERRUPT_ACK, interrupt);
    }
    return bytes;
}

bool transmit_frame(Link* link, const void* data, usize bytes)
{
    auto* device = static_cast<VirtioNet*>(link->context);
    if (device == nullptr || !g_present || data == nullptr || bytes == 0 ||
        bytes > FRAME_BYTES) {
        return false;
    }
    memset(device->tx_header, 0, device->header_bytes);
    memcpy(device->tx_data, data, bytes);
    Descriptor* desc = descriptors(device->tx_queue);
    const u32 header_desc = TX_DESC;
    const u32 data_desc = TX_DESC + 1;
    desc[header_desc].address = reinterpret_cast<uptr>(device->tx_header);
    desc[header_desc].length = device->header_bytes;
    desc[header_desc].flags = 1; // NEXT
    desc[header_desc].next = static_cast<u16>(data_desc);
    desc[data_desc].address = reinterpret_cast<uptr>(device->tx_data);
    desc[data_desc].length = static_cast<u32>(bytes);
    desc[data_desc].flags = 0;
    desc[data_desc].next = 0;
    device->tx_status = 0xFF;

    volatile u16* index = available_index(device->tx_queue);
    volatile u16* ring = available_ring(device->tx_queue);
    ring[static_cast<u16>(*index) % QUEUE_SIZE] =
        static_cast<u16>(header_desc);
    asm volatile("dmb ish" ::: "memory");
    *index = static_cast<u16>(*index + 1);
    asm volatile("dmb ish" ::: "memory");
    notify(*device, 1);

    volatile u16* used = used_index(device->tx_queue);
    const u16 start = *used;
    u32 spins = 0;
    while (*used == start) {
        if (++spins > SPIN_LIMIT) {
            return false;
        }
        asm volatile("yield");
    }
    asm volatile("dmb ish" ::: "memory");
    const u32 interrupt = read32(device->base, REG_INTERRUPT_STATUS);
    if (interrupt != 0) {
        write32(device->base, REG_INTERRUPT_ACK, interrupt);
    }
    return true;
}

bool negotiate(VirtioNet& device)
{
    write32(device.base, REG_STATUS, 0);
    u32 status = STATUS_ACKNOWLEDGE;
    write32(device.base, REG_STATUS, status);
    status |= STATUS_DRIVER;
    write32(device.base, REG_STATUS, status);

    if (device.version >= 2) {
        write32(device.base, REG_DEVICE_FEATURES_SEL, 1);
        if ((read32(device.base, REG_DEVICE_FEATURES) &
             FEATURE_VERSION_1_HIGH) == 0) {
            return false;
        }
        write32(device.base, REG_DRIVER_FEATURES_SEL, 1);
        write32(device.base, REG_DRIVER_FEATURES, FEATURE_VERSION_1_HIGH);
        write32(device.base, REG_DRIVER_FEATURES_SEL, 0);
        write32(device.base, REG_DRIVER_FEATURES, FEATURE_MAC);
        status |= STATUS_FEATURES_OK;
        write32(device.base, REG_STATUS, status);
        if ((read32(device.base, REG_STATUS) & STATUS_FEATURES_OK) == 0) {
            return false;
        }
        device.header_bytes = NET_HEADER_MODERN;
    } else {
        write32(device.base, REG_DRIVER_FEATURES, FEATURE_MAC);
        device.header_bytes = NET_HEADER_LEGACY;
    }

    if (!setup_queue(device, 0, device.rx_queue) ||
        !setup_queue(device, 1, device.tx_queue)) {
        return false;
    }

    status |= STATUS_DRIVER_OK;
    write32(device.base, REG_STATUS, status);
    asm volatile("dsb sy" ::: "memory");
    return true;
}

bool find_device(uptr& base, u32& version)
{
    for (u32 slot = 0; slot < MMIO_SLOTS; ++slot) {
        const uptr candidate = MMIO_BASE + slot * MMIO_STRIDE;
        if (read32(candidate, REG_MAGIC) != MAGIC_VALUE) {
            continue;
        }
        if (read32(candidate, REG_DEVICE_ID) != DEVICE_ID_NET) {
            continue;
        }
        const u32 candidate_version = read32(candidate, REG_VERSION);
        if (candidate_version != 1 && candidate_version != 2) {
            continue;
        }
        base = candidate;
        version = candidate_version;
        return true;
    }
    return false;
}

} // namespace

void platform_initialize()
{
    g_present = false;
    uptr base = 0;
    u32 version = 0;
    if (!find_device(base, version)) {
        return;
    }
    memset(&g_device, 0, sizeof(g_device));
    g_device.base = base;
    g_device.version = version;
    g_device.header_bytes = version >= 2 ? NET_HEADER_MODERN
                                         : NET_HEADER_LEGACY;
    if (!negotiate(g_device)) {
        return;
    }

    u8 mac[6];
    for (u32 index = 0; index < 6; ++index) {
        mac[index] = *reinterpret_cast<volatile u8*>(base + REG_CONFIG + index);
    }
    const bool local = (mac[0] & 0x02) != 0;
    if (!local) {
        mac[0] |= 0x02;
    }

    for (u32 chain = 0; chain < RX_CHAINS; ++chain) {
        submit_rx(g_device, chain);
    }
    notify(g_device, 0);

    const char* name = "virtio-net";
    usize index = 0;
    while (name[index] != '\0' && index + 1 < sizeof(g_device.link.name)) {
        g_device.link.name[index] = name[index];
        ++index;
    }
    g_device.link.name[index] = '\0';
    memcpy(g_device.link.mac, mac, 6);
    g_device.link.mtu = 1500;
    g_device.link.up = true;
    g_device.link.context = &g_device;
    g_device.link.transmit = transmit_frame;
    g_device.link.receive = receive_frame;

    g_present = true;
    (void)register_link(&g_device.link);
}

} // namespace net
} // namespace cu
