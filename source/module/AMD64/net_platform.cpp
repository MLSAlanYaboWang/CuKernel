#include "cpu.hpp"
#include "io.hpp"
#include "lib.hpp"
#include "net.hpp"
#include "types.hpp"

namespace cu {
namespace net {

namespace {

constexpr u16 PCI_CONFIG_ADDRESS = 0xCF8;
constexpr u16 PCI_CONFIG_DATA = 0xCFC;

constexpr u16 NE_CR = 0x00;
constexpr u16 NE_PSTART = 0x01;
constexpr u16 NE_PSTOP = 0x02;
constexpr u16 NE_BNRY = 0x03;
constexpr u16 NE_ISR = 0x07;
constexpr u16 NE_RSAR0 = 0x08;
constexpr u16 NE_RSAR1 = 0x09;
constexpr u16 NE_RBCR0 = 0x0A;
constexpr u16 NE_RBCR1 = 0x0B;
constexpr u16 NE_RCR = 0x0C;
constexpr u16 NE_TCR = 0x0D;
constexpr u16 NE_DCR = 0x0E;
constexpr u16 NE_IMR = 0x0F;
constexpr u16 NE_DATA = 0x10;
constexpr u16 NE_TPSR = 0x04;
constexpr u16 NE_TBCR0 = 0x05;
constexpr u16 NE_TBCR1 = 0x06;
constexpr u16 NE_PAR0 = 0x01;
constexpr u16 NE_CURR = 0x07;
constexpr u16 NE_RESET = 0x1F;

constexpr u8 CR_STP = 0x01;
constexpr u8 CR_STA = 0x02;
constexpr u8 CR_TXP = 0x04;
constexpr u8 CR_RD0 = 0x08;
constexpr u8 CR_RD1 = 0x10;
constexpr u8 CR_NODMA = 0x20;
constexpr u8 CR_PAGE1 = 0x40;

constexpr u8 ISR_PRX = 0x01;
constexpr u8 ISR_PTX = 0x02;
constexpr u8 ISR_RDC = 0x40;

constexpr u8 RING_START = 0x46;
constexpr u8 RING_STOP = 0x80;
constexpr u8 TX_PAGE = 0x40;

struct Ne2000 {
    u16 base;
    u8 mac[6];
    u8 next_page;
    Link link;
};

Ne2000 g_ne2000;

u32 pci_read32(u8 bus, u8 device, u8 function, u8 offset)
{
    const u32 address = 0x80000000U | (static_cast<u32>(bus) << 16) |
                        (static_cast<u32>(device) << 11) |
                        (static_cast<u32>(function) << 8) | (offset & 0xFCU);
    io_outl(PCI_CONFIG_ADDRESS, address);
    return io_inl(PCI_CONFIG_DATA);
}

void pci_write32(u8 bus, u8 device, u8 function, u8 offset, u32 value)
{
    const u32 address = 0x80000000U | (static_cast<u32>(bus) << 16) |
                        (static_cast<u32>(device) << 11) |
                        (static_cast<u32>(function) << 8) | (offset & 0xFCU);
    io_outl(PCI_CONFIG_ADDRESS, address);
    io_outl(PCI_CONFIG_DATA, value);
}

void delay()
{
    for (u32 index = 0; index < 10000; ++index) {
        (void)io_inb(0x80);
    }
}

u8 read_register(u16 base, u16 reg)
{
    return io_inb(static_cast<u16>(base + reg));
}

void write_register(u16 base, u16 reg, u8 value)
{
    io_outb(static_cast<u16>(base + reg), value);
}

u8 read_current_page(u16 base)
{
    write_register(base, NE_CR, CR_PAGE1 | CR_STA | CR_NODMA);
    const u8 current = read_register(base, NE_CURR);
    write_register(base, NE_CR, CR_STA | CR_NODMA);
    return current;
}

void remote_write(u16 base, u16 address, const u8* data, usize bytes)
{
    write_register(base, NE_ISR, ISR_RDC);
    write_register(base, NE_RSAR0, static_cast<u8>(address & 0xFF));
    write_register(base, NE_RSAR1, static_cast<u8>(address >> 8));
    write_register(base, NE_RBCR0, static_cast<u8>(bytes & 0xFF));
    write_register(base, NE_RBCR1, static_cast<u8>((bytes >> 8) & 0xFF));
    write_register(base, NE_CR, CR_RD1 | CR_STA);
    for (usize index = 0; index + 1 < bytes; index += 2) {
        const u16 word = static_cast<u16>(data[index]) |
                         (static_cast<u16>(data[index + 1]) << 8);
        io_outw(static_cast<u16>(base + NE_DATA), word);
    }
    for (u32 spin = 0; spin < 100000; ++spin) {
        if ((read_register(base, NE_ISR) & ISR_RDC) != 0) {
            write_register(base, NE_ISR, ISR_RDC);
            break;
        }
        cpu_pause();
    }
}

void remote_read(u16 base, u16 address, u8* data, usize bytes)
{
    write_register(base, NE_ISR, ISR_RDC);
    write_register(base, NE_RSAR0, static_cast<u8>(address & 0xFF));
    write_register(base, NE_RSAR1, static_cast<u8>(address >> 8));
    const usize aligned = (bytes + 1) & ~static_cast<usize>(1);
    write_register(base, NE_RBCR0, static_cast<u8>(aligned & 0xFF));
    write_register(base, NE_RBCR1, static_cast<u8>((aligned >> 8) & 0xFF));
    write_register(base, NE_CR, CR_RD0 | CR_STA);
    for (usize index = 0; index + 1 < aligned; index += 2) {
        const u16 word = io_inw(static_cast<u16>(base + NE_DATA));
        if (index < bytes) {
            data[index] = static_cast<u8>(word & 0xFF);
        }
        if (index + 1 < bytes) {
            data[index + 1] = static_cast<u8>(word >> 8);
        }
    }
    for (u32 spin = 0; spin < 100000; ++spin) {
        if ((read_register(base, NE_ISR) & ISR_RDC) != 0) {
            write_register(base, NE_ISR, ISR_RDC);
            break;
        }
        cpu_pause();
    }
}

bool transmit_frame(Link* link, const void* data, usize bytes)
{
    auto* device = static_cast<Ne2000*>(link->context);
    if (device == nullptr || bytes == 0 || bytes > 1500) {
        return false;
    }
    u8 frame[1516];
    memcpy(frame, data, bytes);
    usize padded = bytes;
    if (padded < 60) {
        while (padded < 60) {
            frame[padded++] = 0;
        }
    }
    if ((padded & 1) != 0) {
        frame[padded++] = 0;
    }
    remote_write(device->base, static_cast<u16>(TX_PAGE << 8), frame, padded);
    write_register(device->base, NE_TPSR, TX_PAGE);
    write_register(device->base, NE_TBCR0, static_cast<u8>(padded & 0xFF));
    write_register(device->base, NE_TBCR1,
                   static_cast<u8>((padded >> 8) & 0xFF));
    write_register(device->base, NE_ISR, ISR_PTX);
    write_register(device->base, NE_CR, CR_STA | CR_TXP);
    for (u32 spin = 0; spin < 1000000; ++spin) {
        if ((read_register(device->base, NE_ISR) & ISR_PTX) != 0) {
            write_register(device->base, NE_ISR, ISR_PTX);
            return true;
        }
        cpu_pause();
    }
    return false;
}

usize receive_frame(Link* link, void* data, usize capacity)
{
    auto* device = static_cast<Ne2000*>(link->context);
    if (device == nullptr || data == nullptr || capacity == 0) {
        return 0;
    }
    const u16 base = device->base;
    if ((read_register(base, NE_ISR) & ISR_PRX) == 0) {
        return 0;
    }
    u8 page = device->next_page;
    if (page < RING_START || page >= RING_STOP) {
        page = RING_START;
    }
    const u8 current = read_current_page(base);
    if (page == current) {
        write_register(base, NE_ISR, ISR_PRX);
        return 0;
    }

    u8 header[4];
    remote_read(base, static_cast<u16>(page << 8), header, sizeof(header));
    const u8 next = header[1];
    const u16 count = static_cast<u16>(header[2]) |
                      (static_cast<u16>(header[3]) << 8);
    if (next < RING_START || next > RING_STOP || count < 4 ||
        count > 0x1000) {
        device->next_page = RING_START;
        write_register(base, NE_BNRY, RING_START);
        write_register(base, NE_ISR, ISR_PRX);
        return 0;
    }

    const usize frame_bytes = count - 4;
    usize copied = frame_bytes;
    if (copied > capacity) {
        copied = capacity;
    }
    copied = (copied + 1) & ~static_cast<usize>(1);
    if (copied > frame_bytes) {
        copied = frame_bytes;
    }
    u8* output = static_cast<u8*>(data);
    remote_read(base, static_cast<u16>((page << 8) + 4), output, copied);

    device->next_page = next >= RING_STOP ? RING_START : next;
    u8 new_boundary = static_cast<u8>(device->next_page - 1);
    if (device->next_page == RING_START) {
        new_boundary = static_cast<u8>(RING_STOP - 1);
    }
    write_register(base, NE_BNRY, new_boundary);
    write_register(base, NE_ISR, ISR_PRX);
    return copied;
}

bool reset_device(Ne2000& device, const u8 mac[6])
{
    const u16 base = device.base;
    write_register(base, NE_RESET, 0x00);
    (void)read_register(base, NE_RESET);
    delay();
    write_register(base, NE_CR, CR_STP | CR_NODMA);
    delay();
    write_register(base, NE_ISR, 0xFF);
    write_register(base, NE_DCR, 0x49);
    write_register(base, NE_IMR, 0x00);
    write_register(base, NE_RCR, 0x04);
    write_register(base, NE_TCR, 0x02);

    write_register(base, NE_CR, CR_PAGE1 | CR_STP | CR_NODMA);
    for (u16 index = 0; index < 6; ++index) {
        write_register(base, static_cast<u16>(NE_PAR0 + index), mac[index]);
    }
    for (u16 index = 0; index < 8; ++index) {
        write_register(base, static_cast<u16>(0x08 + index), 0x00);
    }
    write_register(base, NE_CURR, RING_START);

    write_register(base, NE_CR, CR_STP | CR_NODMA);
    write_register(base, NE_PSTART, RING_START);
    write_register(base, NE_PSTOP, RING_STOP);
    write_register(base, NE_BNRY, RING_START);
    write_register(base, NE_TPSR, TX_PAGE);
    write_register(base, NE_RCR, 0x14);
    write_register(base, NE_TCR, 0x02);
    write_register(base, NE_DCR, 0x49);
    write_register(base, NE_IMR, 0x00);
    write_register(base, NE_ISR, 0xFF);
    write_register(base, NE_CR, CR_STA | CR_NODMA);

    for (u32 spin = 0; spin < 100000; ++spin) {
        if ((read_register(base, NE_CR) & CR_STA) != 0) {
            return true;
        }
        cpu_pause();
    }
    return true;
}

bool find_device(u16& base)
{
    for (u32 bus = 0; bus < 256; ++bus) {
        for (u32 slot = 0; slot < 32; ++slot) {
            for (u32 function = 0; function < 8; ++function) {
                const u32 identifier = pci_read32(static_cast<u8>(bus),
                                                   static_cast<u8>(slot),
                                                   static_cast<u8>(function), 0);
                const u16 vendor = static_cast<u16>(identifier & 0xFFFF);
                if (vendor == 0xFFFF) {
                    if (function == 0) {
                        break;
                    }
                    continue;
                }
                const u16 device = static_cast<u16>(identifier >> 16);
                if (vendor != 0x10EC || device != 0x8029) {
                    continue;
                }
                const u32 bar = pci_read32(static_cast<u8>(bus),
                                           static_cast<u8>(slot),
                                           static_cast<u8>(function), 0x10);
                if ((bar & 0x01U) == 0) {
                    continue;
                }
                const u32 command = pci_read32(static_cast<u8>(bus),
                                               static_cast<u8>(slot),
                                               static_cast<u8>(function), 0x04);
                pci_write32(static_cast<u8>(bus), static_cast<u8>(slot),
                            static_cast<u8>(function), 0x04,
                            command | 0x01U);
                base = static_cast<u16>(bar & 0xFFFCU);
                return true;
            }
        }
    }
    return false;
}

} // namespace

void platform_initialize()
{
    u16 base = 0;
    if (!find_device(base)) {
        return;
    }

    const u8 mac[6] = {0x52, 0x54, 0x00, 0x12, 0x34, 0x56};
    g_ne2000.base = base;
    g_ne2000.next_page = RING_START;
    memcpy(g_ne2000.mac, mac, 6);
    if (!reset_device(g_ne2000, mac)) {
        return;
    }

    const char* name = "ne0";
    usize index = 0;
    while (name[index] != '\0' && index + 1 < sizeof(g_ne2000.link.name)) {
        g_ne2000.link.name[index] = name[index];
        ++index;
    }
    g_ne2000.link.name[index] = '\0';
    memcpy(g_ne2000.link.mac, mac, 6);
    g_ne2000.link.mtu = 1500;
    g_ne2000.link.up = true;
    g_ne2000.link.context = &g_ne2000;
    g_ne2000.link.transmit = transmit_frame;
    g_ne2000.link.receive = receive_frame;

    (void)register_link(&g_ne2000.link);
}

} // namespace net
} // namespace cu
