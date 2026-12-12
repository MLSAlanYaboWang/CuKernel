#pragma once

#include "bootinfo.hpp"

extern "C" [[noreturn]] void kernel_main(cu::BootInfo*);
