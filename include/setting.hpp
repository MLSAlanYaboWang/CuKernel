#pragma once

#include "types.hpp"

namespace cu {
namespace setting {

// Line-oriented KEY=VALUE store at /disk1/system/settings.cfg.
bool get(const char* key, char* output, usize capacity);
bool set(const char* key, const char* value);

} // namespace setting
} // namespace cu
