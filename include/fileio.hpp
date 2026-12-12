#pragma once

#include "types.hpp"

namespace cu {
namespace fileio {

// Whole-file helpers on the mounted FAT32 volumes.
bool read(const char* path, void* buffer, usize capacity, usize& size);
bool write(const char* path, const void* buffer, usize size, u32 flags);

constexpr u32 WRITE_TRUNCATE = 0;
constexpr u32 WRITE_APPEND = 1;

} // namespace fileio
} // namespace cu
