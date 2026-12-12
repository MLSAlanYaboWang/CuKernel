#pragma once

#include "AMD64/types.hpp"

// Port I/O lives in source/module/io.asm. These are C symbols so the assembly
// and C++ sides agree without compiler-specific name mangling.
extern "C" {

cu::u8 io_inb(cu::u16);
cu::u16 io_inw(cu::u16);
cu::u32 io_inl(cu::u16);
void io_outb(cu::u16, cu::u8);
void io_outw(cu::u16, cu::u16);
void io_outl(cu::u16, cu::u32);
void io_wait();

} // extern "C"
