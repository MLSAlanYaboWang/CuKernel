#include "user.hpp"

#include "console.hpp"
#include "cpu.hpp"
#include "cuformat.hpp"
#include "exceptions.hpp"
#include "file.hpp"
#include "fs.hpp"
#include "heap.hpp"
#include "lib.hpp"
#include "memory.hpp"
#include "poformat.hpp"
#include "process.hpp"
#include "thread.hpp"
#include "timer.hpp"
#include "types.hpp"
#include "vmm.hpp"

#include "cu/syscall.h"

extern "C" cu::u64 user_enter(cu::u64 entry, cu::u64 stack, cu::u64 root);
extern "C" void user_exit_to_kernel(cu::u64 code) __attribute__((noreturn));

namespace cu {
namespace user {

namespace {

constexpr u64 USER_MIN_BASE = 0x0000010000000000ULL;  // 1 TiB
constexpr u64 USER_STACK_TOP = 0x0000020000000000ULL; // 2 TiB
constexpr u64 USER_LIB_BASE = USER_MIN_BASE + 0x100000000ULL;
constexpr u64 USER_LIB_SLOT = 0x4000000ULL; // 64 MiB per CuDL
constexpr usize USER_STACK_PAGES = 16;
constexpr u32 MAX_USER_FRAMES = 1024;
constexpr u32 MAX_USER_RANGES = 64;
constexpr usize MAX_IMAGE_BYTES = 8ULL * 1024 * 1024;
constexpr usize USER_PATH_CAPACITY = 280;
constexpr u32 MAX_USER_HANDLES = 16;
constexpr usize MAX_CONSOLE_CHUNK = 1024;
constexpr u32 MAX_USER_IMAGES = 8;
constexpr u32 MAX_PENDING_LIBRARIES = 16;
constexpr u32 MAX_DEPENDENCY_DEPTH = 8;
constexpr usize LIBRARY_NAME = 64;

constexpr u64 DESC_TABLE = 0x3;
constexpr u64 DESC_PAGE = 0x3;
constexpr u64 ATTR_AF = 1ULL << 10;
constexpr u64 ATTR_SH_INNER = 3ULL << 8;
constexpr u64 ATTR_NORMAL = 0ULL << 2;
constexpr u64 ATTR_AP_USER = 1ULL << 6;
constexpr u64 ATTR_READ_ONLY = 1ULL << 7;
constexpr u64 ATTR_PXN = 1ULL << 53;
constexpr u64 ATTR_UXN = 1ULL << 54;
constexpr u64 MASK_TABLE = 0x0000FFFFFFFFF000ULL;

struct Range {
    u64 start;
    u64 end;
};

struct UserSpace {
    u64 root_phys;
    u32 frame_count;
    u32 range_count;
    u64 frames[MAX_USER_FRAMES];
    Range ranges[MAX_USER_RANGES];

    bool create();
    u64 alloc_frame();
    bool map_page(u64 virtual_address, u64 physical, bool writable,
                  bool executable);
    void add_range(u64 start, u64 end);
    bool contains(u64 address, u64 length) const;
    bool overlaps(u64 start, u64 end) const;
    bool translate(u64 address, u64& physical) const;
    void release();
};

struct UserHandle {
    bool used;
    u32 flags;
    usize offset;
    char path[USER_PATH_CAPACITY];
};

UserSpace g_space;
UserSpace* g_active_space = nullptr;
bool g_faulted = false;
bool g_user_busy = false;
UserHandle g_handles[MAX_USER_HANDLES];
char g_user_cwd[USER_PATH_CAPACITY] = "/disk1";
char g_user_arguments[512] = "";

u64* physical_pointer(u64 physical)
{
    return reinterpret_cast<u64*>(static_cast<uptr>(physical));
}

u32 level_index(u64 address, u32 level)
{
    return static_cast<u32>((address >> (12 + 9 * (3 - level))) & 0x1FF);
}

u64 user_attributes(bool writable, bool executable)
{
    u64 attributes = ATTR_AF | ATTR_SH_INNER | ATTR_NORMAL | ATTR_AP_USER;
    if (!writable) {
        attributes |= ATTR_READ_ONLY;
    }
    if (!executable) {
        attributes |= ATTR_PXN | ATTR_UXN;
    }
    return attributes;
}

u64* ensure_table(UserSpace& space, u64* parent, u32 index)
{
    u64 entry = parent[index];
    if ((entry & DESC_TABLE) == DESC_TABLE && entry != 0) {
        return physical_pointer(entry & MASK_TABLE);
    }
    if (entry != 0) {
        return nullptr;
    }
    const u64 frame = space.alloc_frame();
    if (frame == 0) {
        return nullptr;
    }
    parent[index] = (frame & MASK_TABLE) | DESC_TABLE;
    return physical_pointer(frame);
}

bool UserSpace::create()
{
    release();
    root_phys = alloc_frame();
    if (root_phys == 0) {
        return false;
    }
    const u64 kernel_root = vmm::pml4_frame();
    if (kernel_root == 0) {
        release();
        return false;
    }
    memcpy(physical_pointer(root_phys), physical_pointer(kernel_root),
           PAGE_SIZE);
    return true;
}

u64 UserSpace::alloc_frame()
{
    if (frame_count >= MAX_USER_FRAMES) {
        return 0;
    }
    const u64 frame = memory::allocate_frame();
    if (frame == 0) {
        return 0;
    }
    memset(physical_pointer(frame), 0, PAGE_SIZE);
    frames[frame_count++] = frame;
    return frame;
}

bool UserSpace::map_page(u64 virtual_address, u64 physical, bool writable,
                         bool executable)
{
    u64* root = physical_pointer(root_phys);
    u64* table = ensure_table(*this, root, level_index(virtual_address, 0));
    if (table == nullptr) {
        return false;
    }
    for (u32 level = 1; level < 3; ++level) {
        table = ensure_table(*this, table, level_index(virtual_address, level));
        if (table == nullptr) {
            return false;
        }
    }
    table[level_index(virtual_address, 3)] =
        (physical & MASK_TABLE) | DESC_PAGE |
        user_attributes(writable, executable);
    return true;
}

void UserSpace::add_range(u64 start, u64 end)
{
    if (range_count >= MAX_USER_RANGES) {
        return;
    }
    ranges[range_count].start = start;
    ranges[range_count].end = end;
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
        if (address >= ranges[index].start && end <= ranges[index].end) {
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
        if (start < ranges[index].end && ranges[index].start < end) {
            return true;
        }
    }
    return false;
}

bool UserSpace::translate(u64 address, u64& physical) const
{
    if (root_phys == 0) {
        return false;
    }
    const u64* table = physical_pointer(root_phys);
    for (u32 level = 0; level < 3; ++level) {
        const u64 entry = table[level_index(address, level)];
        if ((entry & DESC_TABLE) != DESC_TABLE || entry == 0) {
            return false;
        }
        table = physical_pointer(entry & MASK_TABLE);
    }
    const u64 leaf = table[level_index(address, 3)];
    if ((leaf & DESC_PAGE) != DESC_PAGE || leaf == 0) {
        return false;
    }
    physical = (leaf & MASK_TABLE) + (address & (PAGE_SIZE - 1));
    return true;
}

void UserSpace::release()
{
    for (u32 index = 0; index < frame_count; ++index) {
        memory::release_frame(frames[index]);
    }
    frame_count = 0;
    range_count = 0;
    root_phys = 0;
}

bool load_segments(const cuformat::Image& image, UserSpace& space, u64 base,
                   u64& entry)
{
    for (u32 index = 0; index < image.segment_count; ++index) {
        const cuformat::Segment& segment = image.segments[index];
        const u64 address = image.pie ? base + segment.vaddr : segment.vaddr;
        if (address < USER_MIN_BASE || (address % PAGE_SIZE) != 0) {
            console::printf("run: segment %u is not page-aligned above the "
                            "user base\n",
                            static_cast<unsigned int>(index));
            return false;
        }
        const u64 end = address + segment.mem_size;
        if (end < address ||
            end >= USER_STACK_TOP - USER_STACK_PAGES * PAGE_SIZE) {
            console::write("run: segment overlaps the user stack\n");
            return false;
        }
        if (space.overlaps(address, end)) {
            console::write("run: segments overlap\n");
            return false;
        }
        const u64 pages = (segment.mem_size + PAGE_SIZE - 1) / PAGE_SIZE;
        for (u64 page = 0; page < pages; ++page) {
            const u64 physical = space.alloc_frame();
            if (physical == 0) {
                console::write("run: out of user frames\n");
                return false;
            }
            const bool writable =
                (segment.flags & cuformat::SEGMENT_WRITE) != 0;
            const bool executable =
                (segment.flags & cuformat::SEGMENT_EXEC) != 0;
            if (!space.map_page(address + page * PAGE_SIZE, physical,
                                writable, executable)) {
                console::write("run: cannot map a user segment\n");
                return false;
            }
            const u64 offset = page * PAGE_SIZE;
            if (offset < segment.mem_size && segment.data != nullptr) {
                u64 remaining = segment.mem_size - offset;
                if (remaining > PAGE_SIZE) {
                    remaining = PAGE_SIZE;
                }
                memcpy(physical_pointer(physical),
                       segment.data + static_cast<usize>(offset),
                       static_cast<usize>(remaining));
            }
        }
        space.add_range(address, end);
    }
    entry = image.pie ? base + image.entry_address : image.entry_address;
    return true;
}

bool map_user_stack(UserSpace& space, u64& stack)
{
    const u64 base = USER_STACK_TOP - USER_STACK_PAGES * PAGE_SIZE;
    if (space.overlaps(base, USER_STACK_TOP)) {
        return false;
    }
    for (usize page = 0; page < USER_STACK_PAGES; ++page) {
        const u64 physical = space.alloc_frame();
        if (physical == 0) {
            return false;
        }
        if (!space.map_page(base + page * PAGE_SIZE, physical, true, false)) {
            return false;
        }
    }
    space.add_range(base, USER_STACK_TOP);
    stack = USER_STACK_TOP;
    return true;
}

bool write_user(UserSpace& space, u64 address, const void* source,
                usize length)
{
    const u8* bytes = static_cast<const u8*>(source);
    while (length != 0) {
        u64 physical = 0;
        if (!space.translate(address, physical)) {
            return false;
        }
        usize chunk = PAGE_SIZE - static_cast<usize>(address & (PAGE_SIZE - 1));
        if (chunk > length) {
            chunk = length;
        }
        memcpy(physical_pointer(physical), bytes, chunk);
        address += chunk;
        bytes += chunk;
        length -= chunk;
    }
    return true;
}

bool write_user_word(UserSpace& space, u64 address, u64 value)
{
    return write_user(space, address, &value, sizeof(value));
}

// Builds the AArch64 initial process stack:
//
//     sp -> argc
//           argv[0] .. argv[argc-1]
//           NULL
//           NULL            (empty envp)
//           argument strings
//
// sp is 16-byte aligned, as the AAPCS64 process entry requires.
bool build_initial_stack(UserSpace& space, u64& stack,
                         const char* const* arguments, u32 argument_count)
{
    const u64 stack_base = USER_STACK_TOP - USER_STACK_PAGES * PAGE_SIZE;
    constexpr u32 MAX_STACK_ARGUMENTS = 32;
    if (argument_count > MAX_STACK_ARGUMENTS) {
        console::write("run: too many arguments\n");
        return false;
    }

    u64 string_addresses[MAX_STACK_ARGUMENTS];
    u64 strings_size = 0;
    for (u32 index = 0; index < argument_count; ++index) {
        const char* text = arguments[index] != nullptr ? arguments[index] : "";
        strings_size += strlen(text) + 1;
    }
    const u64 pointer_count = static_cast<u64>(argument_count) + 3;
    const u64 pointer_bytes = pointer_count * sizeof(u64);
    if (strings_size + pointer_bytes + 16 >
        USER_STACK_TOP - stack_base) {
        console::write("run: arguments do not fit on the user stack\n");
        return false;
    }

    u64 cursor = USER_STACK_TOP - strings_size;
    for (u32 index = 0; index < argument_count; ++index) {
        const char* text = arguments[index] != nullptr ? arguments[index] : "";
        const usize length = strlen(text) + 1;
        if (!write_user(space, cursor, text, length)) {
            console::write("run: cannot write the argument strings\n");
            return false;
        }
        string_addresses[index] = cursor;
        cursor += length;
    }

    u64 pointer_area = (USER_STACK_TOP - strings_size - pointer_bytes) &
                       ~static_cast<u64>(0xF);
    if (pointer_area < stack_base) {
        console::write("run: no room for the argument vector\n");
        return false;
    }

    u64 position = pointer_area;
    if (!write_user_word(space, position, argument_count)) {
        return false;
    }
    position += sizeof(u64);
    for (u32 index = 0; index < argument_count; ++index) {
        if (!write_user_word(space, position, string_addresses[index])) {
            return false;
        }
        position += sizeof(u64);
    }
    if (!write_user_word(space, position, 0) ||
        !write_user_word(space, position + sizeof(u64), 0)) {
        return false;
    }

    stack = pointer_area;
    return true;
}

cuformat::Image g_images[MAX_USER_IMAGES];
u64 g_image_bases[MAX_USER_IMAGES];
char g_image_sonames[MAX_USER_IMAGES][LIBRARY_NAME];
bool g_image_library[MAX_USER_IMAGES];
u32 g_image_count = 0;
u32 g_library_count = 0;
char g_pending_sonames[MAX_PENDING_LIBRARIES][LIBRARY_NAME];
u32 g_pending_count = 0;

void release_images()
{
    for (u32 index = 0; index < g_image_count; ++index) {
        cuformat::release(g_images[index]);
    }
    g_image_count = 0;
    g_library_count = 0;
    g_pending_count = 0;
}

void copy_text_name(char* output, usize capacity, const char* source)
{
    usize index = 0;
    if (source != nullptr) {
        while (source[index] != '\0' && index + 1 < capacity) {
            output[index] = source[index];
            ++index;
        }
    }
    output[index] = '\0';
}

bool find_loaded_soname(const char* soname, u32& index)
{
    for (u32 position = 0; position < g_image_count; ++position) {
        if (g_image_library[position] &&
            strcmp(g_image_sonames[position], soname) == 0) {
            index = position;
            return true;
        }
    }
    return false;
}

bool pending_soname(const char* soname)
{
    for (u32 index = 0; index < g_pending_count; ++index) {
        if (strcmp(g_pending_sonames[index], soname) == 0) {
            return true;
        }
    }
    return false;
}

bool push_pending_soname(const char* soname)
{
    if (g_pending_count >= MAX_PENDING_LIBRARIES) {
        return false;
    }
    copy_text_name(g_pending_sonames[g_pending_count], LIBRARY_NAME, soname);
    ++g_pending_count;
    return true;
}

void pop_pending_soname()
{
    if (g_pending_count != 0) {
        --g_pending_count;
    }
}

u64 next_library_base()
{
    return USER_LIB_BASE + static_cast<u64>(g_image_count) * USER_LIB_SLOT;
}

bool resolve_import_symbol(const char* name, u64& address, void*)
{
    address = 0;
    if (name == nullptr) {
        return false;
    }
    for (u32 index = 0; index < g_image_count; ++index) {
        const cuformat::Image& image = g_images[index];
        const u64 base = g_image_bases[index];
        for (u32 export_index = 0; export_index < image.export_count;
             ++export_index) {
            const cuformat::Export& entry = image.exports[export_index];
            if (strcmp(entry.name, name) == 0 &&
                cuformat::symbol_address(image, entry.symbol, base, address)) {
                return true;
            }
        }
        for (u32 symbol_index = 0; symbol_index < image.symbol_count;
             ++symbol_index) {
            const cuformat::Symbol& symbol = image.symbols[symbol_index];
            if ((symbol.flags & 0x1U) != 0 &&
                strcmp(symbol.name, name) == 0 &&
                cuformat::symbol_address(image, symbol_index, base,
                                         address)) {
                return true;
            }
        }
    }
    return false;
}

bool write_user_relocation(u64 address, const void* data, usize size,
                           void* context)
{
    auto* space = static_cast<UserSpace*>(context);
    return space != nullptr && write_user(*space, address, data, size);
}

bool verify_imports(const cuformat::Image& image)
{
    for (u32 index = 0; index < image.import_count; ++index) {
        const cuformat::Import& import = image.imports[index];
        u64 address = 0;
        if (!resolve_import_symbol(import.name, address, nullptr) &&
            !import.weak) {
            console::printf("run: unresolved import %s\n", import.name);
            return false;
        }
    }
    return true;
}

bool apply_all_relocations()
{
    for (u32 index = 0; index < g_image_count; ++index) {
        if (!verify_imports(g_images[index])) {
            return false;
        }
        if (!cuformat::apply_relocations(
                g_images[index], g_image_bases[index],
                resolve_import_symbol, nullptr, write_user_relocation,
                &g_space)) {
            console::printf("run: relocation failed in image %u\n",
                            static_cast<unsigned int>(index));
            return false;
        }
    }
    return true;
}

bool load_cuex(const u8* blob, usize size, UserSpace& space, u64 base_hint,
               bool library, const char* soname, u64& entry,
               bool plang_entry)
{
    if (g_image_count >= MAX_USER_IMAGES) {
        return false;
    }
    cuformat::Image& image = g_images[g_image_count];
    const char* error = nullptr;
    if (!cuformat::load(blob, size, image, &error)) {
        console::printf("run: %s\n",
                        error != nullptr ? error : cuformat::last_error());
        return false;
    }
    if (image.arch != 0 && image.arch != 2) {
        console::printf("run: image targets arch %u, this is aarch64\n",
                        static_cast<unsigned int>(image.arch));
        cuformat::release(image);
        return false;
    }
    if (library && image.kind != cuformat::KIND_CUDL) {
        console::write("run: library member is not a CuDL\n");
        cuformat::release(image);
        return false;
    }
    if (!library && image.kind != cuformat::KIND_CUEX) {
        console::write("run: entry member is not a CuEx\n");
        cuformat::release(image);
        return false;
    }
    u64 base = image.pie ? base_hint : 0;
    if (image.pie && base == 0) {
        base = next_library_base();
    }
    u64 image_entry = 0;
    if (!load_segments(image, space, base, image_entry)) {
        cuformat::release(image);
        return false;
    }
    if (plang_entry) {
        u64 main_address = 0;
        if (!cuformat::find_symbol(image, poformat::PLANG_ENTRY_SYMBOL,
                                   main_address)) {
            console::write("run: PLang image does not export main\n");
            cuformat::release(image);
            return false;
        }
        image_entry = base + main_address;
    }
    g_image_bases[g_image_count] = base;
    g_image_library[g_image_count] = library;
    copy_text_name(g_image_sonames[g_image_count], LIBRARY_NAME,
                   soname != nullptr ? soname : "");
    ++g_image_count;
    if (library) {
        ++g_library_count;
    }
    entry = image_entry;
    return true;
}

bool load_dependency(const char* soname, u32 depth);

bool load_dependencies(const cuformat::Image& image, u32 depth)
{
    for (u32 index = 0; index < image.dependency_count; ++index) {
        const cuformat::Dependency& dependency = image.dependencies[index];
        if (!load_dependency(dependency.soname, depth + 1) &&
            !dependency.weak) {
            return false;
        }
    }
    return true;
}

bool load_dependency(const char* soname, u32 depth)
{
    if (soname == nullptr || soname[0] == '\0') {
        return false;
    }
    u32 loaded = 0;
    if (find_loaded_soname(soname, loaded)) {
        return true;
    }
    if (depth > MAX_DEPENDENCY_DEPTH) {
        console::printf("run: dependency %s is too deep\n", soname);
        return false;
    }
    if (pending_soname(soname)) {
        console::printf("run: dependency cycle at %s\n", soname);
        return false;
    }
    if (!push_pending_soname(soname)) {
        return false;
    }

    char path[280];
    char found_path[280];
    found_path[0] = '\0';
    const char* directories[4] = {"/disk1/lib/", "/system/lib/",
                                  "/disk1/", "/system/"};
    for (u32 index = 0; index < 4 && found_path[0] == '\0'; ++index) {
        usize position = 0;
        const char* prefix = directories[index];
        while (*prefix != '\0' && position + 1 < sizeof(path)) {
            path[position++] = *prefix++;
        }
        usize name_index = 0;
        while (soname[name_index] != '\0' &&
               position + 1 < sizeof(path)) {
            path[position++] = soname[name_index++];
        }
        path[position] = '\0';
        if (soname[name_index] != '\0') {
            continue;
        }
        File candidate(File::DiskFile, path);
        if (candidate.open()) {
            candidate.close();
            copy_text_name(found_path, sizeof(found_path), path);
        }
    }
    if (found_path[0] == '\0') {
        console::printf("run: cannot find library %s\n", soname);
        pop_pending_soname();
        return false;
    }
    File file(File::DiskFile, found_path);
    if (!file.open()) {
        pop_pending_soname();
        return false;
    }
    const usize size = file.size();
    if (size == 0 || size > MAX_IMAGE_BYTES) {
        file.close();
        pop_pending_soname();
        return false;
    }
    u8* blob = static_cast<u8*>(heap::allocate(size));
    if (blob == nullptr) {
        file.close();
        pop_pending_soname();
        return false;
    }
    const isize read = file.read(blob, size);
    file.close();
    if (read != static_cast<isize>(size)) {
        heap::deallocate(blob);
        pop_pending_soname();
        return false;
    }
    u64 ignored_entry = 0;
    const bool ok = load_cuex(blob, size, g_space, next_library_base(), true,
                              soname, ignored_entry, false);
    heap::deallocate(blob);
    if (!ok) {
        pop_pending_soname();
        return false;
    }
    if (!load_dependencies(g_images[g_image_count - 1], depth)) {
        pop_pending_soname();
        return false;
    }
    pop_pending_soname();
    return true;
}

bool load_po(const u8* blob, usize size, UserSpace& space, u64& entry)
{
    poformat::Package package;
    if (!poformat::parse(blob, size, package)) {
        console::printf("run: %s\n", poformat::last_error());
        return false;
    }
    if (package.kind != poformat::KIND_POEX || package.entry_index >=
                                                  package.member_count) {
        console::write("run: PoDL has no entry point\n");
        return false;
    }
    const poformat::Member& member = package.members[package.entry_index];
    if (member.kind != poformat::MEMBER_CUEX) {
        console::write("run: only CuEx entry members are supported\n");
        return false;
    }
    const bool plang = package.header != nullptr &&
                       (package.header->flags & poformat::FLAG_PLANG) != 0;
    const u64 base = member.image_base != 0 ? member.image_base
                                            : USER_MIN_BASE;
    if (!load_cuex(member.data, static_cast<usize>(member.size), space, base,
                   false, nullptr, entry, plang)) {
        return false;
    }
    return load_dependencies(g_images[g_image_count - 1], 0);
}

void reset_user_state()
{
    for (u32 index = 0; index < MAX_USER_HANDLES; ++index) {
        g_handles[index].used = false;
    }
    memcpy(g_user_cwd, "/disk1", 7);
    g_user_arguments[0] = '\0';
}

bool copy_user_path(u64 address, char* output, usize capacity)
{
    if (capacity == 0 || g_active_space == nullptr) {
        return false;
    }
    usize length = 0;
    while (length + 1 < capacity) {
        if (!g_active_space->contains(address + length, 1)) {
            return false;
        }
        char value = 0;
        memcpy(&value, reinterpret_cast<const void*>(
                           static_cast<uptr>(address + length)), 1);
        output[length++] = value;
        if (value == '\0') {
            return true;
        }
    }
    output[capacity - 1] = '\0';
    return false;
}

bool resolve_user_path(const char* input, char* output, usize capacity)
{
    if (input == nullptr || capacity < 2) {
        return false;
    }
    usize position = 0;
    if (input[0] != '/') {
        usize length = strlen(g_user_cwd);
        if (length + 1 > capacity) {
            return false;
        }
        memcpy(output, g_user_cwd, length);
        position = length;
        if (position + 1 < capacity && output[position - 1] != '/') {
            output[position++] = '/';
        }
    }
    usize index = 0;
    while (input[index] != '\0' && position + 1 < capacity) {
        output[position++] = input[index++];
    }
    output[position] = '\0';
    return input[index] == '\0';
}

bool user_range(u64 address, u64 length)
{
    return g_active_space != nullptr && g_active_space->contains(address,
                                                                 length);
}

void copy_to_user(u64 address, const void* source, usize length)
{
    memcpy(reinterpret_cast<void*>(static_cast<uptr>(address)), source,
           length);
}

void copy_from_user(void* destination, u64 address, usize length)
{
    memcpy(destination,
           reinterpret_cast<const void*>(static_cast<uptr>(address)), length);
}

UserHandle* find_handle(u64 descriptor)
{
    if (descriptor == 0 || descriptor > MAX_USER_HANDLES) {
        return nullptr;
    }
    UserHandle& handle = g_handles[descriptor - 1];
    return handle.used ? &handle : nullptr;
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
    copy_to_user(context->buffer + context->used, header, 4);
    copy_to_user(context->buffer + context->used + 4, entry.name, name_length);
    context->used += record;
    return true;
}

u64 sys_write(u64 descriptor, u64 buffer, u64 length)
{
    if (!user_range(buffer, length)) {
        return static_cast<u64>(-CU_ERR_INVALID);
    }
    if (length > 64 * 1024) {
        return static_cast<u64>(-CU_ERR_BOUNDS);
    }
    if (descriptor == 1 || descriptor == 2) {
        char chunk[MAX_CONSOLE_CHUNK];
        usize written = 0;
        while (written < length) {
            usize amount = length - written;
            if (amount > MAX_CONSOLE_CHUNK) {
                amount = MAX_CONSOLE_CHUNK;
            }
            copy_from_user(chunk, buffer + written, amount);
            for (usize index = 0; index < amount; ++index) {
                console::put(chunk[index]);
            }
            written += amount;
        }
        return length;
    }
    UserHandle* handle = find_handle(descriptor);
    if (handle == nullptr) {
        return static_cast<u64>(-CU_ERR_INVALID);
    }
    File file(File::DiskFile, handle->path);
    if (!file.open() || !file.seek(handle->offset)) {
        return static_cast<u64>(-CU_ERR_IO);
    }
    isize result;
    {
        // The current user page table is active, so the kernel can read the
        // user buffer through its EL1 mapping.
        result = file.write(reinterpret_cast<const void*>(
                                static_cast<uptr>(buffer)), length);
    }
    file.close();
    if (result <= 0) {
        return static_cast<u64>(-CU_ERR_IO);
    }
    handle->offset += static_cast<usize>(result);
    return static_cast<u64>(result);
}

u64 sys_read(u64 descriptor, u64 buffer, u64 length)
{
    UserHandle* handle = find_handle(descriptor);
    if (handle == nullptr || !user_range(buffer, length)) {
        return static_cast<u64>(-CU_ERR_INVALID);
    }
    File file(File::DiskFile, handle->path);
    if (!file.open() || !file.seek(handle->offset)) {
        return static_cast<u64>(-CU_ERR_IO);
    }
    const isize result =
        file.read(reinterpret_cast<void*>(static_cast<uptr>(buffer)), length);
    file.close();
    if (result < 0) {
        return static_cast<u64>(-CU_ERR_IO);
    }
    handle->offset += static_cast<usize>(result);
    return static_cast<u64>(result);
}

u64 sys_open(u64 path_address, u64 flags, u64 mode)
{
    (void)mode;
    char requested[USER_PATH_CAPACITY];
    char path[USER_PATH_CAPACITY];
    if (!copy_user_path(path_address, requested, sizeof(requested)) ||
        !resolve_user_path(requested, path, sizeof(path))) {
        return static_cast<u64>(-CU_ERR_INVALID);
    }
    fs::Entry entry;
    if (!fs::lookup(path, entry)) {
        if ((flags & CU_O_CREAT) == 0 || !fs::create_file(path)) {
            return static_cast<u64>(-CU_ERR_IO);
        }
    } else if (entry.directory) {
        return static_cast<u64>(-CU_ERR_INVALID);
    }
    for (u32 index = 0; index < MAX_USER_HANDLES; ++index) {
        if (g_handles[index].used) {
            continue;
        }
        g_handles[index].used = true;
        g_handles[index].flags = static_cast<u32>(flags);
        g_handles[index].offset = 0;
        usize length = strlen(path);
        if (length + 1 > sizeof(g_handles[index].path)) {
            return static_cast<u64>(-CU_ERR_BOUNDS);
        }
        memcpy(g_handles[index].path, path, length + 1);
        if ((flags & CU_O_APPEND) != 0) {
            File file(File::DiskFile, path);
            if (file.open()) {
                g_handles[index].offset = file.size();
                file.close();
            }
        }
        if ((flags & CU_O_TRUNC) != 0) {
            File file(File::DiskFile, path);
            if (file.open()) {
                (void)file.truncate(0);
                file.close();
            }
        }
        return index + 1;
    }
    return static_cast<u64>(-CU_ERR_NOMEM);
}

u64 sys_close(u64 descriptor)
{
    UserHandle* handle = find_handle(descriptor);
    if (handle == nullptr) {
        return static_cast<u64>(-CU_ERR_INVALID);
    }
    *handle = UserHandle{};
    return 0;
}

u64 sys_seek(u64 descriptor, u64 offset, u64 whence)
{
    UserHandle* handle = find_handle(descriptor);
    if (handle == nullptr) {
        return static_cast<u64>(-CU_ERR_INVALID);
    }
    isize base = 0;
    if (whence == CU_SEEK_END) {
        File file(File::DiskFile, handle->path);
        if (!file.open()) {
            return static_cast<u64>(-CU_ERR_IO);
        }
        base = static_cast<isize>(file.size());
        file.close();
    } else if (whence == CU_SEEK_CUR) {
        base = static_cast<isize>(handle->offset);
    } else if (whence != CU_SEEK_SET) {
        return static_cast<u64>(-CU_ERR_INVALID);
    }
    const isize position = base + static_cast<isize>(offset);
    if (position < 0) {
        return static_cast<u64>(-CU_ERR_INVALID);
    }
    handle->offset = static_cast<usize>(position);
    return static_cast<u64>(handle->offset);
}

u64 sys_stat(u64 path_address, u64 stat_address)
{
    char requested[USER_PATH_CAPACITY];
    char path[USER_PATH_CAPACITY];
    if (!copy_user_path(path_address, requested, sizeof(requested)) ||
        !resolve_user_path(requested, path, sizeof(path)) ||
        !user_range(stat_address, sizeof(CuStat))) {
        return static_cast<u64>(-CU_ERR_INVALID);
    }
    fs::Entry entry;
    if (!fs::lookup(path, entry)) {
        return static_cast<u64>(-CU_ERR_IO);
    }
    CuStat status{};
    status.mode = entry.directory ? 2 : 1;
    status.size = entry.size;
    const char* name = entry.name;
    usize length = strlen(name);
    if (length >= CU_STAT_NAME) {
        length = CU_STAT_NAME - 1;
    }
    memcpy(status.name, name, length);
    copy_to_user(stat_address, &status, sizeof(status));
    return 0;
}

u64 sys_list(u64 path_address, u64 buffer, u64 capacity)
{
    char requested[USER_PATH_CAPACITY];
    char path[USER_PATH_CAPACITY];
    if (!copy_user_path(path_address, requested, sizeof(requested)) ||
        !resolve_user_path(requested, path, sizeof(path)) ||
        !user_range(buffer, capacity)) {
        return static_cast<u64>(-CU_ERR_INVALID);
    }
    ListContext context{};
    context.buffer = buffer;
    context.capacity = static_cast<usize>(capacity);
    if (!fs::list(path, list_callback, &context)) {
        return static_cast<u64>(-CU_ERR_IO);
    }
    if (context.overflow) {
        return static_cast<u64>(-CU_ERR_NOMEM);
    }
    return static_cast<u64>(context.used);
}

u64 sys_getcwd(u64 buffer, u64 capacity)
{
    const usize length = strlen(g_user_cwd);
    if (length + 1 > capacity || !user_range(buffer, length + 1)) {
        return static_cast<u64>(-CU_ERR_INVALID);
    }
    copy_to_user(buffer, g_user_cwd, length + 1);
    return static_cast<u64>(length);
}

u64 sys_chdir(u64 path_address)
{
    char requested[USER_PATH_CAPACITY];
    char path[USER_PATH_CAPACITY];
    if (!copy_user_path(path_address, requested, sizeof(requested)) ||
        !resolve_user_path(requested, path, sizeof(path))) {
        return static_cast<u64>(-CU_ERR_INVALID);
    }
    fs::Entry entry;
    if (!fs::lookup(path, entry) || !entry.directory) {
        return static_cast<u64>(-CU_ERR_IO);
    }
    usize length = strlen(path);
    if (length + 1 > sizeof(g_user_cwd)) {
        return static_cast<u64>(-CU_ERR_BOUNDS);
    }
    memcpy(g_user_cwd, path, length + 1);
    return 0;
}

} // namespace

void syscall(ExceptionFrame* frame)
{
    if (frame == nullptr) {
        return;
    }
    const u64 number = frame->x[8];
    switch (number) {
    case CU_SYS_EXIT:
        user_exit_to_kernel(frame->x[0]);
        cpu_halt_forever();
    case CU_SYS_WRITE:
        frame->x[0] = sys_write(frame->x[0], frame->x[1], frame->x[2]);
        return;
    case CU_SYS_OPEN:
        frame->x[0] = sys_open(frame->x[0], frame->x[1], frame->x[2]);
        return;
    case CU_SYS_READ:
        frame->x[0] = sys_read(frame->x[0], frame->x[1], frame->x[2]);
        return;
    case CU_SYS_CLOSE:
        frame->x[0] = sys_close(frame->x[0]);
        return;
    case CU_SYS_SEEK:
        frame->x[0] = sys_seek(frame->x[0], frame->x[1], frame->x[2]);
        return;
    case CU_SYS_STAT:
        frame->x[0] = sys_stat(frame->x[0], frame->x[1]);
        return;
    case CU_SYS_ARGS: {
        const usize length = strlen(g_user_arguments);
        if (length + 1 > frame->x[1] ||
            !user_range(frame->x[0], length + 1)) {
            frame->x[0] = static_cast<u64>(-CU_ERR_INVALID);
            return;
        }
        copy_to_user(frame->x[0], g_user_arguments, length + 1);
        frame->x[0] = length;
        return;
    }
    case CU_SYS_MKDIR: {
        char requested[USER_PATH_CAPACITY];
        char path[USER_PATH_CAPACITY];
        if (!copy_user_path(frame->x[0], requested, sizeof(requested)) ||
            !resolve_user_path(requested, path, sizeof(path)) ||
            !fs::make_directory(path)) {
            frame->x[0] = static_cast<u64>(-CU_ERR_IO);
            return;
        }
        frame->x[0] = 0;
        return;
    }
    case CU_SYS_UNLINK: {
        char requested[USER_PATH_CAPACITY];
        char path[USER_PATH_CAPACITY];
        fs::Entry entry;
        if (!copy_user_path(frame->x[0], requested, sizeof(requested)) ||
            !resolve_user_path(requested, path, sizeof(path)) ||
            !fs::lookup(path, entry)) {
            frame->x[0] = static_cast<u64>(-CU_ERR_INVALID);
            return;
        }
        const bool ok = entry.directory ? fs::remove_directory(path)
                                        : fs::remove_file(path);
        frame->x[0] = ok ? 0 : static_cast<u64>(-CU_ERR_IO);
        return;
    }
    case CU_SYS_RENAME: {
        char old_requested[USER_PATH_CAPACITY];
        char new_requested[USER_PATH_CAPACITY];
        char old_path[USER_PATH_CAPACITY];
        char new_path[USER_PATH_CAPACITY];
        if (!copy_user_path(frame->x[0], old_requested,
                            sizeof(old_requested)) ||
            !copy_user_path(frame->x[1], new_requested,
                            sizeof(new_requested)) ||
            !resolve_user_path(old_requested, old_path, sizeof(old_path)) ||
            !resolve_user_path(new_requested, new_path, sizeof(new_path)) ||
            !fs::rename(old_path, new_path)) {
            frame->x[0] = static_cast<u64>(-CU_ERR_IO);
            return;
        }
        frame->x[0] = 0;
        return;
    }
    case CU_SYS_TRUNCATE: {
        char requested[USER_PATH_CAPACITY];
        char path[USER_PATH_CAPACITY];
        fs::Entry entry;
        fs::Location location;
        if (!copy_user_path(frame->x[0], requested, sizeof(requested)) ||
            !resolve_user_path(requested, path, sizeof(path)) ||
            !fs::lookup(path, entry, &location) || entry.directory ||
            !fs::truncate(entry, location, static_cast<usize>(frame->x[1]))) {
            frame->x[0] = static_cast<u64>(-CU_ERR_IO);
            return;
        }
        frame->x[0] = 0;
        return;
    }
    case CU_SYS_LIST:
        frame->x[0] = sys_list(frame->x[0], frame->x[1], frame->x[2]);
        return;
    case CU_SYS_GETCWD:
        frame->x[0] = sys_getcwd(frame->x[0], frame->x[1]);
        return;
    case CU_SYS_CHDIR:
        frame->x[0] = sys_chdir(frame->x[0]);
        return;
    case CU_SYS_TICKS:
        frame->x[0] = timer::ticks();
        return;
    case CU_SYS_SLEEP: {
        const u64 deadline = timer::ticks() +
                             (frame->x[0] * 100 + 999) / 1000;
        while (timer::ticks() < deadline) {
            thread::yield();
        }
        frame->x[0] = 0;
        return;
    }
    case CU_SYS_GETPID: {
        const u32 pid = process::current_pid();
        frame->x[0] = pid != 0 ? pid : 1;
        return;
    }
    case CU_SYS_ARCH:
        frame->x[0] = CU_ARCH_AARCH64;
        return;
    case CU_SYS_SYS:
        frame->x[0] = CU_SYS_ABI_CU;
        return;
    default:
        frame->x[0] = static_cast<u64>(-CU_ERR_INVALID);
        return;
    }
}

[[noreturn]] void fault(ExceptionFrame* frame)
{
    g_faulted = true;
    if (frame != nullptr) {
        console::printf("run: user fault at ELR=0x%llx SPSR=0x%llx\n",
                        static_cast<unsigned long long>(frame->elr),
                        static_cast<unsigned long long>(frame->spsr));
    }
    user_exit_to_kernel(0);
    cpu_halt_forever();
}

bool run_image_impl(const u8* blob, usize size,
                    const char* const* arguments, u32 argument_count,
                    RunResult& result)
{
    result.loaded = false;
    result.faulted = false;
    result.exit_code = 127;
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
    usize flattened = 0;
    for (u32 index = 0; index < argument_count; ++index) {
        const char* text = arguments[index] != nullptr ? arguments[index] : "";
        if (index != 0 && flattened + 1 < sizeof(g_user_arguments)) {
            g_user_arguments[flattened++] = ' ';
        }
        while (*text != '\0' && flattened + 1 < sizeof(g_user_arguments)) {
            g_user_arguments[flattened++] = *text++;
        }
    }
    g_user_arguments[flattened] = '\0';

    release_images();
    if (!g_space.create()) {
        console::write("run: cannot create the user address space\n");
        g_user_busy = false;
        return false;
    }
    u64 entry = 0;
    bool loaded = is_poex
                      ? load_po(blob, size, g_space, entry)
                      : load_cuex(blob, size, g_space, USER_MIN_BASE, false,
                                  nullptr, entry, false);
    if (loaded && !is_poex) {
        loaded = load_dependencies(g_images[g_image_count - 1], 0);
    }
    if (loaded) {
        loaded = apply_all_relocations();
    }
    if (!loaded) {
        g_space.release();
        release_images();
        g_user_busy = false;
        return false;
    }
    u64 stack = 0;
    if (!map_user_stack(g_space, stack) ||
        !build_initial_stack(g_space, stack, arguments, argument_count)) {
        g_space.release();
        release_images();
        g_user_busy = false;
        return false;
    }

    console::write("run: entering EL0\n");
    g_active_space = &g_space;
    const u64 code = user_enter(entry, stack, g_space.root_phys);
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
    release_images();
    g_user_busy = false;
    return true;
}

bool run_image_argv(const u8* blob, usize size,
                    const char* const* arguments, u32 argument_count,
                    RunResult& result)
{
    return run_image_impl(blob, size, arguments, argument_count, result);
}

bool run_image_ex(const u8* blob, usize size, const char* arguments,
                  RunResult& result)
{
    char storage[1024];
    const char* argv[32];
    u32 argc = 0;
    usize length = 0;
    if (arguments != nullptr) {
        while (arguments[length] != '\0' && length + 1 < sizeof(storage)) {
            storage[length] = arguments[length];
            ++length;
        }
    }
    storage[length] = '\0';

    usize index = 0;
    while (storage[index] != '\0' && argc < 32) {
        while (storage[index] == ' ') {
            ++index;
        }
        if (storage[index] == '\0') {
            break;
        }
        argv[argc++] = &storage[index];
        while (storage[index] != '\0' && storage[index] != ' ') {
            ++index;
        }
        if (storage[index] == ' ') {
            storage[index++] = '\0';
        }
    }
    return run_image_impl(blob, size, argv, argc, result);
}

bool run_image(const u8* blob, usize size)
{
    RunResult result{};
    return run_image_impl(blob, size, nullptr, 0, result) &&
           !result.faulted;
}

bool available()
{
    return true;
}

bool run(const char* path, const char* const* arguments,
         u32 argument_count)
{
    if (path == nullptr) {
        return false;
    }
    File file(File::DiskFile, path);
    if (!file.open() || !file.is_open()) {
        console::printf("run: cannot open %s\n", path);
        return false;
    }
    const usize size = file.size();
    if (size == 0 || size > MAX_IMAGE_BYTES) {
        file.close();
        return false;
    }
    u8* blob = static_cast<u8*>(heap::allocate(size));
    if (blob == nullptr) {
        file.close();
        return false;
    }
    const isize read = file.read(blob, size);
    file.close();
    if (read != static_cast<isize>(size)) {
        heap::deallocate(blob);
        return false;
    }
    const char* fallback[1] = {path};
    if (arguments == nullptr || argument_count == 0) {
        arguments = fallback;
        argument_count = 1;
    }
    RunResult result{};
    const bool ok = run_image_impl(blob, size, arguments, argument_count,
                                   result) &&
                    !result.faulted;
    heap::deallocate(blob);
    return ok;
}

} // namespace user
} // namespace cu

extern "C" void aarch64_user_sync_dispatch(cu::ExceptionFrame* frame)
{
    if (frame == nullptr) {
        cpu_halt_forever();
    }
    cu::u64 esr = 0;
    asm volatile("mrs %0, esr_el1" : "=r"(esr));
    const cu::u32 ec = static_cast<cu::u32>(esr >> 26);
    if (ec == 0x15) { // SVC from EL0
        cu::user::syscall(frame);
        return;
    }
    if (ec == 0x20 || ec == 0x24 || ec == 0x21 || ec == 0x25) {
        cu::user::fault(frame);
    }
    cu::user::fault(frame);
}
