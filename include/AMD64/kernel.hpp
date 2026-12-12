#pragma once

#include "AMD64/bootinfo.hpp"

extern "C" [[noreturn]] void kernel_main(cu::BootInfo*);
