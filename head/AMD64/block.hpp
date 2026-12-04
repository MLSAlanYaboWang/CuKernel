#pragma once

#include "AMD64/bootinfo.hpp"
#include "AMD64/types.hpp"

namespace cu {
namespace block {

constexpr u32 SECTOR_SIZE = 512;
constexpr u32 MAX_DEVICES = 16;

struct Device {
    const char* name;
    u64 sector_count;
    u32 sector_size;
    bool boot;
    bool writable;
    void* context;
    bool (*read)(Device*, u64, u32, void*);
    bool (*write)(Device*, u64, u32, const void*);
};

// Probes IDE PIO and AHCI devices. Devices containing the stage-1 boot string
// are marked boot and are never selected as the data disk.
void initialize(const BootInfo&);

u32 count();
Device* device(u32);

// Non-boot block devices, in probe order. disk index 0 is /disk1, index 1 is
// /disk2, and so on.
u32 data_device_count();
Device* data_device(u32 index);

// First non-boot block device, used as /disk1.
Device* data_device();

// Device the firmware booted from, or nullptr. Used by the kernel reload path.
Device* boot_device();

bool read(Device&, u64, u32, void*);
bool write(Device&, u64, u32, const void*);

} // namespace block
} // namespace cu
