#include "AMD64/block.hpp"
#include "AMD64/cpu.hpp"
#include "AMD64/io.hpp"
#include "AMD64/lib.hpp"
#include "AMD64/memory.hpp"
#include "AMD64/types.hpp"
#include "AMD64/vmm.hpp"

namespace cu {
namespace block {

namespace {

Device g_devices[MAX_DEVICES];
u32 g_device_count = 0;

// ---------------------------------------------------------------------------
// IDE / ATA PIO
// ---------------------------------------------------------------------------

constexpr u16 PRIMARY_IO = 0x1F0;
constexpr u16 PRIMARY_CTRL = 0x3F6;
constexpr u16 SECONDARY_IO = 0x170;
constexpr u16 SECONDARY_CTRL = 0x376;

struct IdeContext {
    u16 io;
    u16 control;
    u8 slave;
};

IdeContext g_ide[4];
u32 g_ide_count = 0;

void ide_delay(u16 control)
{
    (void)io_inb(control);
    (void)io_inb(control);
    (void)io_inb(control);
    (void)io_inb(control);
}

bool ide_wait_not_busy(u16 io)
{
    for (u32 spin = 0; spin < 1000000; ++spin) {
        if ((io_inb(io + 7) & 0x80) == 0) {
            return true;
        }
        cpu_pause();
    }
    return false;
}

bool ide_wait_drq(u16 io)
{
    for (u32 spin = 0; spin < 1000000; ++spin) {
        const u8 status = io_inb(io + 7);
        if ((status & 0x80) == 0) {
            if ((status & 0x01) != 0) {
                return false;
            }
            if ((status & 0x08) != 0) {
                return true;
            }
        }
        cpu_pause();
    }
    return false;
}

bool ide_select(IdeContext& ide, u32 lba)
{
    io_outb(ide.io + 6,
            0xE0 | (ide.slave != 0 ? 0x10 : 0) |
                static_cast<u8>((lba >> 24) & 0x0F));
    ide_delay(ide.control);
    return ide_wait_not_busy(ide.io);
}

bool ide_identify(IdeContext& ide, u16* identify)
{
    io_outb(ide.io + 6, ide.slave != 0 ? 0xB0 : 0xA0);
    ide_delay(ide.control);
    if (!ide_wait_not_busy(ide.io)) {
        return false;
    }
    io_outb(ide.io + 7, 0xEC);

    u8 status = 0;
    for (u32 spin = 0; spin < 1000000; ++spin) {
        status = io_inb(ide.io + 7);
        if ((status & 0x80) == 0 &&
            ((status & 0x08) != 0 || (status & 0x01) != 0)) {
            break;
        }
        cpu_pause();
    }
    if ((status & 0x01) != 0 || (status & 0x08) == 0) {
        return false;
    }
    for (usize index = 0; index < 256; ++index) {
        identify[index] = io_inw(ide.io);
    }
    return true;
}

bool ide_read(Device* device, u64 lba, u32 count, void* buffer)
{
    auto& ide = *static_cast<IdeContext*>(device->context);
    u8* output = static_cast<u8*>(buffer);
    if (lba > 0x0FFFFFFFULL || count > 0x10000000ULL - lba) {
        return false;
    }

    u32 done = 0;
    while (done < count) {
        const u32 current = static_cast<u32>(lba + done);
        if (!ide_select(ide, current)) {
            return false;
        }
        u32 chunk = count - done;
        if (chunk > 128) {
            chunk = 128;
        }
        io_outb(ide.io + 2, static_cast<u8>(chunk));
        io_outb(ide.io + 3, static_cast<u8>(current & 0xFF));
        io_outb(ide.io + 4, static_cast<u8>((current >> 8) & 0xFF));
        io_outb(ide.io + 5, static_cast<u8>((current >> 16) & 0xFF));
        io_outb(ide.io + 7, 0x20);

        for (u32 sector = 0; sector < chunk; ++sector) {
            if (!ide_wait_drq(ide.io)) {
                return false;
            }
            const usize base = (done + sector) * SECTOR_SIZE;
            for (usize word = 0; word < 256; ++word) {
                const u16 value = io_inw(ide.io);
                output[base + word * 2] = static_cast<u8>(value & 0xFF);
                output[base + word * 2 + 1] =
                    static_cast<u8>(value >> 8);
            }
        }
        done += chunk;
    }
    return true;
}

bool ide_write(Device* device, u64 lba, u32 count, const void* buffer)
{
    auto& ide = *static_cast<IdeContext*>(device->context);
    const u8* input = static_cast<const u8*>(buffer);
    if (lba > 0x0FFFFFFFULL || count > 0x10000000ULL - lba) {
        return false;
    }

    u32 done = 0;
    while (done < count) {
        const u32 current = static_cast<u32>(lba + done);
        if (!ide_select(ide, current)) {
            return false;
        }
        u32 chunk = count - done;
        if (chunk > 128) {
            chunk = 128;
        }
        io_outb(ide.io + 2, static_cast<u8>(chunk));
        io_outb(ide.io + 3, static_cast<u8>(current & 0xFF));
        io_outb(ide.io + 4, static_cast<u8>((current >> 8) & 0xFF));
        io_outb(ide.io + 5, static_cast<u8>((current >> 16) & 0xFF));
        io_outb(ide.io + 7, 0x30);

        for (u32 sector = 0; sector < chunk; ++sector) {
            if (!ide_wait_drq(ide.io)) {
                return false;
            }
            const usize base = (done + sector) * SECTOR_SIZE;
            for (usize word = 0; word < 256; ++word) {
                const u16 value =
                    static_cast<u16>(input[base + word * 2]) |
                    (static_cast<u16>(input[base + word * 2 + 1]) << 8);
                io_outw(ide.io, value);
            }
        }
        if (!ide_wait_not_busy(ide.io)) {
            return false;
        }
        if ((io_inb(ide.io + 7) & 0x01) != 0) {
            return false;
        }
        done += chunk;
    }

    io_outb(ide.io + 7, 0xE7);
    return ide_wait_not_busy(ide.io);
}

void add_device(const char* name, u64 sectors, void* context,
                bool (*read_fn)(Device*, u64, u32, void*),
                bool (*write_fn)(Device*, u64, u32, const void*))
{
    if (g_device_count >= MAX_DEVICES) {
        return;
    }
    Device& device = g_devices[g_device_count++];
    device.name = name;
    device.sector_count = sectors;
    device.sector_size = SECTOR_SIZE;
    device.boot = false;
    device.writable = true;
    device.context = context;
    device.read = read_fn;
    device.write = write_fn;
}

void probe_ide(u16 io, u16 control, u8 slave, const char* name, bool boot)
{
    if (g_ide_count >= 4) {
        return;
    }
    IdeContext& context = g_ide[g_ide_count];
    context.io = io;
    context.control = control;
    context.slave = slave;

    u16 identify[256];
    if (!ide_identify(context, identify)) {
        return;
    }
    if (identify[0] == 0xEB14) {
        return; // ATAPI
    }

    u64 sectors = static_cast<u64>(identify[60]) |
                  (static_cast<u64>(identify[61]) << 16);
    if (sectors == 0) {
        sectors = static_cast<u64>(identify[100]) |
                  (static_cast<u64>(identify[101]) << 16) |
                  (static_cast<u64>(identify[102]) << 32) |
                  (static_cast<u64>(identify[103]) << 48);
    }
    if (sectors == 0) {
        return;
    }

    ++g_ide_count;
    const u32 before = g_device_count;
    add_device(name, sectors, &context, ide_read, ide_write);
    if (boot && g_device_count != before) {
        g_devices[g_device_count - 1].boot = true;
    }
}

// ---------------------------------------------------------------------------
// AHCI
// ---------------------------------------------------------------------------

struct AhciPort {
    volatile u32* registers;
    u64 command_list_physical;
    u64 fis_physical;
    u64 command_table_physical;
    u64 data_physical;
    void* command_list;
    void* command_table;
    void* data;
};

struct AhciContext {
    AhciPort* port;
};

AhciPort g_ahci_ports[32];
u32 g_ahci_port_count = 0;
AhciContext g_ahci_contexts[MAX_DEVICES];
u32 g_ahci_context_count = 0;
const char* const g_ahci_names[MAX_DEVICES] = {
    "sata0", "sata1", "sata2", "sata3", "sata4", "sata5", "sata6", "sata7",
    "sata8", "sata9", "sata10", "sata11", "sata12", "sata13", "sata14",
    "sata15",
};

u32 pci_read32(u8 bus, u8 device, u8 function, u8 offset)
{
    io_outl(0xCF8, 0x80000000U | (static_cast<u32>(bus) << 16) |
                       (static_cast<u32>(device) << 11) |
                       (static_cast<u32>(function) << 8) |
                       (offset & 0xFC));
    return io_inl(0xCFC);
}

void pci_write32(u8 bus, u8 device, u8 function, u8 offset, u32 value)
{
    io_outl(0xCF8, 0x80000000U | (static_cast<u32>(bus) << 16) |
                       (static_cast<u32>(device) << 11) |
                       (static_cast<u32>(function) << 8) |
                       (offset & 0xFC));
    io_outl(0xCFC, value);
}

u64 find_ahci_bar()
{
    for (u32 bus = 0; bus < 8; ++bus) {
        for (u32 device = 0; device < 32; ++device) {
            for (u32 function = 0; function < 8; ++function) {
                const u32 vendor =
                    pci_read32(static_cast<u8>(bus),
                               static_cast<u8>(device),
                               static_cast<u8>(function), 0x00);
                if ((vendor & 0xFFFF) == 0xFFFF) {
                    if (function == 0) {
                        break;
                    }
                    continue;
                }
                const u32 class_code =
                    pci_read32(static_cast<u8>(bus),
                               static_cast<u8>(device),
                               static_cast<u8>(function), 0x08);
                if (((class_code >> 24) & 0xFF) != 0x01 ||
                    ((class_code >> 16) & 0xFF) != 0x06 ||
                    ((class_code >> 8) & 0xFF) != 0x01) {
                    continue;
                }

                const u32 command =
                    pci_read32(static_cast<u8>(bus),
                               static_cast<u8>(device),
                               static_cast<u8>(function), 0x04);
                pci_write32(static_cast<u8>(bus),
                            static_cast<u8>(device),
                            static_cast<u8>(function), 0x04,
                            command | 0x00000006U);

                const u32 bar5 =
                    pci_read32(static_cast<u8>(bus),
                               static_cast<u8>(device),
                               static_cast<u8>(function), 0x24);
                if ((bar5 & 0x01) != 0) {
                    return 0;
                }
                u64 address = bar5 & 0xFFFFFFF0U;
                if ((bar5 & 0x06) == 0x04) {
                    const u32 high =
                        pci_read32(static_cast<u8>(bus),
                                   static_cast<u8>(device),
                                   static_cast<u8>(function), 0x28);
                    address |= static_cast<u64>(high) << 32;
                }
                return address;
            }
        }
    }
    return 0;
}

bool ahci_stop_engine(volatile u32* registers)
{
    u32 command = registers[6];
    command &= ~0x00000011U;
    registers[6] = command;
    for (u32 spin = 0; spin < 1000000; ++spin) {
        if ((registers[6] & 0x00008000U) == 0) {
            return true;
        }
        cpu_pause();
    }
    return false;
}

bool ahci_start_engine(volatile u32* registers)
{
    u32 command = registers[6];
    command |= 0x00000011U;
    registers[6] = command;
    for (u32 spin = 0; spin < 1000000; ++spin) {
        if ((registers[6] & 0x00008000U) != 0) {
            return true;
        }
        cpu_pause();
    }
    return false;
}

bool ahci_command(AhciPort& port, u8 command, u64 lba, u16 count, bool write,
                  void* buffer, u32 bytes)
{
    if (bytes == 0 || bytes > 4096) {
        return false;
    }
    if (write) {
        memset(port.data, 0, SECTOR_SIZE);
        memcpy(port.data, buffer, bytes);
    }

    u32* list = static_cast<u32*>(port.command_list);
    memset(list, 0, 32);
    list[0] = 5U | (write ? 0x00000040U : 0) | (1U << 16);
    list[1] = 0;
    list[2] = static_cast<u32>(port.command_table_physical);
    list[3] = static_cast<u32>(port.command_table_physical >> 32);

    u8* table = static_cast<u8*>(port.command_table);
    memset(table, 0, 256);
    u8* fis = table;
    fis[0] = 0x27;
    fis[1] = 0x80;
    fis[2] = command;
    if (command != 0xEC) {
        fis[4] = static_cast<u8>(lba);
        fis[5] = static_cast<u8>(lba >> 8);
        fis[6] = static_cast<u8>(lba >> 16);
        fis[7] = static_cast<u8>(0x40 | ((lba >> 24) & 0x0F));
        fis[8] = static_cast<u8>(lba >> 32);
        fis[9] = static_cast<u8>(lba >> 40);
        fis[10] = static_cast<u8>(lba >> 48);
        fis[12] = static_cast<u8>(count & 0xFF);
        fis[13] = static_cast<u8>(count >> 8);
    }

    u32* prdt = reinterpret_cast<u32*>(table + 0x80);
    prdt[0] = static_cast<u32>(port.data_physical);
    prdt[1] = static_cast<u32>(port.data_physical >> 32);
    prdt[2] = 0;
    prdt[3] = bytes - 1;

    port.registers[4] = 0xFFFFFFFFU; // clear PxIS
    port.registers[14] = 1;          // PxCI, slot 0

    bool completed = false;
    for (u32 spin = 0; spin < 10000000; ++spin) {
        if ((port.registers[14] & 1U) == 0) {
            completed = true;
            break;
        }
        cpu_pause();
    }
    if (!completed) {
        return false;
    }
    const u32 task_file = port.registers[8];
    if ((task_file & 0x21U) != 0) {
        return false;
    }

    if (!write) {
        memcpy(buffer, port.data, bytes);
    }
    return true;
}

bool ahci_flush(AhciPort& port)
{
    u32* list = static_cast<u32*>(port.command_list);
    memset(list, 0, 32);
    list[0] = 5U;
    list[1] = 0;
    list[2] = static_cast<u32>(port.command_table_physical);
    list[3] = static_cast<u32>(port.command_table_physical >> 32);

    u8* table = static_cast<u8*>(port.command_table);
    memset(table, 0, 256);
    table[0] = 0x27;
    table[1] = 0x80;
    table[2] = 0xE7; // FLUSH CACHE

    port.registers[4] = 0xFFFFFFFFU;
    port.registers[14] = 1;

    for (u32 spin = 0; spin < 10000000; ++spin) {
        if ((port.registers[14] & 1U) == 0) {
            return (port.registers[8] & 0x21U) == 0;
        }
        cpu_pause();
    }
    return false;
}

bool ahci_read(Device* device, u64 lba, u32 count, void* buffer)
{
    auto& context = *static_cast<AhciContext*>(device->context);
    u8* output = static_cast<u8*>(buffer);
    u32 done = 0;
    while (done < count) {
        u32 chunk = count - done;
        if (chunk > 8) {
            chunk = 8;
        }
        if (!ahci_command(*context.port, 0x25, lba + done,
                          static_cast<u16>(chunk), false,
                          output + done * SECTOR_SIZE,
                          chunk * SECTOR_SIZE)) {
            return false;
        }
        done += chunk;
    }
    return true;
}

bool ahci_write(Device* device, u64 lba, u32 count, const void* buffer)
{
    auto& context = *static_cast<AhciContext*>(device->context);
    const u8* input = static_cast<const u8*>(buffer);
    u32 done = 0;
    while (done < count) {
        u32 chunk = count - done;
        if (chunk > 8) {
            chunk = 8;
        }
        if (!ahci_command(*context.port, 0x35, lba + done,
                          static_cast<u16>(chunk), true,
                          const_cast<u8*>(input + done * SECTOR_SIZE),
                          chunk * SECTOR_SIZE)) {
            return false;
        }
        done += chunk;
    }
    return ahci_flush(*context.port);
}

u64 identify_sector_count(const u8* identify)
{
    const u16* words = reinterpret_cast<const u16*>(identify);
    u64 sectors = static_cast<u64>(words[60]) |
                  (static_cast<u64>(words[61]) << 16);
    if (sectors == 0) {
        sectors = static_cast<u64>(words[100]) |
                  (static_cast<u64>(words[101]) << 16) |
                  (static_cast<u64>(words[102]) << 32) |
                  (static_cast<u64>(words[103]) << 48);
    }
    return sectors;
}

void probe_ahci_port(volatile u32* hba, u32 index)
{
    if (g_ahci_port_count >= 32 || g_ahci_context_count >= MAX_DEVICES) {
        return;
    }
    volatile u32* registers =
        hba + (0x100 + index * 0x80) / sizeof(u32);

    const u32 status = registers[0x28 / 4];
    if ((status & 0x0F) != 0x03 || ((status >> 8) & 0x0F) != 0x01) {
        return;
    }
    const u32 signature = registers[0x24 / 4];
    if (signature != 0x00000101) {
        return; // not a directly attached ATA disk
    }

    const u64 command_list = memory::allocate_frame();
    const u64 fis = memory::allocate_frame();
    const u64 command_table = memory::allocate_frame();
    const u64 data = memory::allocate_frame();
    if (command_list == 0 || fis == 0 || command_table == 0 || data == 0) {
        return;
    }

    u8* command_list_ptr = reinterpret_cast<u8*>(
        static_cast<uptr>(command_list));
    u8* fis_ptr = reinterpret_cast<u8*>(static_cast<uptr>(fis));
    u8* command_table_ptr = reinterpret_cast<u8*>(
        static_cast<uptr>(command_table));
    u8* data_ptr = reinterpret_cast<u8*>(static_cast<uptr>(data));
    memset(command_list_ptr, 0, 1024);
    memset(fis_ptr, 0, 256);
    memset(command_table_ptr, 0, 256);
    memset(data_ptr, 0, 4096);

    if (!ahci_stop_engine(registers)) {
        return;
    }
    registers[0] = static_cast<u32>(command_list);
    registers[1] = static_cast<u32>(command_list >> 32);
    registers[2] = static_cast<u32>(fis);
    registers[3] = static_cast<u32>(fis >> 32);
    if (!ahci_start_engine(registers)) {
        return;
    }

    AhciPort& port = g_ahci_ports[g_ahci_port_count];
    port.registers = registers;
    port.command_list_physical = command_list;
    port.fis_physical = fis;
    port.command_table_physical = command_table;
    port.data_physical = data;
    port.command_list = command_list_ptr;
    port.command_table = command_table_ptr;
    port.data = data_ptr;

    u8 identify[SECTOR_SIZE];
    memset(identify, 0, sizeof(identify));
    if (!ahci_command(port, 0xEC, 0, 0, false, identify, SECTOR_SIZE)) {
        return;
    }
    const u16* words = reinterpret_cast<const u16*>(identify);
    if (words[0] == 0xEB14) {
        return;
    }
    const u64 sectors = identify_sector_count(identify);
    if (sectors == 0) {
        return;
    }

    AhciContext& context = g_ahci_contexts[g_ahci_context_count];
    context.port = &port;
    ++g_ahci_port_count;
    const u32 name_index = g_ahci_context_count;
    ++g_ahci_context_count;
    if (g_device_count < MAX_DEVICES) {
        add_device(g_ahci_names[name_index], sectors, &context, ahci_read,
                   ahci_write);
    }
}

void probe_ahci()
{
    const u64 bar = find_ahci_bar();
    if (bar == 0) {
        return;
    }
    if (!vmm::map_range(bar, bar, 0x2000,
                        vmm::PAGE_PRESENT | vmm::PAGE_WRITABLE |
                            vmm::PAGE_CACHE_DISABLE |
                            vmm::PAGE_WRITE_THROUGH)) {
        return;
    }

    volatile u32* hba = reinterpret_cast<volatile u32*>(
        static_cast<uptr>(bar));
    hba[1] = hba[1] | 0x80000000U; // GHC.AE

    const u32 implemented = hba[3];
    for (u32 index = 0; index < 32; ++index) {
        if ((implemented & (1U << index)) != 0) {
            probe_ahci_port(hba, index);
        }
    }
}

// ---------------------------------------------------------------------------
// Discovery helpers
// ---------------------------------------------------------------------------

bool contains_stage1(const u8* sector)
{
    constexpr char NEEDLE[] = "stage 1";
    constexpr usize NEEDLE_LENGTH = sizeof(NEEDLE) - 1;
    for (usize offset = 0; offset + NEEDLE_LENGTH <= SECTOR_SIZE; ++offset) {
        bool match = true;
        for (usize index = 0; index < NEEDLE_LENGTH; ++index) {
            if (sector[offset + index] != NEEDLE[index]) {
                match = false;
                break;
            }
        }
        if (match) {
            return true;
        }
    }
    return false;
}

bool contains_esp_partition(const u8* sector)
{
    if (sector[510] != 0x55 || sector[511] != 0xAA) {
        return false;
    }
    for (u32 index = 0; index < 4; ++index) {
        if (sector[446 + index * 16 + 4] == 0xEF) {
            return true;
        }
    }
    return false;
}

void mark_boot_devices()
{
    u8 sector[SECTOR_SIZE];
    for (u32 index = 0; index < g_device_count; ++index) {
        Device& device = g_devices[index];
        if (device.read(&device, 0, 1, sector) &&
            (contains_stage1(sector) || contains_esp_partition(sector))) {
            device.boot = true;
        }
    }
}

} // namespace

void initialize(const BootInfo& boot_info)
{
    g_device_count = 0;
    g_ide_count = 0;
    g_ahci_port_count = 0;
    g_ahci_context_count = 0;

    probe_ide(PRIMARY_IO, PRIMARY_CTRL, 0, "ide0",
              boot_info.boot_drive == 0x80);
    probe_ide(PRIMARY_IO, PRIMARY_CTRL, 1, "ide1",
              boot_info.boot_drive == 0x81);
    probe_ide(SECONDARY_IO, SECONDARY_CTRL, 0, "ide2",
              boot_info.boot_drive == 0x82);
    probe_ide(SECONDARY_IO, SECONDARY_CTRL, 1, "ide3",
              boot_info.boot_drive == 0x83);
    probe_ahci();
    mark_boot_devices();
}

u32 count()
{
    return g_device_count;
}

Device* device(u32 index)
{
    if (index >= g_device_count) {
        return nullptr;
    }
    return &g_devices[index];
}

u32 data_device_count()
{
    u32 count = 0;
    for (u32 index = 0; index < g_device_count; ++index) {
        if (!g_devices[index].boot) {
            ++count;
        }
    }
    return count;
}

Device* data_device(u32 data_index)
{
    u32 current = 0;
    for (u32 index = 0; index < g_device_count; ++index) {
        if (g_devices[index].boot) {
            continue;
        }
        if (current == data_index) {
            return &g_devices[index];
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
    for (u32 index = 0; index < g_device_count; ++index) {
        if (g_devices[index].boot) {
            return &g_devices[index];
        }
    }
    return nullptr;
}

bool read(Device& device, u64 lba, u32 count, void* buffer)
{
    if (device.read == nullptr || buffer == nullptr || count == 0 ||
        lba >= device.sector_count ||
        count > device.sector_count - lba) {
        return false;
    }
    return device.read(&device, lba, count, buffer);
}

bool write(Device& device, u64 lba, u32 count, const void* buffer)
{
    if (device.write == nullptr || buffer == nullptr || count == 0 ||
        lba >= device.sector_count ||
        count > device.sector_count - lba) {
        return false;
    }
    return device.write(&device, lba, count, buffer);
}

} // namespace block
} // namespace cu
