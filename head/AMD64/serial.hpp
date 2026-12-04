#pragma once

#include "AMD64/types.hpp"

namespace cu {
namespace serial {

void initialize();
bool is_ready();
void put(char);
void write(const char*);
bool poll(char&);

} // namespace serial
} // namespace cu
