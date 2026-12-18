#include "driver.hpp"

#include "cuformat.hpp"
#include "file.hpp"
#include "fs.hpp"
#include "heap.hpp"
#include "lib.hpp"

namespace cu {
namespace driver {

namespace {

constexpr usize MAX_PACKAGE_BYTES = 8ULL * 1024 * 1024;
constexpr usize DRIVER_TEXT = 512;

Info g_drivers[MAX_DRIVERS];
u32 g_driver_count = 0;
char g_error[128] = "no error";

void set_error(const char* text)
{
    usize index = 0;
    if (text != nullptr) {
        while (text[index] != '\0' && index + 1 < sizeof(g_error)) {
            g_error[index] = text[index];
            ++index;
        }
    }
    g_error[index] = '\0';
}

void copy_text(char* output, usize capacity, const char* source)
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

bool ends_with(const char* text, const char* suffix)
{
    const usize text_length = strlen(text);
    const usize suffix_length = strlen(suffix);
    if (suffix_length > text_length) {
        return false;
    }
    for (usize index = 0; index < suffix_length; ++index) {
        if (text[text_length - suffix_length + index] != suffix[index]) {
            return false;
        }
    }
    return true;
}

void stem_of(const char* path, char* output, usize capacity)
{
    const char* name = path;
    for (const char* scan = path; *scan != '\0'; ++scan) {
        if (*scan == '/') {
            name = scan + 1;
        }
    }
    usize length = 0;
    while (name[length] != '\0' && name[length] != '.' &&
           length + 1 < capacity) {
        output[length] = name[length];
        ++length;
    }
    output[length] = '\0';
}

u32 native_arch()
{
#if defined(__x86_64__)
    return 1;
#elif defined(__aarch64__)
    return 2;
#else
    return 0;
#endif
}

const char* arch_prefix()
{
#if defined(__x86_64__)
    return "x86_64/";
#else
    return "aarch64/";
#endif
}

struct PayloadScan {
    const char* prefix;
    u64 size;
    bool found;
};

bool payload_visitor(const char* path, u64 size, void* raw)
{
    auto* scan = static_cast<PayloadScan*>(raw);
    const usize prefix = strlen(scan->prefix);
    if (strncmp(path, scan->prefix, prefix) != 0 ||
        !ends_with(path, ".drv")) {
        return true;
    }
    scan->size = size;
    scan->found = true;
    return false;
}

const char* find_value(const char* text, const char* key, char* output,
                       usize capacity)
{
    const usize key_length = strlen(key);
    const char* line = text;
    while (line != nullptr && *line != '\0') {
        const char* end = line;
        while (*end != '\0' && *end != '\n') {
            ++end;
        }
        if (static_cast<usize>(end - line) > key_length &&
            line[key_length] == '=') {
            bool matches = true;
            for (usize index = 0; index < key_length; ++index) {
                if (line[index] != key[index]) {
                    matches = false;
                    break;
                }
            }
            if (matches) {
                const char* value = line + key_length + 1;
                usize length = 0;
                while (value + length < end && value[length] != '\r' &&
                       length + 1 < capacity) {
                    output[length] = value[length];
                    ++length;
                }
                output[length] = '\0';
                return output;
            }
        }
        line = *end == '\n' ? end + 1 : end;
    }
    return nullptr;
}

bool parse_package(const char* path)
{
    if (g_driver_count >= MAX_DRIVERS) {
        set_error("driver registry is full");
        return false;
    }
    File file(File::DiskFile, path);
    if (!file.open()) {
        set_error("cannot open driver package");
        return false;
    }
    const usize size = file.size();
    if (size == 0 || size > MAX_PACKAGE_BYTES) {
        file.close();
        set_error("invalid driver package size");
        return false;
    }
    u8* blob = static_cast<u8*>(heap::allocate(size));
    if (blob == nullptr) {
        file.close();
        set_error("out of memory for driver package");
        return false;
    }
    const isize read = file.read(blob, size);
    file.close();
    if (read != static_cast<isize>(size)) {
        heap::deallocate(blob);
        set_error("short read from driver package");
        return false;
    }

    Info info{};
    char description[128] = "";
    usize written = 0;
    if (cuformat::extract_member(blob, size, "description",
                                 reinterpret_cast<u8*>(description),
                                 sizeof(description) - 1, written)) {
        description[written] = '\0';
    }
    char driver_text[DRIVER_TEXT] = "";
    if (cuformat::extract_member(blob, size, "driver.tab",
                                 reinterpret_cast<u8*>(driver_text),
                                 sizeof(driver_text) - 1, written)) {
        driver_text[written] = '\0';
    }
    PayloadScan payload{arch_prefix(), 0, false};
    (void)cuformat::visit_members(blob, size, payload_visitor, &payload);
    heap::deallocate(blob);

    char name[MAX_NAME] = "";
    stem_of(path, name, sizeof(name));
    copy_text(info.name, sizeof(info.name), name);
    char version[MAX_VERSION] = "";
    if (find_value(driver_text, "version", version, sizeof(version)) ==
        nullptr) {
        copy_text(version, sizeof(version), "1.0");
    }
    copy_text(info.version, sizeof(info.version), version);
    copy_text(info.description, sizeof(info.description), description);
    info.arch = native_arch();
    info.payload_size = payload.size;
    info.flags = FLAG_VALIDATED;
    if (payload.found) {
        info.flags |= FLAG_PRESENT;
    }
    g_drivers[g_driver_count++] = info;
    return true;
}

struct DirectoryScan {
    const char* directory;
    u32 found;
};

bool directory_entry(const fs::Entry& entry, void* raw)
{
    auto* scan = static_cast<DirectoryScan*>(raw);
    if (entry.directory || !ends_with(entry.name, ".cudv")) {
        return true;
    }
    char path[280];
    usize position = 0;
    const char* prefix = scan->directory;
    while (*prefix != '\0' && position + 1 < sizeof(path)) {
        path[position++] = *prefix++;
    }
    if (position != 0 && path[position - 1] != '/' &&
        position + 1 < sizeof(path)) {
        path[position++] = '/';
    }
    usize index = 0;
    while (entry.name[index] != '\0' && position + 1 < sizeof(path)) {
        path[position++] = entry.name[index++];
    }
    path[position] = '\0';
    if (parse_package(path)) {
        ++scan->found;
    }
    return true;
}

} // namespace

bool initialize()
{
    for (u32 index = 0; index < MAX_DRIVERS; ++index) {
        g_drivers[index] = Info{};
    }
    g_driver_count = 0;
    set_error("no error");
    return true;
}

u32 scan()
{
    char loaded[MAX_DRIVERS][MAX_NAME];
    u32 loaded_count = 0;
    for (u32 index = 0; index < g_driver_count && loaded_count < MAX_DRIVERS;
         ++index) {
        if ((g_drivers[index].flags & FLAG_LOADED) != 0) {
            copy_text(loaded[loaded_count++], MAX_NAME, g_drivers[index].name);
        }
    }

    initialize();
    const char* directories[5] = {
        "/system/drivers",
        "/disk1/system/drivers",
        "/disk1/drivers",
        "/disk1",
        "/software/drivers",
    };
    for (u32 index = 0; index < 5; ++index) {
        DirectoryScan scan{directories[index], 0};
        (void)fs::list(directories[index], directory_entry, &scan);
    }

    // A rescan must not silently unload a driver that was loaded earlier.
    for (u32 loaded_index = 0; loaded_index < loaded_count; ++loaded_index) {
        for (u32 index = 0; index < g_driver_count; ++index) {
            if (strcmp(g_drivers[index].name, loaded[loaded_index]) == 0) {
                g_drivers[index].flags |= FLAG_LOADED;
                break;
            }
        }
    }
    return g_driver_count;
}

u32 count()
{
    return g_driver_count;
}

bool info(u32 index, Info& out)
{
    if (index >= g_driver_count) {
        return false;
    }
    out = g_drivers[index];
    return true;
}

bool find(const char* name, Info& out)
{
    if (name == nullptr) {
        return false;
    }
    for (u32 index = 0; index < g_driver_count; ++index) {
        if (strcmp(g_drivers[index].name, name) == 0) {
            out = g_drivers[index];
            return true;
        }
    }
    return false;
}

bool load(const char* name)
{
    if (name == nullptr) {
        set_error("driver name is missing");
        return false;
    }
    for (u32 index = 0; index < g_driver_count; ++index) {
        Info& entry = g_drivers[index];
        if (strcmp(entry.name, name) != 0) {
            continue;
        }
        if ((entry.flags & FLAG_VALIDATED) == 0) {
            set_error("driver package is not valid");
            return false;
        }
        if ((entry.flags & FLAG_PRESENT) == 0) {
            set_error("driver has no payload for this architecture");
            return false;
        }
        entry.flags |= FLAG_LOADED;
        set_error("no error");
        return true;
    }
    set_error("driver is not registered");
    return false;
}

bool unload(const char* name)
{
    if (name == nullptr) {
        set_error("driver name is missing");
        return false;
    }
    for (u32 index = 0; index < g_driver_count; ++index) {
        Info& entry = g_drivers[index];
        if (strcmp(entry.name, name) != 0) {
            continue;
        }
        if ((entry.flags & FLAG_LOADED) == 0) {
            set_error("driver is not loaded");
            return false;
        }
        entry.flags &= ~FLAG_LOADED;
        set_error("no error");
        return true;
    }
    set_error("driver is not registered");
    return false;
}

const char* last_error()
{
    return g_error;
}

} // namespace driver
} // namespace cu
