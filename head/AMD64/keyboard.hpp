#pragma once

#include "AMD64/types.hpp"

namespace cu {
namespace keyboard {

void initialize();
void handle_interrupt();
bool poll(char&);
bool shift_down();
bool caps_lock();

} // namespace keyboard
} // namespace cu
