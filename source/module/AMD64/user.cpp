#include "user.hpp"
#include "console.hpp"
#include "cpu.hpp"
#include "cuformat.hpp"
#include "fat32.hpp"
#include "file.hpp"
#include "heap.hpp"
#include "interrupts.hpp"
#include "lib.hpp"
#include "memory.hpp"
#include "types.hpp"
#include "vmm.hpp"

extern "C" cu::u64 user_enter(cu::u64 entry, cu::u64 stack, cu::u64 pml4);
extern "C" void user_exit_to_kernel(cu::u64 code) __attribute__((noreturn));

namespace cu {
namespace user {

namespace {

constexpr u64 USER_MIN_BASE = 0x0000010000000000ULL;  // 1 TiB
constexpr u64 USER_STACK_TOP = 0x0000020000000000ULL; // 2 TiB
constexpr usize USER_STACK_PAGES = 16;
constexpr u32 MAX_USER_FRAMES = 1024;
constexpr u32 MAX_USER_RANGES = 32;
constexpr usize MAX_IMAGE_BYTES = 8ULL * 1024 * 1024;
constexpr usize MAX_WRITE_BYTES = 255;
// NX is off until the kernel's own page tables are audited for bit 63. The
// loader still rejects W+X segments, but writable pages are executable.
constexpr bool USE_NX = false;

struct Range {
    u64 start;
    u64 end;
    bool readable;
};

struct UserSpace {
    u64 pml4_phys;
    u32 frame_count;
    u32 range_count;
    u64 frames[MAX_USER_FRAMES];
    Range ranges[MAX_USER_RANGES];

    bool create();
    u64 alloc_frame();
    bool map_page(u64, u64, u64);
    void add_range(u64, u64, bool);
    bool contains(u64, u64) const;
    void release();
};

UserSpace g_space;
UserSpace* g_active_space = nullptr;
bool g_faulted = false;

u64* address_of(u64 physical)
{
    return reinterpret_cast<u64*>(static_cast<uptr>(physical));
}

u64* table_of(u64 entry)
{
    return reinterpret_cast<u64*>(
        static_cast<uptr>(entry & vmm::PAGE_ADDRESS_MASK));
}

usize pml4_index(u64 address)
{
    return static_cast<usize>((address >> 39) & 0x1FF);
}

usize pdpt_index(u64 address)
{
    return static_cast<usize>((address >> 30) & 0x1FF);
}

usize pd_index(u64 address)
{
    return static_cast<usize>((address >> 21) & 0x1FF);
}

usize pt_index(u64 address)
{
    return static_cast<usize>((address >> 12) & 0x1FF);
}

u64* ensure_table(UserSpace& space, u64* parent, usize index)
{
    u64& entry = parent[index];
    if ((entry & vmm::PAGE_PRESENT) == 0) {
        const u64 physical = space.alloc_frame();
        if (physical == 0) {
            return nullptr;
        }
        entry = (physical & vmm::PAGE_ADDRESS_MASK) | vmm::PAGE_PRESENT |
                vmm::PAGE_WRITABLE | vmm::PAGE_USER;
        return address_of(physical);
    }
    if ((entry & vmm::PAGE_USER) == 0) {
        // Refuse to expose a kernel-owned page table to ring 3.
        return nullptr;
    }
    return table_of(entry);
}

bool UserSpace::create()
{
    release();
    pml4_phys = alloc_frame();
    if (pml4_phys == 0) {
        return false;
    }
    const u64 kernel_pml4 = vmm::pml4_frame();
    if (kernel_pml4 == 0) {
        release();
        return false;
    }
    memcpy(address_of(pml4_phys), address_of(kernel_pml4), PAGE_SIZE);
    return true;
}

u64 UserSpace::alloc_frame()
{
    if (frame_count >= MAX_USER_FRAMES) {
        return 0;
    }
    const u64 physical = memory::allocate_frame();
    if (physical == 0) {
        return 0;
    }
    memset(address_of(physical), 0, PAGE_SIZE);
    frames[frame_count++] = physical;
    return physical;
}

bool UserSpace::map_page(u64 virtual_address, u64 physical, u64 flags)
{
    u64* pml4 = address_of(pml4_phys);
    u64* pdpt = ensure_table(*this, pml4, pml4_index(virtual_address));
    if (pdpt == nullptr) {
        return false;
    }
    u64* pd = ensure_table(*this, pdpt, pdpt_index(virtual_address));
    if (pd == nullptr) {
        return false;
    }
    u64* pt = ensure_table(*this, pd, pd_index(virtual_address));
    if (pt == nullptr) {
        return false;
    }
    pt[pt_index(virtual_address)] =
        (physical & vmm::PAGE_ADDRESS_MASK) | vmm::PAGE_PRESENT |
        vmm::PAGE_USER |
        (flags & (vmm::PAGE_WRITABLE | vmm::PAGE_NO_EXECUTE));
    return true;
}

void UserSpace::add_range(u64 start, u64 end, bool readable)
{
    if (range_count >= MAX_USER_RANGES) {
        return;
    }
    ranges[range_count].start = start;
    ranges[range_count].end = end;
    ranges[range_count].readable = readable;
    ++range_count;
}

bool UserSpace::contains(u64 address, u64 length) const
{
    if (length == 0) {
        return true;
    }
    const u64 end = address + length;
    if (end < address) {
        return false;
    }
    for (u32 index = 0; index < range_count; ++index) {
        const Range& range = ranges[index];
        if (range.readable && address >= range.start && end <= range.end) {
            return true;
        }
    }
    return false;
}

void UserSpace::release()
{
    for (u32 index = 0; index < frame_count; ++index) {
        memory::release_frame(frames[index]);
    }
    frame_count = 0;
    range_count = 0;
    pml4_phys = 0;
}

bool load_image(const cuformat::Image& image, UserSpace& space, u64& entry,
                u64& stack)
{
    for (u32 index = 0; index < image.segment_count; ++index) {
        const cuformat::Segment& segment = image.segments[index];
        if (segment.vaddr < USER_MIN_BASE) {
            console::printf("run: segment %u is below the user base "
                            "0x%llx; relink with --image-base 0x10000000000\n",
                            static_cast<unsigned int>(index),
                            static_cast<unsigned long long>(USER_MIN_BASE));
            return false;
        }
        if ((segment.vaddr % PAGE_SIZE) != 0) {
            console::printf("run: segment %u is not page-aligned\n",
                            static_cast<unsigned int>(index));
            return false;
        }
        const u64 end = segment.vaddr + segment.mem_size;
        if (end < segment.vaddr ||
            end >= USER_STACK_TOP - USER_STACK_PAGES * PAGE_SIZE) {
            console::printf("run: segment %u overlaps the user stack\n",
                            static_cast<unsigned int>(index));
            return false;
        }
        const u64 pages = (segment.mem_size + PAGE_SIZE - 1) / PAGE_SIZE;
        for (u64 page = 0; page < pages; ++page) {
            const u64 virtual_address = segment.vaddr + page * PAGE_SIZE;
            u64 flags = 0;
            if ((segment.flags & cuformat::SEGMENT_WRITE) != 0) {
                flags |= vmm::PAGE_WRITABLE;
            }
            if (USE_NX && (segment.flags & cuformat::SEGMENT_EXEC) == 0) {
                flags |= vmm::PAGE_NO_EXECUTE;
            }
            const u64 physical = space.alloc_frame();
            if (physical == 0) {
                console::write("run: out of user frames\n");
                return false;
            }
            if (!space.map_page(virtual_address, physical, flags)) {
                console::printf("run: cannot map segment %u\n",
                                static_cast<unsigned int>(index));
                return false;
            }
            const u64 file_offset = page * PAGE_SIZE;
            if (file_offset < segment.file_size) {
                u64 remaining = segment.file_size - file_offset;
                if (remaining > PAGE_SIZE) {
                    remaining = PAGE_SIZE;
                }
                memcpy(address_of(physical),
                       segment.data + static_cast<usize>(file_offset),
                       static_cast<usize>(remaining));
            }
        }
        space.add_range(segment.vaddr, end, true);
    }

    const u64 stack_base = USER_STACK_TOP - USER_STACK_PAGES * PAGE_SIZE;
    for (usize page = 0; page < USER_STACK_PAGES; ++page) {
        const u64 physical = space.alloc_frame();
        if (physical == 0) {
            console::write("run: out of user frames for the stack\n");
            return false;
        }
        u64 stack_flags = vmm::PAGE_WRITABLE;
        if (USE_NX) {
            stack_flags |= vmm::PAGE_NO_EXECUTE;
        }
        if (!space.map_page(stack_base + page * PAGE_SIZE, physical,
                            stack_flags)) {
            console::write("run: cannot map the user stack\n");
            return false;
        }
    }
    space.add_range(stack_base, USER_STACK_TOP, true);

    entry = image.entry_address;
    stack = USER_STACK_TOP - 16;
    return true;
}

u64 system_write(u64 address, u64 length)
{
    if (g_active_space == nullptr || address == 0 || length == 0) {
        return 0;
    }
    if (length > MAX_WRITE_BYTES) {
        length = MAX_WRITE_BYTES;
    }
    if (!g_active_space->contains(address, length)) {
        return static_cast<u64>(-1);
    }
    char text[MAX_WRITE_BYTES + 1];
    memcpy(text, reinterpret_cast<const void*>(static_cast<uptr>(address)),
           static_cast<usize>(length));
    text[length] = '\0';
    console::write(text);
    return length;
}

bool load_and_run(const char* path)
{
    if (path == nullptr || path[0] == '\0') {
        console::write("usage: run /disk1/app.cuex\n");
        return false;
    }
    if (!fat32::mounted()) {
        console::write("run: /disk1 is not mounted\n");
        return false;
    }

    File file(File::DiskFile, path);
    if (!file.open()) {
        console::printf("run: cannot open %s\n", path);
        return false;
    }
    const usize size = file.size();
    if (size == 0 || size > MAX_IMAGE_BYTES) {
        console::printf("run: invalid image size %llu\n",
                        static_cast<unsigned long long>(size));
        file.close();
        return false;
    }
    u8* blob = static_cast<u8*>(heap::allocate(size));
    if (blob == nullptr) {
        console::write("run: out of memory for the image\n");
        file.close();
        return false;
    }
    const isize read = file.read(blob, size);
    file.close();
    if (read != static_cast<isize>(size)) {
        console::printf("run: short read (%lld of %llu bytes)\n",
                        static_cast<long long>(read),
                        static_cast<unsigned long long>(size));
        heap::deallocate(blob);
        return false;
    }

    cuformat::Image image;
    const char* error = nullptr;
    if (!cuformat::load(blob, size, image, &error)) {
        console::printf("run: %s\n", error != nullptr ? error : "bad image");
        heap::deallocate(blob);
        return false;
    }
    heap::deallocate(blob);

    g_faulted = false;
    if (!g_space.create()) {
        console::write("run: cannot create the user address space\n");
        cuformat::release(image);
        return false;
    }
    u64 entry = 0;
    u64 stack = 0;
    if (!load_image(image, g_space, entry, stack)) {
        g_space.release();
        cuformat::release(image);
        return false;
    }

    console::write("run: entering ring 3\n");

    g_active_space = &g_space;
    const u64 code = user_enter(entry, stack, g_space.pml4_phys);
    g_active_space = nullptr;

    if (g_faulted) {
        console::write("run: user program faulted\n");
    } else {
        console::printf("run: program exited with code %llu\n",
                        static_cast<unsigned long long>(code));
    }

    g_space.release();
    cuformat::release(image);
    return true;
}

} // namespace

bool run(const char* path)
{
    return load_and_run(path);
}

void syscall(InterruptFrame* frame)
{
    if (frame == nullptr) {
        return;
    }
    const u64 number = frame->rax;
    if (number == 0) {
        user_exit_to_kernel(frame->rdi);
        cpu_halt_forever();
    }
    if (number == 1) {
        frame->rax = system_write(frame->rdi, frame->rsi);
        return;
    }
    frame->rax = static_cast<u64>(-1);
}

void fault(InterruptFrame* frame)
{
    if (frame == nullptr) {
        cpu_halt_forever();
    }
    g_faulted = true;
    console::printf("run: user fault: %s at RIP=0x%llx error=0x%llx\n",
                    interrupts::exception_name(frame->vector),
                    static_cast<unsigned long long>(frame->rip),
                    static_cast<unsigned long long>(frame->error_code));
    user_exit_to_kernel(0);
    cpu_halt_forever();
}

} // namespace user
} // namespace cu
