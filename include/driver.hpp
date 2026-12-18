#pragma once

#include "types.hpp"

// CuDriver v1 — driver package registry.  A `.cudv` MXA container carries a
// description, a driver.tab, and one binary image per architecture.  The
// kernel records every package it finds; platform-specific activation is a
// later milestone, so load() currently validates and reports "unsupported".
namespace cu {
namespace driver {

constexpr u32 MAX_DRIVERS = 16;
constexpr usize MAX_NAME = 48;
constexpr usize MAX_VERSION = 24;
constexpr usize MAX_DESCRIPTION = 96;

// Info.flags
constexpr u32 FLAG_VALIDATED = 1;
constexpr u32 FLAG_PRESENT = 2;
constexpr u32 FLAG_LOADED = 4;

struct Info {
    char name[MAX_NAME];
    char version[MAX_VERSION];
    char description[MAX_DESCRIPTION];
    u32 arch; // 1 x86_64, 2 aarch64, 0 any
    u64 payload_size;
    u32 flags; // FLAG_* bits
};

bool initialize();

// Scans /system/drivers, /disk1/system/drivers, and /disk1/drivers, then
// returns the number of valid CuDv packages recorded.
u32 scan();

u32 count();
bool info(u32 index, Info& out);
bool find(const char* name, Info& out);

// Marks a validated package with a payload for this architecture as loaded.
// Platform-specific binding is a later milestone; the registry state and
// unload path are implemented now.
bool load(const char* name);
bool unload(const char* name);

const char* last_error();

} // namespace driver
} // namespace cu
