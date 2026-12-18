#include "bootinfo.hpp"
#include "dtb.hpp"
#include "lib.hpp"
#include "serial.hpp"
#include "types.hpp"

extern "C" {
extern cu::u8 __kernel_image_start[];
extern cu::u8 __kernel_image_end[];
extern char vector_table[];
}

namespace {

using namespace cu;

constexpr u64 DESC_TABLE = 0x3;
constexpr u64 DESC_BLOCK = 0x1;
constexpr u64 ATTR_AF = 1ULL << 10;
constexpr u64 ATTR_SH_INNER = 3ULL << 8;
constexpr u64 ATTR_NORMAL = 0ULL << 2;
constexpr u64 ATTR_DEVICE = 1ULL << 2;
constexpr u64 ATTR_NO_EXEC = (1ULL << 53) | (1ULL << 54);

constexpr u64 TCR_T0SZ = 16ULL;
constexpr u64 TCR_IRGN0_WB = 1ULL << 8;
constexpr u64 TCR_ORGN0_WB = 1ULL << 10;
constexpr u64 TCR_SH0_INNER = 3ULL << 12;
constexpr u64 TCR_TG0_4K = 0ULL << 14;
constexpr u64 TCR_T1SZ = 16ULL << 16;
constexpr u64 TCR_EPD1 = 1ULL << 23;
constexpr u64 TCR_IRGN1_WB = 1ULL << 24;
constexpr u64 TCR_ORGN1_WB = 1ULL << 26;
constexpr u64 TCR_SH1_INNER = 3ULL << 28;
constexpr u64 TCR_TG1_4K = 2ULL << 30;
constexpr u64 TCR_IPS_40BIT = 2ULL << 32;
constexpr u64 TCR_AS = 1ULL << 36;

constexpr u32 MAX_MAP_ENTRIES = 64;
constexpr u64 FALLBACK_RAM_BASE = 0x40000000ULL;
constexpr u64 FALLBACK_RAM_BYTES = 256ULL * 1024 * 1024;

alignas(4096) u64 g_level0[512];
alignas(4096) u64 g_level1[512];
MemoryMapEntry g_entries[MAX_MAP_ENTRIES];
BootInfo g_boot_info;

void enable_mmu()
{
    // Level 1 blocks: 0..1 GiB is the peripheral window, the rest is RAM.
    g_level1[0] = DESC_BLOCK | ATTR_DEVICE | ATTR_AF | ATTR_NO_EXEC;
    for (u32 index = 1; index < 4; ++index) {
        g_level1[index] = (static_cast<u64>(index) << 30) | DESC_BLOCK |
                          ATTR_NORMAL | ATTR_SH_INNER | ATTR_AF;
    }
    g_level0[0] = reinterpret_cast<uptr>(g_level1) | DESC_TABLE;

    const u64 tcr = TCR_T0SZ | TCR_IRGN0_WB | TCR_ORGN0_WB | TCR_SH0_INNER |
                    TCR_TG0_4K | TCR_T1SZ | TCR_EPD1 | TCR_IRGN1_WB |
                    TCR_ORGN1_WB | TCR_SH1_INNER | TCR_TG1_4K |
                    TCR_IPS_40BIT | TCR_AS;

    asm volatile("msr mair_el1, %0" ::"r"(0xFFULL));
    asm volatile("msr tcr_el1, %0" ::"r"(tcr));
    asm volatile("msr ttbr0_el1, %0"
                 ::"r"(reinterpret_cast<uptr>(g_level0)));
    asm volatile("msr ttbr1_el1, %0" ::"r"(0ULL));
    asm volatile("dsb sy" ::: "memory");
    asm volatile("isb");

    u64 sctlr = 0;
    asm volatile("mrs %0, sctlr_el1" : "=r"(sctlr));
    sctlr |= (1ULL << 0) | (1ULL << 2) | (1ULL << 12);
    sctlr &= ~(1ULL << 1);
    asm volatile("msr sctlr_el1, %0" ::"r"(sctlr));
    asm volatile("isb");

    asm volatile("msr vbar_el1, %0"
                 ::"r"(reinterpret_cast<uptr>(vector_table)));
    asm volatile("isb");
}

void fill_boot_info(void* device_tree)
{
    memset(&g_boot_info, 0, sizeof(g_boot_info));
    u32 count = 0;
    if (!dtb::parse(device_tree, g_boot_info, g_entries, MAX_MAP_ENTRIES,
                    count)) {
        count = 0;
        g_entries[count].base = FALLBACK_RAM_BASE;
        g_entries[count].length = FALLBACK_RAM_BYTES;
        g_entries[count].type = MEMORY_TYPE_USABLE;
        g_entries[count].acpi_extended_attributes = 0;
        ++count;
    }

    g_boot_info.magic = BOOTINFO_MAGIC;
    g_boot_info.version = BOOTINFO_VERSION;
    g_boot_info.memory_map_address = reinterpret_cast<uptr>(g_entries);
    g_boot_info.memory_map_count = count;
    g_boot_info.boot_drive = 0;
    g_boot_info.kernel_physical_address = KERNEL_ENTRY_VIRTUAL;
    g_boot_info.kernel_image_size =
        reinterpret_cast<uptr>(__kernel_image_end) -
        reinterpret_cast<uptr>(__kernel_image_start);
    g_boot_info.higher_half_base = HIGHER_HALF_BASE;
}

} // namespace

extern "C" cu::BootInfo* aarch64_early_main(void* device_tree)
{
    // The UEFI loader installs its own identity tables and passes a BootInfo
    // record instead of a device tree.  Keep one kernel entry for both
    // firmware paths; only the handoff payload differs.
    if (device_tree != nullptr &&
        *reinterpret_cast<const cu::u32*>(device_tree) ==
            cu::BOOTINFO_MAGIC) {
        asm volatile("msr vbar_el1, %0"
                     ::"r"(reinterpret_cast<cu::uptr>(vector_table)));
        asm volatile("isb");
        cu::dtb::mark_external_handoff();
        cu::serial::initialize();
        return static_cast<cu::BootInfo*>(device_tree);
    }

    enable_mmu();
    cu::serial::initialize();
    fill_boot_info(device_tree);
    return &g_boot_info;
}
