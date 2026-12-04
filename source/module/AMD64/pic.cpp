#include "AMD64/io.hpp"
#include "AMD64/pic.hpp"
#include "AMD64/types.hpp"

namespace cu {
namespace pic {

namespace {

constexpr u16 MASTER_COMMAND = 0x20;
constexpr u16 MASTER_DATA = 0x21;
constexpr u16 SLAVE_COMMAND = 0xA0;
constexpr u16 SLAVE_DATA = 0xA1;

constexpr u8 ICW1_INITIALIZE = 0x11;
constexpr u8 ICW4_8086 = 0x01;
constexpr u8 END_OF_INTERRUPT = 0x20;
constexpr u8 REMAP_OFFSET_MASTER = 0x20;
constexpr u8 REMAP_OFFSET_SLAVE = 0x28;

u8 g_master_mask = 0xFF;
u8 g_slave_mask = 0xFF;

void write_masks()
{
    io_outb(MASTER_DATA, g_master_mask);
    io_outb(SLAVE_DATA, g_slave_mask);
}

} // namespace

void initialize()
{
    io_outb(MASTER_COMMAND, ICW1_INITIALIZE);
    io_wait();
    io_outb(SLAVE_COMMAND, ICW1_INITIALIZE);
    io_wait();

    io_outb(MASTER_DATA, REMAP_OFFSET_MASTER);
    io_wait();
    io_outb(SLAVE_DATA, REMAP_OFFSET_SLAVE);
    io_wait();

    io_outb(MASTER_DATA, 0x04); // Slave is attached to IRQ2.
    io_wait();
    io_outb(SLAVE_DATA, 0x02); // Cascade identity.
    io_wait();

    io_outb(MASTER_DATA, ICW4_8086);
    io_wait();
    io_outb(SLAVE_DATA, ICW4_8086);
    io_wait();

    g_master_mask = 0xFF;
    g_slave_mask = 0xFF;
    write_masks();
}

void mask(u8 irq)
{
    if (irq >= 16) {
        return;
    }
    if (irq < 8) {
        g_master_mask |= static_cast<u8>(1U << irq);
    } else {
        g_slave_mask |= static_cast<u8>(1U << (irq - 8));
    }
    write_masks();
}

void unmask(u8 irq)
{
    if (irq >= 16) {
        return;
    }
    if (irq < 8) {
        g_master_mask &= static_cast<u8>(~(1U << irq));
    } else {
        g_slave_mask &= static_cast<u8>(~(1U << (irq - 8)));
        g_master_mask &= static_cast<u8>(~(1U << 2)); // Cascade line.
    }
    write_masks();
}

void send_eoi(u8 irq)
{
    if (irq >= 8) {
        io_outb(SLAVE_COMMAND, END_OF_INTERRUPT);
    }
    io_outb(MASTER_COMMAND, END_OF_INTERRUPT);
}

bool is_spurious(u8 irq)
{
    if (irq == 7) {
        io_outb(MASTER_COMMAND, 0x0B);
        return (io_inb(MASTER_COMMAND) & 0x80) == 0;
    }
    if (irq == 15) {
        io_outb(SLAVE_COMMAND, 0x0B);
        if ((io_inb(SLAVE_COMMAND) & 0x80) == 0) {
            // A spurious slave IRQ still requires an EOI to the master.
            io_outb(MASTER_COMMAND, END_OF_INTERRUPT);
            return true;
        }
    }
    return false;
}

} // namespace pic
} // namespace cu
