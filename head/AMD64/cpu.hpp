#pragma once

#include "AMD64/types.hpp"

// CPU primitives are implemented in source/module/cpu.asm.
extern "C" {

void cpu_cli();
void cpu_sti();
void cpu_halt();
[[noreturn]] void cpu_halt_forever();
[[noreturn]] void cpu_triple_fault();
[[noreturn]] void cpu_reboot();
[[noreturn]] void cpu_shutdown();
void cpu_pause();

cu::u64 cpu_read_cr2();
cu::u64 cpu_read_cr3();
bool cpu_enable_nx();
void cpu_write_cr3(cu::u64);
void cpu_invlpg(cu::u64);

cu::u64 cpu_save_flags();
void cpu_restore_flags(cu::u64);

// Top of the stack installed by the kernel entry stub, used by diagnostics.
cu::u64 cpu_idle_stack_top();

} // extern "C"
