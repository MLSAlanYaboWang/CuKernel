#include "AMD64/gdt.hpp"
#include "AMD64/lib.hpp"
#include "AMD64/types.hpp"

extern "C" void gdt_flush(const cu::gdt::GdtPointer* pointer);

namespace cu {
namespace gdt {

namespace {

constexpr usize GDT_ENTRY_COUNT = 7;
constexpr usize KERNEL_STACK_SIZE = 16384;
constexpr usize DOUBLE_FAULT_STACK_SIZE = 8192;

struct Tss {
    u32 reserved0;
    u64 rsp0;
    u64 rsp1;
    u64 rsp2;
    u64 reserved1;
    u64 ist[7];
    u64 reserved2;
    u16 reserved3;
    u16 iomap_base;
} __attribute__((packed));

static_assert(sizeof(Tss) == 104, "64-bit TSS layout is incorrect");

alignas(8) u64 g_entries[GDT_ENTRY_COUNT];
GdtPointer g_pointer;
Tss g_tss;
alignas(16) u8 g_kernel_stack[KERNEL_STACK_SIZE];
alignas(16) u8 g_double_fault_stack[DOUBLE_FAULT_STACK_SIZE];

u64 make_descriptor(u64 base, u32 limit, u8 access, u8 flags)
{
    u64 descriptor = 0;
    descriptor |= static_cast<u64>(limit & 0xFFFF);
    descriptor |= (base & 0x00FFFFFFULL) << 16;
    descriptor |= static_cast<u64>(access) << 40;
    descriptor |= static_cast<u64>((limit >> 16) & 0x0F) << 48;
    descriptor |= static_cast<u64>(flags & 0xF0) << 48;
    descriptor |= ((base >> 24) & 0xFFULL) << 56;
    return descriptor;
}

} // namespace

void initialize()
{
    memset(g_entries, 0, sizeof(g_entries));
    memset(&g_tss, 0, sizeof(g_tss));

    g_tss.rsp0 = reinterpret_cast<u64>(g_kernel_stack + KERNEL_STACK_SIZE);
    g_tss.ist[0] =
        reinterpret_cast<u64>(g_double_fault_stack + DOUBLE_FAULT_STACK_SIZE);
    g_tss.iomap_base = static_cast<u16>(sizeof(Tss));

    g_entries[1] = make_descriptor(0, 0xFFFFF, 0x9A, 0xA0); // 64-bit kernel code
    g_entries[2] = make_descriptor(0, 0xFFFFF, 0x92, 0xC0); // kernel data
    g_entries[3] = make_descriptor(0, 0x00000, 0xFA, 0xA0); // 64-bit user code
    g_entries[4] = make_descriptor(0, 0xFFFFF, 0xF2, 0xC0); // user data
    g_entries[5] = make_descriptor(reinterpret_cast<u64>(&g_tss), sizeof(Tss) - 1,
                                   0x89, 0x00); // available 64-bit TSS
    g_entries[6] = reinterpret_cast<u64>(&g_tss) >> 32;

    g_pointer.limit = static_cast<u16>(sizeof(g_entries) - 1);
    g_pointer.base = reinterpret_cast<u64>(g_entries);

    gdt_flush(&g_pointer);
}

u64 kernel_stack_top()
{
    return reinterpret_cast<u64>(g_kernel_stack + KERNEL_STACK_SIZE);
}

u64 double_fault_stack_top()
{
    return reinterpret_cast<u64>(g_double_fault_stack + DOUBLE_FAULT_STACK_SIZE);
}

} // namespace gdt
} // namespace cu
