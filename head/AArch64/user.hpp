#pragma once

#include "AArch64/types.hpp"

namespace cu {
namespace user {

// User mode is not implemented on AArch64 yet.
bool run(const char* path);

} // namespace user
} // namespace cu
