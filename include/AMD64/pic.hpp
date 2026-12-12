#pragma once

#include "AMD64/types.hpp"

namespace cu {
namespace pic {

constexpr u8 IRQ_TIMER = 0;
constexpr u8 IRQ_KEYBOARD = 1;
constexpr u8 IRQ_MOUSE = 12;

void initialize();
void mask(u8);
void unmask(u8);
void send_eoi(u8);
bool is_spurious(u8);

} // namespace pic
} // namespace cu
