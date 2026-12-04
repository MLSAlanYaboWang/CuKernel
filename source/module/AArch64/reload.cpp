#include "dtb.hpp"
#include "file.hpp"
#include "heap.hpp"
#include "lib.hpp"
#include "memory.hpp"
#include "reload.hpp"
#include "types.hpp"

extern "C" {
extern cu::u8 __kernel_image_start[];
extern cu::u8 __kernel_image_end[];
extern cu::u8 reload_aarch64_enter_start[];
extern cu::u8 reload_aarch64_enter_end[];
}

namespace cu {
namespace reload {

namespace {

constexpr usize MAX_IMAGE_BYTES = 480 * 1024;
constexpr usize HEADER_BYTES = 64;
constexpr usize TEXT_OFFSET_FIELD = 8;
constexpr usize IMAGE_SIZE_FIELD = 16;
constexpr usize IMAGE_MAGIC_FIELD = 56;
constexpr u64 DESTINATION = KERNEL_ENTRY_VIRTUAL;

using Enter = void (*)(void*, void*, usize, u64, u64);

u64 read_le64(const u8* bytes)
{
    u64 value = 0;
    for (usize index = 0; index < 8; ++index) {
        value |= static_cast<u64>(bytes[index]) << (index * 8);
    }
    return value;
}

bool image_magic(const u8* header)
{
    return header[IMAGE_MAGIC_FIELD] == 'A' &&
           header[IMAGE_MAGIC_FIELD + 1] == 'R' &&
           header[IMAGE_MAGIC_FIELD + 2] == 'M' &&
           header[IMAGE_MAGIC_FIELD + 3] == 0x64;
}

// Reads a Linux-style Image (using its text_offset/image_size header) or a raw
// flat payload. The payload is what belongs at the kernel entry address.
bool copy_file(const char* path, u8* buffer, usize capacity, usize& size)
{
    File file(File::DiskFile, path);
    if (!file.open()) {
        return false;
    }
    const usize length = file.size();
    if (length < 4096) {
        return false;
    }

    usize offset = 0;
    usize bytes = length;
    if (length >= HEADER_BYTES) {
        u8 header[HEADER_BYTES];
        if (file.read(header, HEADER_BYTES) !=
            static_cast<isize>(HEADER_BYTES)) {
            return false;
        }
        if (image_magic(header)) {
            const u64 text = read_le64(header + TEXT_OFFSET_FIELD);
            const u64 image = read_le64(header + IMAGE_SIZE_FIELD);
            if (text < HEADER_BYTES || text > length || (text & 3) != 0) {
                return false;
            }
            if (image != 0 && image < text) {
                return false;
            }
            offset = static_cast<usize>(text);
            // image_size covers the in-memory image and may include .bss, so
            // trust it only while it stays inside the file.
            const u64 available = length - text;
            const u64 wanted = image != 0 ? image - text : available;
            bytes = static_cast<usize>(
                wanted < available ? wanted : available);
        }
    }
    if (bytes < 4096 || bytes > capacity) {
        return false;
    }
    if (!file.seek(offset)) {
        return false;
    }

    usize total = 0;
    while (total < bytes) {
        const isize got = file.read(buffer + total, bytes - total);
        if (got <= 0) {
            return false;
        }
        total += static_cast<usize>(got);
    }
    size = bytes;
    return true;
}

// The running kernel image is the default source. QEMU supplies the kernel
// through -kernel on AArch64, so there is no boot LBA to read.
void copy_running_image(u8* buffer, usize& size)
{
    const usize length = reinterpret_cast<uptr>(__kernel_image_end) -
                         reinterpret_cast<uptr>(__kernel_image_start);
    if (length > MAX_IMAGE_BYTES) {
        size = 0;
        return;
    }
    memcpy(buffer, __kernel_image_start, length);
    size = length;
}

// Reserves a contiguous run of frames: one page for the trampoline and enough
// pages for the payload. Frames inside the destination range are skipped, so
// the trampoline never overwrites its own source while the new image is being
// copied over the old kernel.
bool stage_frames(usize bytes, u8*& trampoline, u8*& image)
{
    const usize payload_pages = (bytes + PAGE_SIZE - 1) / PAGE_SIZE;
    const usize total_pages = payload_pages + 1;
    const u64 destination_end = DESTINATION + bytes;

    u64 run = 0;
    usize pages = 0;
    u32 attempts = 0;
    while (pages < total_pages && attempts < 8192) {
        const u64 frame = memory::allocate_frame();
        if (frame == 0) {
            return false;
        }
        ++attempts;
        if (frame >= DESTINATION && frame < destination_end) {
            continue;
        }
        if (run != 0 && frame == run + static_cast<u64>(pages) * PAGE_SIZE) {
            ++pages;
        } else {
            run = frame;
            pages = 1;
        }
    }
    if (pages < total_pages) {
        return false;
    }

    trampoline = reinterpret_cast<u8*>(static_cast<uptr>(run));
    image = reinterpret_cast<u8*>(static_cast<uptr>(run + PAGE_SIZE));
    return true;
}

void flush_instruction_cache(const void* address, usize bytes)
{
    uptr line = reinterpret_cast<uptr>(address) & ~static_cast<uptr>(63);
    const uptr end = reinterpret_cast<uptr>(address) + bytes;
    while (line < end) {
        asm volatile("dc civac, %0" ::"r"(line) : "memory");
        line += 64;
    }
    asm volatile("dsb ish" ::: "memory");
    asm volatile("ic ialluis" ::: "memory");
    asm volatile("dsb ish" ::: "memory");
    asm volatile("isb" ::: "memory");
}

} // namespace

bool kernel_image(const BootInfo&, const char* path)
{
    u8* staged = static_cast<u8*>(heap::allocate(MAX_IMAGE_BYTES));
    if (staged == nullptr) {
        return false;
    }

    usize size = 0;
    bool loaded = false;
    if (path != nullptr && path[0] != '\0') {
        loaded = copy_file(path, staged, MAX_IMAGE_BYTES, size);
    } else {
        copy_running_image(staged, size);
        loaded = size != 0;
    }
    if (!loaded || size < 4096 || size > MAX_IMAGE_BYTES) {
        heap::deallocate(staged);
        return false;
    }

    u8* trampoline = nullptr;
    u8* image = nullptr;
    if (!stage_frames(size, trampoline, image)) {
        heap::deallocate(staged);
        return false;
    }

    const usize trampoline_bytes = static_cast<usize>(
        reload_aarch64_enter_end - reload_aarch64_enter_start);
    memcpy(trampoline, reload_aarch64_enter_start, trampoline_bytes);
    memcpy(image, staged, size);
    heap::deallocate(staged);
    flush_instruction_cache(trampoline, trampoline_bytes);

    Enter enter = reinterpret_cast<Enter>(trampoline);
    enter(reinterpret_cast<void*>(static_cast<uptr>(DESTINATION)), image, size,
          DESTINATION, static_cast<u64>(dtb::last_blob()));
    return true;
}

} // namespace reload
} // namespace cu
