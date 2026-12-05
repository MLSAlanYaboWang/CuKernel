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
#include "poformat.hpp"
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
constexpr u32 MAX_USER_RANGES = 64;
constexpr usize MAX_IMAGE_BYTES = 8ULL * 1024 * 1024;
constexpr u32 MAX_PO_IMAGES = 16;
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
    bool overlaps(u64, u64) const;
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

bool UserSpace::overlaps(u64 start, u64 end) const
{
    if (end <= start) {
        return true;
    }
    for (u32 index = 0; index < range_count; ++index) {
        const Range& range = ranges[index];
        if (start < range.end && range.start < end) {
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

bool load_segments(const cuformat::Image& image, UserSpace& space, u64& entry)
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
        if (space.overlaps(segment.vaddr, end)) {
            console::printf("run: segment %u overlaps another image\n",
                            static_cast<unsigned int>(index));
            return false;
        }
        if (space.range_count >= MAX_USER_RANGES) {
            console::write("run: too many user ranges\n");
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
    entry = image.entry_address;
    return true;
}

bool map_user_stack(UserSpace& space, u64& stack)
{
    const u64 stack_base = USER_STACK_TOP - USER_STACK_PAGES * PAGE_SIZE;
    if (space.overlaps(stack_base, USER_STACK_TOP)) {
        console::write("run: user stack range is already occupied\n");
        return false;
    }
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
    stack = USER_STACK_TOP - 16;
    return true;
}

cuformat::Image g_po_images[MAX_PO_IMAGES];
u32 g_po_image_count = 0;

void release_po_images()
{
    for (u32 index = 0; index < g_po_image_count; ++index) {
        cuformat::release(g_po_images[index]);
    }
    g_po_image_count = 0;
}

bool load_cuex_member(const u8* blob, usize size, UserSpace& space, u64& entry,
                      bool plang_entry = false)
{
    if (g_po_image_count >= MAX_PO_IMAGES) {
        console::write("run: too many Po images\n");
        return false;
    }
    cuformat::Image& image = g_po_images[g_po_image_count];
    const char* error = nullptr;
    if (!cuformat::load(blob, size, image, &error)) {
        console::printf("run: %s\n", error != nullptr ? error : "bad CuEx member");
        return false;
    }
    u64 image_entry = 0;
    if (!load_segments(image, space, image_entry)) {
        cuformat::release(image);
        return false;
    }
    if (plang_entry) {
        // PCom marks the container; the generated `main` wrapper is the
        // module main / class main / function main entry (main::main::main).
        u64 main_address = 0;
        if (!cuformat::find_symbol(image, poformat::PLANG_ENTRY_SYMBOL,
                                   main_address)) {
            console::write("run: PLang image does not export main\n");
            cuformat::release(image);
            return false;
        }
        image_entry = main_address;
        console::write("run: PLang entry main::main::main\n");
    }
    g_po_image_count++;
    entry = image_entry;
    return true;
}

bool load_po_package(const u8* blob, usize size, UserSpace& space, u32 depth,
                     bool want_entry, u64& entry)
{
    if (depth > poformat::MAX_DEPTH) {
        console::write("run: Po nesting limit exceeded\n");
        return false;
    }
    poformat::Package package;
    if (!poformat::parse(blob, size, package)) {
        console::printf("run: %s\n", poformat::last_error());
        return false;
    }
    if (want_entry && package.kind == poformat::KIND_PODL) {
        console::write("run: PoDL has no entry point\n");
        return false;
    }

    const bool plang_package =
        package.kind == poformat::KIND_POEX && package.header != nullptr &&
        (package.header->flags & poformat::FLAG_PLANG) != 0;

    bool entry_found = false;
    for (u32 index = 0; index < package.member_count; ++index) {
        const poformat::Member& member = package.members[index];
        const bool is_entry = package.kind == poformat::KIND_POEX &&
                              index == package.entry_index;
        if (member.kind == poformat::MEMBER_CUEX) {
            u64 member_entry = 0;
            if (!load_cuex_member(member.data,
                                  static_cast<usize>(member.size),
                                  space, member_entry,
                                  is_entry && plang_package)) {
                return false;
            }
            if (is_entry) {
                entry = member_entry;
                entry_found = true;
            }
        } else if (member.kind == poformat::MEMBER_POEX ||
                   member.kind == poformat::MEMBER_PODL) {
            u64 nested_entry = 0;
            if (!load_po_package(member.data,
                                 static_cast<usize>(member.size), space,
                                 depth + 1, is_entry, nested_entry)) {
                return false;
            }
            if (is_entry) {
                entry = nested_entry;
                entry_found = true;
            }
        } else {
            console::write("run: CuDL members are not supported yet\n");
            return false;
        }
    }
    if (package.kind == poformat::KIND_POEX && !entry_found) {
        console::write("run: PoEx entry was not loaded\n");
        return false;
    }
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

    const bool ok = run_image(blob, size);
    heap::deallocate(blob);
    return ok;
}

} // namespace

bool run_image(const u8* blob, usize size)
{
    if (blob == nullptr || size == 0 || size > MAX_IMAGE_BYTES) {
        console::printf("run: invalid image size %llu\n",
                        static_cast<unsigned long long>(size));
        return false;
    }

    const bool is_poex = size >= 4 && memcmp(blob, "PoEx", 4) == 0;
    const bool is_podl = size >= 4 && memcmp(blob, "PoDL", 4) == 0;
    if (is_podl) {
        console::write("run: PoDL has no entry point\n");
        return false;
    }

    g_faulted = false;
    release_po_images();
    if (!g_space.create()) {
        console::write("run: cannot create the user address space\n");
        return false;
    }
    u64 entry = 0;
    u64 stack = 0;
    bool loaded = false;
    if (is_poex) {
        loaded = load_po_package(blob, size, g_space, 0, true, entry);
    } else {
        loaded = load_cuex_member(blob, size, g_space, entry);
    }
    if (!loaded) {
        g_space.release();
        release_po_images();
        return false;
    }
    if (!map_user_stack(g_space, stack)) {
        g_space.release();
        release_po_images();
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
    release_po_images();
    return true;
}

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
