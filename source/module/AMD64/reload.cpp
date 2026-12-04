#include "block.hpp"
#include "bootinfo.hpp"
#include "file.hpp"
#include "heap.hpp"
#include "lib.hpp"
#include "reload.hpp"
#include "types.hpp"

namespace cu {
namespace reload {

namespace {

constexpr u64 KERNEL_LBA = 65;
constexpr usize MAX_IMAGE_BYTES = 480 * 1024;
constexpr u64 BOOTINFO_COPY = 0x8000;
constexpr u64 MEMORY_MAP_COPY = 0x10000;
constexpr u64 RELOAD_PML4 = 0x9000;
constexpr u64 RELOAD_PDPT_LOW = 0xA000;
constexpr u64 RELOAD_PDPT_HIGH = 0xB000;
constexpr u64 RELOAD_TRAMPOLINE = 0xC000;
// The image is restaged below 1 MiB so it stays reachable after the CR3
// switch. 0x20000..0x98000 is unused low memory on both firmware paths.
constexpr u64 RELOAD_STAGE = 0x20000;
constexpr u32 MAX_MAP_ENTRIES = 120;

extern "C" u8 reload_enter_start[];
extern "C" u8 reload_enter_end[];

using Enter = void (*)(void*, const void*, usize, u64, u64, u64);

bool copy_out(const char* path, u8* buffer, usize capacity, usize& size)
{
    File file(File::DiskFile, path);
    if (!file.open()) {
        return false;
    }
    const usize length = file.size();
    if (length < 4096 || length > capacity) {
        return false;
    }
    usize offset = 0;
    while (offset < length) {
        const isize got = file.read(buffer + offset, length - offset);
        if (got <= 0) {
            return false;
        }
        offset += static_cast<usize>(got);
    }
    size = length;
    return true;
}

bool copy_boot_disk(u8* buffer, usize capacity, usize limit, usize& size)
{
    block::Device* disk = block::boot_device();
    if (disk == nullptr) {
        return false;
    }
    u32 sectors = static_cast<u32>(capacity / block::SECTOR_SIZE);
    if (KERNEL_LBA >= disk->sector_count) {
        return false;
    }
    const u64 available = disk->sector_count - KERNEL_LBA;
    if (static_cast<u64>(sectors) > available) {
        sectors = static_cast<u32>(available);
    }
    if (sectors == 0) {
        return false;
    }
    if (!block::read(*disk, KERNEL_LBA, sectors, buffer)) {
        return false;
    }
    usize length = static_cast<usize>(sectors) * block::SECTOR_SIZE;
    // Without a path the boot image is being reloaded; trim the trailing
    // zero padding instead of copying the whole disk remainder.
    if (limit != 0 && limit < length) {
        length = limit;
    }
    size = length;
    return true;
}

bool copy_running(u8* buffer, usize capacity, const BootInfo& boot_info,
                  usize& size)
{
    const usize length = static_cast<usize>(boot_info.kernel_image_size);
    if (length < 4096 || length > capacity) {
        return false;
    }
    memcpy(buffer,
           reinterpret_cast<const void*>(
               static_cast<uptr>(KERNEL_ENTRY_VIRTUAL)),
           length);
    size = length;
    return true;
}

void build_page_tables()
{
    u64* pml4 = reinterpret_cast<u64*>(static_cast<uptr>(RELOAD_PML4));
    u64* low = reinterpret_cast<u64*>(static_cast<uptr>(RELOAD_PDPT_LOW));
    u64* high = reinterpret_cast<u64*>(static_cast<uptr>(RELOAD_PDPT_HIGH));
    memset(pml4, 0, PAGE_SIZE);
    memset(low, 0, PAGE_SIZE);
    memset(high, 0, PAGE_SIZE);

    constexpr u64 PRESENT = 0x01;
    constexpr u64 WRITABLE = 0x02;
    constexpr u64 HUGE = 0x80;

    pml4[0] = RELOAD_PDPT_LOW | PRESENT | WRITABLE;
    pml4[511] = RELOAD_PDPT_HIGH | PRESENT | WRITABLE;
    for (u64 index = 0; index < 4; ++index) {
        low[index] = (index * 0x40000000ULL) | PRESENT | WRITABLE | HUGE;
    }
    high[510] = PRESENT | WRITABLE | HUGE; // 0xFFFFFFFF80000000 -> 0
}

} // namespace

bool kernel_image(const BootInfo& boot_info, const char* path)
{
    void* staged = heap::allocate(MAX_IMAGE_BYTES);
    if (staged == nullptr) {
        return false;
    }
    u8* buffer = static_cast<u8*>(staged);
    usize size = 0;
    bool loaded = false;
    if (path != nullptr && path[0] != '\0') {
        loaded = copy_out(path, buffer, MAX_IMAGE_BYTES, size);
    } else {
        loaded = copy_boot_disk(
            buffer, MAX_IMAGE_BYTES,
            static_cast<usize>(boot_info.kernel_image_size), size);
    }
    bool signature = loaded && size >= 2 && buffer[0] == 0xFA &&
                     buffer[1] == 0xFC;
    // The UEFI loader embeds the kernel and does not publish a kernel LBA.
    // Without a path, fall back to the running image so the reload still
    // refreshes all kernel data on every firmware path.
    if (!signature && (path == nullptr || path[0] == '\0')) {
        loaded = copy_running(buffer, MAX_IMAGE_BYTES, boot_info, size);
        signature = loaded && size >= 2 && buffer[0] == 0xFA &&
                    buffer[1] == 0xFC;
    }
    if (!loaded || size < 4096 || size > MAX_IMAGE_BYTES || !signature) {
        heap::deallocate(staged);
        return false;
    }

    if (boot_info.memory_map_count > MAX_MAP_ENTRIES) {
        heap::deallocate(staged);
        return false;
    }
    const usize map_bytes =
        static_cast<usize>(boot_info.memory_map_count) *
        sizeof(MemoryMapEntry);
    memcpy(reinterpret_cast<void*>(static_cast<uptr>(MEMORY_MAP_COPY)),
           reinterpret_cast<const void*>(
               static_cast<uptr>(boot_info.memory_map_address)),
           map_bytes);

    BootInfo updated = boot_info;
    updated.memory_map_address = MEMORY_MAP_COPY;
    updated.memory_map_count = boot_info.memory_map_count;
    updated.kernel_physical_address = KERNEL_PHYSICAL_BASE;
    updated.kernel_image_size = size;
    memcpy(reinterpret_cast<void*>(static_cast<uptr>(BOOTINFO_COPY)), &updated,
           sizeof(updated));

    // Stage the image below 1 MiB. The trampoline switches CR3 before copying,
    // so the heap (which is outside the reload page table) is not reachable
    // anymore at that point.
    if (size > 0x100000 - RELOAD_STAGE) {
        heap::deallocate(staged);
        return false;
    }
    memcpy(reinterpret_cast<void*>(static_cast<uptr>(RELOAD_STAGE)), buffer,
           size);
    heap::deallocate(staged);

    build_page_tables();

    const usize trampoline_bytes = static_cast<usize>(
        reload_enter_end - reload_enter_start);
    memcpy(reinterpret_cast<void*>(static_cast<uptr>(RELOAD_TRAMPOLINE)),
           reload_enter_start, trampoline_bytes);

    Enter enter = reinterpret_cast<Enter>(
        static_cast<uptr>(RELOAD_TRAMPOLINE));
    enter(reinterpret_cast<void*>(static_cast<uptr>(KERNEL_PHYSICAL_BASE)),
          reinterpret_cast<void*>(static_cast<uptr>(RELOAD_STAGE)), size,
          RELOAD_PML4, BOOTINFO_COPY, KERNEL_ENTRY_VIRTUAL);
    return true;
}

} // namespace reload
} // namespace cu
