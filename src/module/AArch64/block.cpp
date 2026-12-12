#include "block.hpp"
#include "lib.hpp"
#include "types.hpp"

namespace cu {
namespace block {

namespace {

constexpr uptr MMIO_BASE = 0x0A000000;
constexpr u32 MMIO_STRIDE = 0x200;
constexpr u32 MMIO_SLOTS = 32;
constexpr u32 MAGIC_VALUE = 0x74726976U;
constexpr u32 DEVICE_ID_BLOCK = 2;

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

constexpr u32 QUEUE_SIZE = 8;
constexpr u32 QUEUE_BYTES = 8192;
constexpr u32 DESC_BYTES = QUEUE_SIZE * 16;
constexpr u32 AVAIL_OFFSET = DESC_BYTES;
constexpr u32 USED_OFFSET = 4096;

constexpr u32 DESC_F_NEXT = 1;
constexpr u32 DESC_F_WRITE = 2;
constexpr u32 REQUEST_IN = 0;
constexpr u32 REQUEST_OUT = 1;
constexpr u32 REQUEST_FLUSH = 4;

constexpr u32 BOUNCE_BYTES = 64 * 1024;
constexpr u32 CHUNK_SECTORS = BOUNCE_BYTES / SECTOR_SIZE;
constexpr u32 SPIN_LIMIT = 10000000;

struct Descriptor {
    u64 address;
    u32 length;
    u16 flags;
    u16 next;
} __attribute__((packed));

struct Request {
    u32 type;
    u32 reserved;
    u64 sector;
} __attribute__((packed));

struct VirtioDevice {
    uptr base;
    u32 version;
    u16 last_used;
    u64 capacity;
    char name[12];
    Device device;
    alignas(64) Request request;
    alignas(64) volatile u8 status;
    alignas(4096) u8 queue[QUEUE_BYTES];
};

VirtioDevice g_devices[MAX_DEVICES];
u32 g_count = 0;
alignas(64) u8 g_bounce[BOUNCE_BYTES];

u32 read32(uptr base, u32 offset)
{
    return *reinterpret_cast<volatile u32*>(base + offset);
}

void write32(uptr base, u32 offset, u32 value)
{
    *reinterpret_cast<volatile u32*>(base + offset) = value;
}

Descriptor* descriptors(VirtioDevice& device)
{
    return reinterpret_cast<Descriptor*>(device.queue);
}

volatile u16* available_index(VirtioDevice& device)
{
    return reinterpret_cast<volatile u16*>(device.queue + AVAIL_OFFSET + 2);
}

volatile u16* available_ring(VirtioDevice& device)
{
    return reinterpret_cast<volatile u16*>(device.queue + AVAIL_OFFSET + 4);
}

volatile u16* used_index(VirtioDevice& device)
{
    return reinterpret_cast<volatile u16*>(device.queue + USED_OFFSET + 2);
}

bool negotiate(VirtioDevice& device)
{
    write32(device.base, REG_STATUS, 0);

    u32 status = STATUS_ACKNOWLEDGE;
    write32(device.base, REG_STATUS, status);
    status |= STATUS_DRIVER;
    write32(device.base, REG_STATUS, status);

    if (device.version >= 2) {
        write32(device.base, REG_DEVICE_FEATURES_SEL, 1);
        if ((read32(device.base, REG_DEVICE_FEATURES) & 1U) == 0) {
            return false;
        }
        // Accept only VIRTIO_F_VERSION_1 (bit 32).
        write32(device.base, REG_DRIVER_FEATURES_SEL, 1);
        write32(device.base, REG_DRIVER_FEATURES, 1);
        write32(device.base, REG_DRIVER_FEATURES_SEL, 0);
        write32(device.base, REG_DRIVER_FEATURES, 0);
        status |= STATUS_FEATURES_OK;
        write32(device.base, REG_STATUS, status);
        if ((read32(device.base, REG_STATUS) & STATUS_FEATURES_OK) == 0) {
            return false;
        }
    } else {
        write32(device.base, REG_DRIVER_FEATURES, 0);
    }

    write32(device.base, REG_QUEUE_SEL, 0);
    if (read32(device.base, REG_QUEUE_NUM_MAX) < QUEUE_SIZE) {
        return false;
    }
    write32(device.base, REG_QUEUE_NUM, QUEUE_SIZE);

    const uptr queue_physical = reinterpret_cast<uptr>(device.queue);
    if (device.version >= 2) {
        write32(device.base, REG_QUEUE_READY, 0);
        write32(device.base, REG_QUEUE_DESC_LOW,
                static_cast<u32>(queue_physical));
        write32(device.base, REG_QUEUE_DESC_HIGH,
                static_cast<u32>(queue_physical >> 32));
        write32(device.base, REG_QUEUE_DRIVER_LOW,
                static_cast<u32>(queue_physical + AVAIL_OFFSET));
        write32(device.base, REG_QUEUE_DRIVER_HIGH,
                static_cast<u32>((queue_physical + AVAIL_OFFSET) >> 32));
        write32(device.base, REG_QUEUE_DEVICE_LOW,
                static_cast<u32>(queue_physical + USED_OFFSET));
        write32(device.base, REG_QUEUE_DEVICE_HIGH,
                static_cast<u32>((queue_physical + USED_OFFSET) >> 32));
        write32(device.base, REG_QUEUE_READY, 1);
    } else {
        write32(device.base, REG_GUEST_PAGE_SIZE, PAGE_SIZE);
        write32(device.base, REG_QUEUE_ALIGN, 4096);
        write32(device.base, REG_QUEUE_PFN,
                static_cast<u32>(queue_physical >> 12));
    }

    status |= STATUS_DRIVER_OK;
    write32(device.base, REG_STATUS, status);
    asm volatile("dsb sy" ::: "memory");
    return true;
}

void notify(VirtioDevice& device)
{
    volatile u16* index = available_index(device);
    volatile u16* ring = available_ring(device);
    ring[static_cast<u16>(*index) % QUEUE_SIZE] = 0;
    asm volatile("dmb ish" ::: "memory");
    *index = static_cast<u16>(*index + 1);
    asm volatile("dmb ish" ::: "memory");
    write32(device.base, REG_QUEUE_NOTIFY, 0);
}

bool wait_for_completion(VirtioDevice& device)
{
    volatile u16* used = used_index(device);
    u32 spins = 0;
    while (*used == device.last_used) {
        if (++spins > SPIN_LIMIT) {
            return false;
        }
        asm volatile("yield");
    }
    asm volatile("dmb ish" ::: "memory");
    device.last_used = *used;

    const u32 interrupt = read32(device.base, REG_INTERRUPT_STATUS);
    if (interrupt != 0) {
        write32(device.base, REG_INTERRUPT_ACK, interrupt);
    }
    return device.status == 0;
}

bool submit(VirtioDevice& device, u64 sector, u32 bytes, bool write)
{
    Descriptor* desc = descriptors(device);
    device.request.type = write ? REQUEST_OUT : REQUEST_IN;
    device.request.reserved = 0;
    device.request.sector = sector;
    device.status = 0xFF;

    desc[0].address = reinterpret_cast<uptr>(&device.request);
    desc[0].length = sizeof(Request);
    desc[0].flags = DESC_F_NEXT;
    desc[0].next = 1;
    desc[1].address = reinterpret_cast<uptr>(g_bounce);
    desc[1].length = bytes;
    desc[1].flags = static_cast<u16>(
        DESC_F_NEXT | (write ? 0 : DESC_F_WRITE));
    desc[1].next = 2;
    desc[2].address = reinterpret_cast<uptr>(&device.status);
    desc[2].length = 1;
    desc[2].flags = DESC_F_WRITE;
    desc[2].next = 0;

    notify(device);
    return wait_for_completion(device);
}

bool flush(VirtioDevice& device)
{
    Descriptor* desc = descriptors(device);
    device.request.type = REQUEST_FLUSH;
    device.request.reserved = 0;
    device.request.sector = 0;
    device.status = 0xFF;

    desc[0].address = reinterpret_cast<uptr>(&device.request);
    desc[0].length = sizeof(Request);
    desc[0].flags = DESC_F_NEXT;
    desc[0].next = 1;
    desc[1].address = reinterpret_cast<uptr>(&device.status);
    desc[1].length = 1;
    desc[1].flags = DESC_F_WRITE;
    desc[1].next = 0;

    notify(device);
    return wait_for_completion(device);
}

bool device_read(Device* disk, u64 lba, u32 count, void* buffer)
{
    auto* device = static_cast<VirtioDevice*>(disk->context);
    auto* output = static_cast<u8*>(buffer);

    while (count != 0) {
        const u32 chunk = count > CHUNK_SECTORS ? CHUNK_SECTORS : count;
        const u32 bytes = chunk * SECTOR_SIZE;
        if (!submit(*device, lba, bytes, false)) {
            return false;
        }
        memcpy(output, g_bounce, bytes);
        output += bytes;
        lba += chunk;
        count -= chunk;
    }
    return true;
}

bool device_write(Device* disk, u64 lba, u32 count, const void* buffer)
{
    auto* device = static_cast<VirtioDevice*>(disk->context);
    const auto* input = static_cast<const u8*>(buffer);

    while (count != 0) {
        const u32 chunk = count > CHUNK_SECTORS ? CHUNK_SECTORS : count;
        const u32 bytes = chunk * SECTOR_SIZE;
        memcpy(g_bounce, input, bytes);
        if (!submit(*device, lba, bytes, true)) {
            return false;
        }
        input += bytes;
        lba += chunk;
        count -= chunk;
    }
    return flush(*device);
}

void make_name(VirtioDevice& device, u32 index)
{
    const char* prefix = "virtio";
    u32 position = 0;
    while (prefix[position] != '\0') {
        device.name[position] = prefix[position];
        ++position;
    }
    if (index >= 10) {
        device.name[position++] = static_cast<char>('0' + index / 10);
    }
    device.name[position++] = static_cast<char>('0' + index % 10);
    device.name[position] = '\0';
}

} // namespace

void initialize(const BootInfo& boot_info)
{
    (void)boot_info;
    g_count = 0;
    for (u32 slot = 0; slot < MMIO_SLOTS && g_count < MAX_DEVICES; ++slot) {
        const uptr base = MMIO_BASE + slot * MMIO_STRIDE;
        if (read32(base, REG_MAGIC) != MAGIC_VALUE) {
            continue;
        }
        const u32 version = read32(base, REG_VERSION);
        if (read32(base, REG_DEVICE_ID) != DEVICE_ID_BLOCK) {
            continue;
        }
        if (version != 1 && version != 2) {
            continue;
        }

        VirtioDevice& device = g_devices[g_count];
        memset(&device, 0, sizeof(device));
        device.base = base;
        device.version = version;
        if (!negotiate(device)) {
            continue;
        }

        const u64 capacity =
            *reinterpret_cast<volatile u64*>(base + REG_CONFIG);
        if (capacity == 0) {
            continue;
        }

        device.capacity = capacity;
        make_name(device, g_count);
        device.device.name = device.name;
        device.device.sector_count = capacity;
        device.device.sector_size = SECTOR_SIZE;
        device.device.boot = false;
        device.device.writable = true;
        device.device.context = &device;
        device.device.read = device_read;
        device.device.write = device_write;
        ++g_count;
    }
}

u32 count()
{
    return g_count;
}

Device* device(u32 index)
{
    if (index >= g_count) {
        return nullptr;
    }
    return &g_devices[index].device;
}

u32 data_device_count()
{
    u32 count = 0;
    for (u32 index = 0; index < g_count; ++index) {
        if (!g_devices[index].device.boot) {
            ++count;
        }
    }
    return count;
}

Device* data_device(u32 data_index)
{
    u32 current = 0;
    for (u32 index = 0; index < g_count; ++index) {
        if (g_devices[index].device.boot) {
            continue;
        }
        if (current == data_index) {
            return &g_devices[index].device;
        }
        ++current;
    }
    return nullptr;
}

Device* data_device()
{
    return data_device(0);
}

Device* boot_device()
{
    for (u32 index = 0; index < g_count; ++index) {
        if (g_devices[index].device.boot) {
            return &g_devices[index].device;
        }
    }
    return nullptr;
}

bool read(Device& disk, u64 lba, u32 count_sectors, void* buffer)
{
    return disk.read != nullptr && disk.read(&disk, lba, count_sectors, buffer);
}

bool write(Device& disk, u64 lba, u32 count_sectors, const void* buffer)
{
    return disk.write != nullptr &&
           disk.write(&disk, lba, count_sectors, buffer);
}

} // namespace block
} // namespace cu
