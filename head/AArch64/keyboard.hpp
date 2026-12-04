#pragma once

namespace cu {
namespace keyboard {

// There is no PS/2 controller on the QEMU virt platform. The shell reads
// input from the PL011 instead, and this stub keeps the shared shell code
// architecture-neutral.
void initialize();
bool poll(char&);

} // namespace keyboard
} // namespace cu
