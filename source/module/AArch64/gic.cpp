#include "gic.hpp"
#include "types.hpp"

namespace cu {
namespace gic {

namespace {

constexpr u32 DIST_CTLR = 0x000;
constexpr u32 DIST_IIDR = 0x008;
constexpr u32 DIST_IGROUPR = 0x080;
constexpr u32 DIST_ISENABLER = 0x100;
constexpr u32 DIST_ICENABLER = 0x180;
constexpr u32 DIST_IPRIORITYR = 0x400;
constexpr u32 DIST_ITARGETSR = 0x800;

constexpr u32 CPU_CTLR = 0x000;
constexpr u32 CPU_PMR = 0x004;
constexpr u32 CPU_IAR = 0x00C;
constexpr u32 CPU_EOIR = 0x010;

u32 read32(uptr base, u32 offset)
{
    return *reinterpret_cast<volatile u32*>(base + offset);
}

void write32(uptr base, u32 offset, u32 value)
{
    *reinterpret_cast<volatile u32*>(base + offset) = value;
}

} // namespace

bool initialize()
{
    // An unimplemented or absent GIC reads back zero or all ones.
    const u32 identifier = read32(DISTRIBUTOR_BASE, DIST_IIDR);
    if (identifier == 0 || identifier == 0xFFFFFFFFU) {
        return false;
    }

    write32(DISTRIBUTOR_BASE, DIST_CTLR, 0);

    for (u32 index = 0; index < 32; ++index) {
        write32(DISTRIBUTOR_BASE, DIST_ICENABLER + index * 4, 0xFFFFFFFFU);
    }
    for (u32 index = 0; index < 32; ++index) {
        write32(DISTRIBUTOR_BASE, DIST_IGROUPR + index * 4, 0);
    }
    for (u32 index = 0; index < 256; ++index) {
        write32(DISTRIBUTOR_BASE, DIST_IPRIORITYR + index * 4, 0xA0A0A0A0U);
    }
    for (u32 index = 0; index < 256; ++index) {
        write32(DISTRIBUTOR_BASE, DIST_ITARGETSR + index * 4, 0x01010101U);
    }

    write32(CPU_INTERFACE_BASE, CPU_PMR, 0xFF);
    write32(CPU_INTERFACE_BASE, CPU_CTLR, 1);
    write32(DISTRIBUTOR_BASE, DIST_CTLR, 1);
    asm volatile("dsb sy; isb" ::: "memory");
    return true;
}

u32 acknowledge()
{
    return read32(CPU_INTERFACE_BASE, CPU_IAR);
}

void end(u32 interrupt)
{
    write32(CPU_INTERFACE_BASE, CPU_EOIR, interrupt);
    asm volatile("dsb sy" ::: "memory");
}

void enable(u32 interrupt)
{
    write32(DISTRIBUTOR_BASE, DIST_ISENABLER + (interrupt / 32) * 4,
            1U << (interrupt % 32));
    asm volatile("dsb sy; isb" ::: "memory");
}

void disable(u32 interrupt)
{
    write32(DISTRIBUTOR_BASE, DIST_ICENABLER + (interrupt / 32) * 4,
            1U << (interrupt % 32));
    asm volatile("dsb sy; isb" ::: "memory");
}

} // namespace gic
} // namespace cu
