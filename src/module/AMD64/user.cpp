#include "user.hpp"
#include "console.hpp"
#include "cpu.hpp"
#include "cuformat.hpp"
#include "fs.hpp"
#include "file.hpp"
#include "heap.hpp"
#include "interrupts.hpp"
#include "lib.hpp"
#include "memory.hpp"
#include "poformat.hpp"
#include "process.hpp"
#include "thread.hpp"
#include "timer.hpp"
#include "types.hpp"
#include "vmm.hpp"
#include "cu/syscall.h"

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
bool g_user_busy = false;
void reset_user_state();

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

bool load_and_run(const char* path)
{
    if (path == nullptr || path[0] == '\0') {
        console::write("usage: run /disk1/app.cuex\n");
        return false;
    }
    if (!fs::mounted()) {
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

// ---------------------------------------------------------------------------
// Native CuEx syscall services
// ---------------------------------------------------------------------------

constexpr u32 MAX_USER_HANDLES = 16;
constexpr usize USER_PATH_CAPACITY = 280;
constexpr usize MAX_CONSOLE_CHUNK = 1024;

struct UserHandle {
    bool used;
    u32 flags;
    usize offset;
    char path[USER_PATH_CAPACITY];
};

UserHandle g_handles[MAX_USER_HANDLES];
char g_user_cwd[USER_PATH_CAPACITY] = "/disk1";
char g_user_arguments[512] = "";

void reset_user_state()
{
    for (u32 index = 0; index < MAX_USER_HANDLES; ++index) {
        g_handles[index].used = false;
    }
    g_user_cwd[0] = '/';
    g_user_cwd[1] = 'd';
    g_user_cwd[2] = 'i';
    g_user_cwd[3] = 's';
    g_user_cwd[4] = 'k';
    g_user_cwd[5] = '1';
    g_user_cwd[6] = '\0';
    g_user_arguments[0] = '\0';
}

bool user_range(u64 address, u64 length, bool write)
{
    (void)write;
    if (g_active_space == nullptr || length == 0) {
        return length == 0;
    }
    return g_active_space->contains(address, length);
}

void copy_to_user(u64 address, const void* source, usize length)
{
    memcpy(reinterpret_cast<void*>(static_cast<uptr>(address)), source, length);
}

void copy_from_user(void* destination, u64 address, usize length)
{
    memcpy(destination, reinterpret_cast<const void*>(static_cast<uptr>(address)),
           length);
}

bool path_has_parent(const char* path)
{
    for (const char* cursor = path; *cursor != '\0'; ++cursor) {
        if (cursor[0] == '.' && cursor[1] == '.' &&
            (cursor == path || cursor[-1] == '/') &&
            (cursor[2] == '/' || cursor[2] == '\0')) {
            return true;
        }
    }
    return false;
}

bool resolve_user_path(const char* input, char* output, usize capacity)
{
    if (input == nullptr || input[0] == '\0' || output == nullptr) {
        return false;
    }
    if (path_has_parent(input)) {
        return false;
    }
    usize position = 0;
    output[0] = '\0';
    if (input[0] == '/') {
        if (input[1] == 'd' && input[2] == 'i' && input[3] == 's' &&
            input[4] == 'k') {
            while (input[position] != '\0' && position + 1 < capacity) {
                output[position] = input[position];
                ++position;
            }
        } else {
            const char* prefix = "/disk1";
            while (*prefix != '\0' && position + 1 < capacity) {
                output[position++] = *prefix++;
            }
            while (*input != '\0' && position + 1 < capacity) {
                output[position++] = *input++;
            }
        }
    } else {
        while (g_user_cwd[position] != '\0' && position + 1 < capacity) {
            output[position] = g_user_cwd[position];
            ++position;
        }
        if (position != 0 && output[position - 1] != '/' &&
            position + 1 < capacity) {
            output[position++] = '/';
        }
        while (*input != '\0' && position + 1 < capacity) {
            output[position++] = *input++;
        }
    }
    output[position] = '\0';
    return position != 0;
}

UserHandle* allocate_handle()
{
    for (u32 index = 0; index < MAX_USER_HANDLES; ++index) {
        if (!g_handles[index].used) {
            g_handles[index].used = true;
            g_handles[index].flags = 0;
            g_handles[index].offset = 0;
            g_handles[index].path[0] = '\0';
            return &g_handles[index];
        }
    }
    return nullptr;
}

UserHandle* handle_for(u64 value)
{
    if (value >= MAX_USER_HANDLES) {
        return nullptr;
    }
    UserHandle& handle = g_handles[value];
    return handle.used ? &handle : nullptr;
}

u64 sys_open(u64 path_address, u64 flags_value, u64 mode)
{
    (void)mode;
    char requested[USER_PATH_CAPACITY];
    usize length = 0;
    while (length + 1 < sizeof(requested)) {
        if (!user_range(path_address + length, 1, false)) {
            return static_cast<u64>(-CU_ERR_INVALID);
        }
        char value = 0;
        copy_from_user(&value, path_address + length, 1);
        requested[length++] = value;
        if (value == '\0') {
            break;
        }
    }
    requested[sizeof(requested) - 1] = '\0';
    if (requested[0] == '\0') {
        return static_cast<u64>(-CU_ERR_INVALID);
    }
    char path[USER_PATH_CAPACITY];
    if (!resolve_user_path(requested, path, sizeof(path))) {
        return static_cast<u64>(-CU_ERR_INVALID);
    }
    const u32 flags = static_cast<u32>(flags_value);
    fs::Entry entry;
    const bool exists = fs::lookup(path, entry);
    if (exists && entry.directory) {
        return static_cast<u64>(-CU_ERR_INVALID);
    }
    if (!exists) {
        if ((flags & CU_O_CREAT) == 0) {
            return static_cast<u64>(-CU_ERR_CAPABILITY);
        }
        if (!fs::create_file(path)) {
            return static_cast<u64>(-CU_ERR_NOMEM);
        }
    }
    File file(File::DiskFile, path);
    if (!file.open()) {
        return static_cast<u64>(-CU_ERR_INVALID);
    }
    if ((flags & CU_O_TRUNC) != 0) {
        (void)file.truncate(0);
    }
    const usize size = file.size();
    file.close();

    UserHandle* handle = allocate_handle();
    if (handle == nullptr) {
        return static_cast<u64>(-CU_ERR_NOMEM);
    }
    handle->flags = flags;
    handle->offset = (flags & CU_O_APPEND) != 0 ? size : 0;
    usize copy = strlen(path);
    if (copy + 1 > sizeof(handle->path)) {
        copy = sizeof(handle->path) - 1;
    }
    memcpy(handle->path, path, copy);
    handle->path[copy] = '\0';
    return static_cast<u64>(handle - g_handles);
}

u64 sys_read(u64 descriptor, u64 buffer, u64 length)
{
    UserHandle* handle = handle_for(descriptor);
    if (handle == nullptr || length == 0) {
        return static_cast<u64>(-CU_ERR_INVALID);
    }
    if (!user_range(buffer, length, true)) {
        return static_cast<u64>(-CU_ERR_INVALID);
    }
    File file(File::DiskFile, handle->path);
    if (!file.open()) {
        return static_cast<u64>(-CU_ERR_INVALID);
    }
    if (!file.seek(handle->offset)) {
        file.close();
        return static_cast<u64>(-CU_ERR_INVALID);
    }
    const isize read = file.read(reinterpret_cast<void*>(static_cast<uptr>(buffer)),
                                 static_cast<usize>(length));
    file.close();
    if (read < 0) {
        return static_cast<u64>(-CU_ERR_INVALID);
    }
    handle->offset += static_cast<usize>(read);
    return static_cast<u64>(read);
}

u64 sys_write(u64 descriptor, u64 buffer, u64 length)
{
    if (descriptor == 1 || descriptor == 2) {
        if (!user_range(buffer, length, false)) {
            return static_cast<u64>(-CU_ERR_INVALID);
        }
        usize written = 0;
        while (written < length) {
            usize chunk = static_cast<usize>(length - written);
            if (chunk > MAX_CONSOLE_CHUNK) {
                chunk = MAX_CONSOLE_CHUNK;
            }
            char text[MAX_CONSOLE_CHUNK + 1];
            copy_from_user(text, buffer + written, chunk);
            text[chunk] = '\0';
            console::write(text);
            written += chunk;
        }
        return length;
    }
    UserHandle* handle = handle_for(descriptor);
    if (handle == nullptr) {
        // Legacy CuEx ABI: write(address, length) with the address in rdi.
        if (!user_range(descriptor, buffer, false)) {
            return static_cast<u64>(-CU_ERR_INVALID);
        }
        usize written = 0;
        while (written < buffer) {
            usize chunk = static_cast<usize>(buffer - written);
            if (chunk > MAX_CONSOLE_CHUNK) {
                chunk = MAX_CONSOLE_CHUNK;
            }
            char text[MAX_CONSOLE_CHUNK + 1];
            copy_from_user(text, descriptor + written, chunk);
            text[chunk] = 0;
            console::write(text);
            written += chunk;
        }
        return buffer;
    }
    if (!user_range(buffer, length, false)) {
        return static_cast<u64>(-CU_ERR_INVALID);
    }
    File file(File::DiskFile, handle->path);
    if (!file.open()) {
        return static_cast<u64>(-CU_ERR_INVALID);
    }
    usize offset = handle->offset;
    if ((handle->flags & CU_O_APPEND) != 0) {
        offset = file.size();
    }
    if (!file.seek(offset)) {
        file.close();
        return static_cast<u64>(-CU_ERR_INVALID);
    }
    const isize written = file.write(
        reinterpret_cast<const void*>(static_cast<uptr>(buffer)),
        static_cast<usize>(length));
    file.close();
    if (written < 0) {
        return static_cast<u64>(-CU_ERR_NOMEM);
    }
    handle->offset = offset + static_cast<usize>(written);
    return static_cast<u64>(written);
}

u64 sys_close(u64 descriptor)
{
    UserHandle* handle = handle_for(descriptor);
    if (handle == nullptr) {
        return static_cast<u64>(-CU_ERR_INVALID);
    }
    handle->used = false;
    return 0;
}

u64 sys_seek(u64 descriptor, u64 offset, u64 whence)
{
    UserHandle* handle = handle_for(descriptor);
    if (handle == nullptr) {
        return static_cast<u64>(-CU_ERR_INVALID);
    }
    File file(File::DiskFile, handle->path);
    if (!file.open()) {
        return static_cast<u64>(-CU_ERR_INVALID);
    }
    const usize size = file.size();
    file.close();
    i64 base = 0;
    if (whence == CU_SEEK_SET) {
        base = 0;
    } else if (whence == CU_SEEK_CUR) {
        base = static_cast<i64>(handle->offset);
    } else if (whence == CU_SEEK_END) {
        base = static_cast<i64>(size);
    } else {
        return static_cast<u64>(-CU_ERR_INVALID);
    }
    const i64 target = base + static_cast<i64>(offset);
    if (target < 0) {
        return static_cast<u64>(-CU_ERR_INVALID);
    }
    handle->offset = static_cast<usize>(target);
    return static_cast<u64>(handle->offset);
}

bool copy_user_path(u64 address, char* output, usize capacity)
{
    usize length = 0;
    while (length + 1 < capacity) {
        if (!user_range(address + length, 1, false)) {
            return false;
        }
        char value = 0;
        copy_from_user(&value, address + length, 1);
        output[length++] = value;
        if (value == '\0') {
            return length > 1;
        }
    }
    return false;
}

u64 sys_stat(u64 path_address, u64 stat_address)
{
    char requested[USER_PATH_CAPACITY];
    if (!copy_user_path(path_address, requested, sizeof(requested))) {
        return static_cast<u64>(-CU_ERR_INVALID);
    }
    char path[USER_PATH_CAPACITY];
    if (!resolve_user_path(requested, path, sizeof(path))) {
        return static_cast<u64>(-CU_ERR_INVALID);
    }
    fs::Entry entry;
    if (!fs::lookup(path, entry)) {
        return static_cast<u64>(-CU_ERR_CAPABILITY);
    }
    CuStat status = {};
    status.mode = entry.directory ? 2u : 1u;
    status.size = entry.size;
    status.inode = entry.first_cluster;
    const char* base = path;
    for (const char* cursor = path; *cursor != '\0'; ++cursor) {
        if (*cursor == '/') {
            base = cursor + 1;
        }
    }
    usize name = strlen(base);
    if (name >= CU_STAT_NAME) {
        name = CU_STAT_NAME - 1;
    }
    memcpy(status.name, base, name);
    if (!user_range(stat_address, sizeof(status), true)) {
        return static_cast<u64>(-CU_ERR_INVALID);
    }
    copy_to_user(stat_address, &status, sizeof(status));
    return 0;
}

struct ListContext {
    u64 buffer;
    usize capacity;
    usize used;
    bool overflow;
};

bool list_callback(const fs::Entry& entry, void* raw)
{
    auto* context = static_cast<ListContext*>(raw);
    const usize name_length = strlen(entry.name);
    const usize record = 4 + name_length;
    if (context->used + record > context->capacity) {
        context->overflow = true;
        return false;
    }
    u8 header[4] = {
        static_cast<u8>(name_length & 0xFF),
        static_cast<u8>((name_length >> 8) & 0xFF),
        static_cast<u8>(entry.directory ? 2 : 1),
        0,
    };
    copy_to_user(context->buffer + context->used, header, sizeof(header));
    copy_to_user(context->buffer + context->used + 4, entry.name, name_length);
    context->used += record;
    return true;
}

u64 sys_list(u64 path_address, u64 buffer, u64 capacity)
{
    char requested[USER_PATH_CAPACITY];
    if (!copy_user_path(path_address, requested, sizeof(requested))) {
        return static_cast<u64>(-CU_ERR_INVALID);
    }
    char path[USER_PATH_CAPACITY];
    if (!resolve_user_path(requested, path, sizeof(path))) {
        return static_cast<u64>(-CU_ERR_INVALID);
    }
    if (!user_range(buffer, capacity, true)) {
        return static_cast<u64>(-CU_ERR_INVALID);
    }
    ListContext context{};
    context.buffer = buffer;
    context.capacity = static_cast<usize>(capacity);
    if (!fs::list(path, list_callback, &context)) {
        return static_cast<u64>(-CU_ERR_CAPABILITY);
    }
    if (context.overflow) {
        return static_cast<u64>(-CU_ERR_NOMEM);
    }
    return static_cast<u64>(context.used);
}

u64 sys_getcwd(u64 buffer, u64 capacity)
{
    const usize length = strlen(g_user_cwd);
    if (length + 1 > capacity || !user_range(buffer, length + 1, true)) {
        return static_cast<u64>(-CU_ERR_INVALID);
    }
    copy_to_user(buffer, g_user_cwd, length + 1);
    return static_cast<u64>(length);
}

u64 sys_chdir(u64 path_address)
{
    char requested[USER_PATH_CAPACITY];
    if (!copy_user_path(path_address, requested, sizeof(requested))) {
        return static_cast<u64>(-CU_ERR_INVALID);
    }
    char path[USER_PATH_CAPACITY];
    if (!resolve_user_path(requested, path, sizeof(path))) {
        return static_cast<u64>(-CU_ERR_INVALID);
    }
    fs::Entry entry;
    if (!fs::lookup(path, entry) || !entry.directory) {
        return static_cast<u64>(-CU_ERR_CAPABILITY);
    }
    usize length = strlen(path);
    if (length + 1 > sizeof(g_user_cwd)) {
        return static_cast<u64>(-CU_ERR_INVALID);
    }
    memcpy(g_user_cwd, path, length + 1);
    return 0;
}

} // namespace

bool run_image_ex(const u8* blob, usize size, const char* arguments,
                  RunResult& result)
{
    result.loaded = false;
    result.faulted = false;
    result.exit_code = 0;
    if (blob == nullptr || size == 0 || size > MAX_IMAGE_BYTES) {
        console::printf("run: invalid image size %llu\n",
                        static_cast<unsigned long long>(size));
        return false;
    }

    while (g_user_busy) {
        thread::yield();
    }
    g_user_busy = true;

    const bool is_poex = size >= 4 && memcmp(blob, "PoEx", 4) == 0;
    const bool is_podl = size >= 4 && memcmp(blob, "PoDL", 4) == 0;
    if (is_podl) {
        console::write("run: PoDL has no entry point\n");
        g_user_busy = false;
        return false;
    }

    g_faulted = false;
    reset_user_state();
    if (arguments != nullptr) {
        usize length = strlen(arguments);
        if (length >= sizeof(g_user_arguments)) {
            length = sizeof(g_user_arguments) - 1;
        }
        memcpy(g_user_arguments, arguments, length);
        g_user_arguments[length] = '\0';
    }
    release_po_images();
    if (!g_space.create()) {
        console::write("run: cannot create the user address space\n");
        g_user_busy = false;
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
        g_user_busy = false;
        return false;
    }
    if (!map_user_stack(g_space, stack)) {
        g_space.release();
        release_po_images();
        g_user_busy = false;
        return false;
    }

    console::write("run: entering ring 3\n");

    g_active_space = &g_space;
    const u64 code = user_enter(entry, stack, g_space.pml4_phys);
    g_active_space = nullptr;

    result.loaded = true;
    result.faulted = g_faulted;
    result.exit_code = code;
    if (g_faulted) {
        console::write("run: user program faulted\n");
    } else {
        console::printf("run: program exited with code %llu\n",
                        static_cast<unsigned long long>(code));
    }

    g_space.release();
    release_po_images();
    g_user_busy = false;
    return true;
}

bool run_image(const u8* blob, usize size)
{
    RunResult result{};
    return run_image_ex(blob, size, "", result) && !result.faulted;
}

bool available()
{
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
    switch (number) {
    case CU_SYS_EXIT:
        user_exit_to_kernel(frame->rdi);
        cpu_halt_forever();
    case CU_SYS_WRITE:
        frame->rax = sys_write(frame->rdi, frame->rsi, frame->rdx);
        return;
    case CU_SYS_OPEN:
        frame->rax = sys_open(frame->rdi, frame->rsi, frame->rdx);
        return;
    case CU_SYS_READ:
        frame->rax = sys_read(frame->rdi, frame->rsi, frame->rdx);
        return;
    case CU_SYS_CLOSE:
        frame->rax = sys_close(frame->rdi);
        return;
    case CU_SYS_SEEK:
        frame->rax = sys_seek(frame->rdi, frame->rsi, frame->rdx);
        return;
    case CU_SYS_STAT:
        frame->rax = sys_stat(frame->rdi, frame->rsi);
        return;
    case CU_SYS_ARGS: {
        const usize length = strlen(g_user_arguments);
        if (length + 1 > frame->rsi ||
            !user_range(frame->rdi, length + 1, true)) {
            frame->rax = static_cast<u64>(-CU_ERR_INVALID);
            return;
        }
        copy_to_user(frame->rdi, g_user_arguments, length + 1);
        frame->rax = length;
        return;
    }
    case CU_SYS_MKDIR: {
        char requested[USER_PATH_CAPACITY];
        char path[USER_PATH_CAPACITY];
        if (!copy_user_path(frame->rdi, requested, sizeof(requested)) ||
            !resolve_user_path(requested, path, sizeof(path)) ||
            !fs::make_directory(path)) {
            frame->rax = static_cast<u64>(-CU_ERR_CAPABILITY);
            return;
        }
        frame->rax = 0;
        return;
    }
    case CU_SYS_UNLINK: {
        char requested[USER_PATH_CAPACITY];
        char path[USER_PATH_CAPACITY];
        if (!copy_user_path(frame->rdi, requested, sizeof(requested)) ||
            !resolve_user_path(requested, path, sizeof(path))) {
            frame->rax = static_cast<u64>(-CU_ERR_INVALID);
            return;
        }
        fs::Entry entry;
        bool ok = false;
        if (fs::lookup(path, entry)) {
            ok = entry.directory ? fs::remove_directory(path)
                                 : fs::remove_file(path);
        }
        frame->rax = ok ? 0 : static_cast<u64>(-CU_ERR_CAPABILITY);
        return;
    }
    case CU_SYS_RENAME: {
        char old_requested[USER_PATH_CAPACITY];
        char new_requested[USER_PATH_CAPACITY];
        char old_path[USER_PATH_CAPACITY];
        char new_path[USER_PATH_CAPACITY];
        if (!copy_user_path(frame->rdi, old_requested, sizeof(old_requested)) ||
            !copy_user_path(frame->rsi, new_requested, sizeof(new_requested)) ||
            !resolve_user_path(old_requested, old_path, sizeof(old_path)) ||
            !resolve_user_path(new_requested, new_path, sizeof(new_path)) ||
            !fs::rename(old_path, new_path)) {
            frame->rax = static_cast<u64>(-CU_ERR_IO);
            return;
        }
        frame->rax = 0;
        return;
    }
    case CU_SYS_TRUNCATE: {
        char requested[USER_PATH_CAPACITY];
        char path[USER_PATH_CAPACITY];
        fs::Entry entry;
        fs::Location location;
        if (!copy_user_path(frame->rdi, requested, sizeof(requested)) ||
            !resolve_user_path(requested, path, sizeof(path)) ||
            !fs::lookup(path, entry, &location) || entry.directory ||
            !fs::truncate(entry, location, static_cast<usize>(frame->rsi))) {
            frame->rax = static_cast<u64>(-CU_ERR_IO);
            return;
        }
        frame->rax = 0;
        return;
    }
    case CU_SYS_LIST:
        frame->rax = sys_list(frame->rdi, frame->rsi, frame->rdx);
        return;
    case CU_SYS_GETCWD:
        frame->rax = sys_getcwd(frame->rdi, frame->rsi);
        return;
    case CU_SYS_CHDIR:
        frame->rax = sys_chdir(frame->rdi);
        return;
    case CU_SYS_TICKS:
        frame->rax = timer::ticks();
        return;
    case CU_SYS_SLEEP: {
        const u64 deadline = timer::ticks() +
            (frame->rdi * 100 + 999) / 1000;
        while (timer::ticks() < deadline) {
            thread::yield();
        }
        frame->rax = 0;
        return;
    }
    case CU_SYS_GETPID: {
        const u32 pid = process::current_pid();
        frame->rax = pid != 0 ? pid : 1;
        return;
    }
    case CU_SYS_ARCH:
        frame->rax = CU_ARCH_X86_64;
        return;
    case CU_SYS_SYS:
        frame->rax = CU_SYS_ABI_CU;
        return;
    default:
        frame->rax = static_cast<u64>(-CU_ERR_INVALID);
        return;
    }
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
