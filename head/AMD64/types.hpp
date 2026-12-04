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

constexpr u64 HIGHER_HALF_BASE = 0xFFFFFFFF80000000ULL;
constexpr u64 KERNEL_PHYSICAL_BASE = 0x00100000ULL;
constexpr u64 KERNEL_ENTRY_VIRTUAL = HIGHER_HALF_BASE + KERNEL_PHYSICAL_BASE;

constexpr usize PAGE_SIZE = 4096;
constexpr usize TWO_MIB = 0x200000;

// The frame allocator manages this much physical memory (the stage-2 map
// covers exactly 1 GiB) and starts searching at 1 MiB.
constexpr u64 MEMORY_MANAGED_LIMIT = 1ULL * 1024 * 1024 * 1024;
constexpr usize FIRST_FREE_FRAME_HINT = 0x00000100;

} // namespace cu
