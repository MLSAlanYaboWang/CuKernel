#pragma once

#include "types.hpp"

namespace cu {
namespace sha256 {

constexpr usize DIGEST_SIZE = 32;

// Computes SHA-256 over [data, data + size). The output buffer must hold 32
// bytes. The implementation is freestanding and endian-neutral.
void hash(const void* data, usize size, u8* output);

} // namespace sha256
} // namespace cu
