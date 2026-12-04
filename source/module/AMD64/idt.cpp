#include "AMD64/gdt.hpp"
#include "AMD64/idt.hpp"
#include "AMD64/interrupts.hpp"
#include "AMD64/lib.hpp"
#include "AMD64/types.hpp"

extern "C" {
void idt_load(const cu::idt::IdtPointer* pointer);
void syscall_stub();
extern cu::u64 interrupt_stub_table[48];
}

namespace cu {
namespace idt {

namespace {

struct IdtEntry {
    u16 offset_low;
    u16 selector;
    u8 ist;
    u8 attributes;
    u16 offset_middle;
    u32 offset_high;
    u32 reserved;
} __attribute__((packed));

static_assert(sizeof(IdtEntry) == 16, "IDT gate layout is incorrect");

alignas(16) IdtEntry g_entries[ENTRY_COUNT];
IdtPointer g_pointer;

} // namespace

void initialize()
{
    memset(g_entries, 0, sizeof(g_entries));

    for (u32 vector = 0; vector < 48; ++vector) {
        u8 ist = 0;
        if (vector == 8) {
            // Double faults get a dedicated stack so a stack fault cannot
            // recursively destroy the normal kernel stack.
            ist = 1;
        }
        set_gate(static_cast<u8>(vector), interrupt_stub_table[vector],
                 gdt::KERNEL_CODE_SELECTOR, 0x8E, ist);
    }

    // int 0x80 is the CuEx user-mode syscall gate. DPL 3 makes it reachable
    // from ring 3; it uses the TSS rsp0 stack like every other interrupt.
    set_gate(0x80, reinterpret_cast<u64>(&syscall_stub),
             gdt::KERNEL_CODE_SELECTOR, 0xEE, 0);

    g_pointer.limit = static_cast<u16>(sizeof(g_entries) - 1);
    g_pointer.base = reinterpret_cast<u64>(g_entries);
    idt_load(&g_pointer);
}

void set_gate(u8 vector, u64 handler, u16 code_selector, u8 attributes, u8 ist)
{
    IdtEntry& entry = g_entries[vector];
    entry.offset_low = static_cast<u16>(handler & 0xFFFF);
    entry.selector = code_selector;
    entry.ist = static_cast<u8>(ist & 0x07);
    entry.attributes = attributes;
    entry.offset_middle = static_cast<u16>((handler >> 16) & 0xFFFF);
    entry.offset_high = static_cast<u32>((handler >> 32) & 0xFFFFFFFF);
    entry.reserved = 0;
}

} // namespace idt
} // namespace cu
