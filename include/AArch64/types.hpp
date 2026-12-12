#pragma once

namespace cu {

using u8 = unsigned char;
using u16 = unsigned short;
using u32 = unsigned int;
using u64 = unsigned long long;
using i8 = signed char;
using i16 = short;
using i32 = int;
using i64 = long long;
using usize = __SIZE_TYPE__;
using isize = __PTRDIFF_TYPE__;
using uptr = __UINTPTR_TYPE__;
using va_list = __builtin_va_list;

static_assert(sizeof(u8) == 1, "u8 must be 8 bits");
static_assert(sizeof(u16) == 2, "u16 must be 16 bits");
static_assert(sizeof(u32) == 4, "u32 must be 32 bits");
static_assert(sizeof(u64) == 8, "u64 must be 64 bits");
static_assert(sizeof(usize) == 8, "CuKernel targets LP64");
static_assert(sizeof(uptr) == 8, "CuKernel targets 64-bit pointers");

// The AArch64 port runs from an identity map. The higher-half constant is
// still published through the loader ABI and marks the top-half window the
// kernel uses for the heap.
constexpr u64 HIGHER_HALF_BASE = 0xFFFF000000000000ULL;
// QEMU loads the Image at 0x40080000 and jumps to image base + text_offset,
// where text_offset is 0x80000. The kernel therefore executes at 0x40100000.
constexpr u64 KERNEL_PHYSICAL_BASE = 0x0000000040100000ULL;
constexpr u64 KERNEL_ENTRY_VIRTUAL = KERNEL_PHYSICAL_BASE;

constexpr usize PAGE_SIZE = 4096;
constexpr usize TWO_MIB = 0x200000;

// The early identity map covers the first 4 GiB, and the frame allocator
// manages the same window. QEMU virt puts RAM at 0x40000000, so the first
// free frame is above it.
constexpr u64 MEMORY_MANAGED_LIMIT = 4ULL * 1024 * 1024 * 1024;
constexpr usize FIRST_FREE_FRAME_HINT = 0x00040000;

} // namespace cu
