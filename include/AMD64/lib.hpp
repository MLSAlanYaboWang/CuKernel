#pragma once

#include "AMD64/types.hpp"

// The freestanding compiler may emit calls to these routines for aggregate
// copies, clears, and comparisons. They use the C ABI deliberately.
extern "C" {

void* memset(void*, int, cu::usize);
void* memcpy(void*, const void*, cu::usize);
void* memmove(void*, const void*, cu::usize);
int memcmp(const void*, const void*, cu::usize);
cu::usize strlen(const char*);
int strcmp(const char*, const char*);
int strncmp(const char*, const char*, cu::usize);

} // extern "C"
