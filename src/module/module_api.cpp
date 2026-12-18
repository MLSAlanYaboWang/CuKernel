#include "module_api.hpp"
#include "module.hpp"

#include "block.hpp"
#include "console.hpp"
#include "driver.hpp"
#include "fs.hpp"
#include "keyboard.hpp"
#include "serial.hpp"
#include "lib.hpp"
#include "net.hpp"
#include "process.hpp"
#include "thread.hpp"
#include "timer.hpp"
#include "types.hpp"

namespace cu {
namespace module_api {

CuI32 module_thread_create(const char* name, void (*entry)(void*),
                           void* argument, CuU32* id)
{
    if (name == nullptr || entry == nullptr || id == nullptr) {
        return CU_ERR_INVALID;
    }
    const int thread_id = thread::spawn(name, entry, argument);
    if (thread_id < 0) {
        return CU_ERR_NOMEM;
    }
    *id = static_cast<CuU32>(thread_id);
    return CU_OK;
}

void module_thread_yield()
{
    thread::yield();
}

void module_thread_sleep(CuU32 milliseconds)
{
    const u64 frequency = timer::frequency();
    if (frequency == 0 || milliseconds == 0) {
        thread::yield();
        return;
    }
    const u64 ticks = (static_cast<u64>(milliseconds) * frequency + 999) / 1000;
    thread::sleep_ticks(ticks == 0 ? 1 : ticks);
}

void module_thread_exit(CuU32 code)
{
    (void)code;
    thread::exit();
}

CuU32 module_thread_current()
{
    return static_cast<CuU32>(thread::current_id());
}

CuU32 module_thread_count()
{
    return thread::thread_count();
}

CuI32 module_thread_state(CuU32 id, CuU32* state, CuU64* stack_bytes,
                       CuU64* wake_tick)
{
    thread::Info info{};
    if (state == nullptr || !thread::info(static_cast<int>(id), info)) {
        return CU_ERR_INVALID;
    }
    *state = static_cast<CuU32>(info.state);
    if (stack_bytes != nullptr) {
        *stack_bytes = static_cast<CuU64>(info.stack_bytes);
    }
    if (wake_tick != nullptr) {
        *wake_tick = info.wake_tick;
    }
    return CU_OK;
}

CuI32 module_thread_terminate(CuU32 id)
{
    return thread::terminate(static_cast<int>(id)) ? CU_OK : CU_ERR_INVALID;
}

CuI32 module_process_spawn(const char* path, const char* const* arguments,
                        CuU32 argument_count, CuU32* id)
{
    if (id == nullptr) {
        return CU_ERR_INVALID;
    }
    u32 process_id = 0;
    if (!process::spawn(path, arguments, argument_count, process_id)) {
        return process::available() ? CU_ERR_NOMEM : CU_ERR_UNSUPPORTED;
    }
    *id = process_id;
    return CU_OK;
}

CuI32 module_process_wait(CuU32 id, CuI32* status)
{
    i32 result = -1;
    if (status == nullptr || !process::wait(id, result)) {
        return CU_ERR_INVALID;
    }
    *status = static_cast<CuI32>(result);
    return CU_OK;
}

CuI32 module_process_exit_status(CuU32 id, CuI32* status)
{
    i32 result = -1;
    if (status == nullptr || !process::exit_status(id, result)) {
        return CU_ERR_INVALID;
    }
    *status = static_cast<CuI32>(result);
    return CU_OK;
}

CuI32 module_process_kill(CuU32 id)
{
    return process::kill(id) ? CU_OK : CU_ERR_INVALID;
}

CuU32 module_process_current()
{
    return process::current_pid();
}

CuI32 module_net_open(CuU32 address, CuU32 port, CuU32* id)
{
    if (id == nullptr || port == 0 || port > 0xFFFF) {
        return CU_ERR_INVALID;
    }
    const int connection =
        net::create_connection(address, static_cast<u16>(port));
    if (connection == 0) {
        return CU_ERR_NOMEM;
    }
    *id = static_cast<CuU32>(connection);
    return CU_OK;
}

CuI32 module_net_close(CuU32 id)
{
    return net::destroy_connection(static_cast<int>(id)) ? CU_OK
                                                         : CU_ERR_INVALID;
}

CuI32 module_net_send(CuU32 id, const void* data, CuU32 length)
{
    if (data == nullptr && length != 0) {
        return CU_ERR_INVALID;
    }
    return net::send_connection(static_cast<int>(id), data, length)
               ? CU_OK : CU_ERR_IO;
}

CuI32 module_net_receive(CuU32 id, void* buffer, CuU32 capacity, CuU32* length)
{
    if (buffer == nullptr || length == nullptr) {
        return CU_ERR_INVALID;
    }
    *length = static_cast<CuU32>(
        net::receive_connection(static_cast<int>(id), buffer, capacity));
    return CU_OK;
}

CuI32 module_net_ping(CuU32 address, CuU32 count, CuU32 timeout_ms,
                   CuU32* sent, CuU32* received, CuU32* min_ms,
                   CuU32* max_ms, CuU32* average_ms)
{
    net::PingStats stats{};
    if (!net::ping_ipv4(address, count, timeout_ms, nullptr, nullptr, stats)) {
        return CU_ERR_IO;
    }
    if (sent != nullptr) {
        *sent = stats.sent;
    }
    if (received != nullptr) {
        *received = stats.received;
    }
    if (min_ms != nullptr) {
        *min_ms = stats.min_ms;
    }
    if (max_ms != nullptr) {
        *max_ms = stats.max_ms;
    }
    if (average_ms != nullptr) {
        *average_ms = stats.received == 0 ? 0
                                          : stats.total_ms / stats.received;
    }
    return CU_OK;
}

CuU32 module_net_local_ipv4()
{
    return net::local_ipv4();
}

CuU32 module_net_links()
{
    return net::link_count();
}

CuI32 module_net_configure(CuU32 address, CuU32 netmask, CuU32 gateway)
{
    return net::set_ipv4(address, netmask, gateway) ? CU_OK : CU_ERR_INVALID;
}

CuU32 module_disk_count()
{
    return block::count();
}

CuI32 module_disk_info(CuU32 index, char* name, CuU32 name_capacity,
                    CuU64* sector_count, CuU32* sector_size, CuU32* flags)
{
    block::Device* device = block::device(index);
    if (device == nullptr) {
        return CU_ERR_INVALID;
    }
    if (name != nullptr && name_capacity != 0) {
        usize length = strlen(device->name != nullptr ? device->name : "");
        if (length + 1 > name_capacity) {
            length = name_capacity - 1;
        }
        if (length != 0) {
            memcpy(name, device->name, length);
        }
        name[length] = '\0';
    }
    if (sector_count != nullptr) {
        *sector_count = device->sector_count;
    }
    if (sector_size != nullptr) {
        *sector_size = device->sector_size;
    }
    if (flags != nullptr) {
        *flags = (device->boot ? 1u : 0u) | (device->writable ? 2u : 0u);
    }
    return CU_OK;
}

CuI32 module_disk_read(CuU32 index, CuU64 lba, void* buffer, CuU32 sectors)
{
    block::Device* device = block::device(index);
    if (device == nullptr) {
        return CU_ERR_INVALID;
    }
    return block::read(*device, lba, sectors, buffer) ? CU_OK : CU_ERR_IO;
}

CuI32 module_disk_write(CuU32 index, CuU64 lba, const void* buffer, CuU32 sectors)
{
    block::Device* device = block::device(index);
    if (device == nullptr) {
        return CU_ERR_INVALID;
    }
    return block::write(*device, lba, sectors, buffer) ? CU_OK : CU_ERR_IO;
}

CuI32 module_fs_stat(const char* path, CuU64* size, CuU32* type)
{
    fs::Entry entry;
    if (path == nullptr || !fs::lookup(path, entry)) {
        return CU_ERR_INVALID;
    }
    if (size != nullptr) {
        *size = static_cast<CuU64>(entry.size);
    }
    if (type != nullptr) {
        *type = entry.directory ? 2u : 1u;
    }
    return CU_OK;
}

struct ModuleListContext {
    u8* buffer;
    usize capacity;
    usize used;
    bool overflow;
};

bool module_list_callback(const fs::Entry& entry, void* raw)
{
    auto* context = static_cast<ModuleListContext*>(raw);
    const usize name_length = strlen(entry.name);
    const usize record = 4 + name_length;
    if (context->used + record > context->capacity) {
        context->overflow = true;
        return false;
    }
    u8* target = context->buffer + context->used;
    target[0] = static_cast<u8>(name_length & 0xFF);
    target[1] = static_cast<u8>((name_length >> 8) & 0xFF);
    target[2] = static_cast<u8>(entry.directory ? 2 : 1);
    target[3] = 0;
    memcpy(target + 4, entry.name, name_length);
    context->used += record;
    return true;
}

CuI32 module_fs_list(const char* path, void* buffer, CuU64 capacity, CuU64* size)
{
    if (path == nullptr || (buffer == nullptr && capacity != 0)) {
        return CU_ERR_INVALID;
    }
    ModuleListContext context{};
    context.buffer = static_cast<u8*>(buffer);
    context.capacity = static_cast<usize>(capacity);
    if (!fs::list(path, module_list_callback, &context)) {
        return CU_ERR_INVALID;
    }
    if (context.overflow) {
        return CU_ERR_NOMEM;
    }
    if (size != nullptr) {
        *size = static_cast<CuU64>(context.used);
    }
    return CU_OK;
}

CuI32 module_fs_mkdir(const char* path)
{
    return fs::make_directory(path) ? CU_OK : CU_ERR_IO;
}

CuI32 module_fs_remove(const char* path)
{
    fs::Entry entry;
    if (path == nullptr || !fs::lookup(path, entry)) {
        return CU_ERR_INVALID;
    }
    const bool ok = entry.directory ? fs::remove_directory(path)
                                    : fs::remove_file(path);
    return ok ? CU_OK : CU_ERR_IO;
}

CuI32 module_fs_rename(const char* from, const char* to)
{
    return fs::rename(from, to) ? CU_OK : CU_ERR_IO;
}

CuI32 module_fs_truncate(const char* path, CuU64 size)
{
    fs::Entry entry;
    fs::Location location;
    if (path == nullptr || !fs::lookup(path, entry, &location) ||
        entry.directory) {
        return CU_ERR_INVALID;
    }
    return fs::truncate(entry, location, static_cast<usize>(size)) ? CU_OK
                                                                  : CU_ERR_IO;
}

CuU32 module_fs_volume_count()
{
    return fs::MAX_VOLUMES;
}

CuI32 module_fs_volume_info(CuU32 index, char* name, CuU32 name_capacity,
                         CuU32* mounted, CuU32* format)
{
    if (index >= fs::MAX_VOLUMES) {
        return CU_ERR_INVALID;
    }
    if (name != nullptr && name_capacity != 0) {
        usize length = strlen(fs::device_name(index));
        if (length + 1 > name_capacity) {
            length = name_capacity - 1;
        }
        if (length != 0) {
            memcpy(name, fs::device_name(index), length);
        }
        name[length] = '\0';
    }
    if (mounted != nullptr) {
        *mounted = fs::mounted(index) ? 1u : 0u;
    }
    if (format != nullptr) {
        *format = static_cast<CuU32>(fs::format_of(index));
    }
    return CU_OK;
}

CuU32 module_device_count()
{
    return block::count() + (net::has_network_device() ? 1u : 0u);
}

CuI32 module_device_info(CuU32 index, char* name, CuU32 name_capacity,
                      CuU32* kind, CuU64* size, CuU32* flags)
{
    const u32 block_count = block::count();
    const char* source_name = nullptr;
    u64 source_size = 0;
    u32 source_kind = 0;
    u32 source_flags = 0;
    if (index < block_count) {
        block::Device* device = block::device(index);
        if (device == nullptr) {
            return CU_ERR_INVALID;
        }
        source_name = device->name;
        source_size = device->sector_count * device->sector_size;
        source_kind = 1;
        source_flags = (device->boot ? 1u : 0u) |
                       (device->writable ? 2u : 0u);
    } else if (index == block_count && net::has_network_device()) {
        source_name = net::device_name();
        source_kind = 2;
        source_flags = 1;
    } else {
        return CU_ERR_INVALID;
    }
    if (name != nullptr && name_capacity != 0) {
        usize length = strlen(source_name != nullptr ? source_name : "");
        if (length + 1 > name_capacity) {
            length = name_capacity - 1;
        }
        if (length != 0) {
            memcpy(name, source_name, length);
        }
        name[length] = '\0';
    }
    if (kind != nullptr) {
        *kind = source_kind;
    }
    if (size != nullptr) {
        *size = source_size;
    }
    if (flags != nullptr) {
        *flags = source_flags;
    }
    return CU_OK;
}

CuU32 module_driver_count()
{
    static bool scanned = false;
    if (!scanned) {
        scanned = true;
        (void)driver::scan();
    }
    return driver::count();
}

CuI32 module_driver_info(CuU32 index, char* name, CuU32 name_capacity,
                         char* version, CuU32 version_capacity,
                         char* description, CuU32 description_capacity,
                         CuU32* arch, CuU64* payload_size, CuU32* flags)
{
    driver::Info info{};
    if (!driver::info(index, info)) {
        return CU_ERR_INVALID;
    }
    if (name != nullptr && name_capacity != 0) {
        usize length = strlen(info.name);
        if (length + 1 > name_capacity) {
            length = name_capacity - 1;
        }
        memcpy(name, info.name, length);
        name[length] = '\0';
    }
    if (version != nullptr && version_capacity != 0) {
        usize length = strlen(info.version);
        if (length + 1 > version_capacity) {
            length = version_capacity - 1;
        }
        memcpy(version, info.version, length);
        version[length] = '\0';
    }
    if (description != nullptr && description_capacity != 0) {
        usize length = strlen(info.description);
        if (length + 1 > description_capacity) {
            length = description_capacity - 1;
        }
        memcpy(description, info.description, length);
        description[length] = '\0';
    }
    if (arch != nullptr) {
        *arch = info.arch;
    }
    if (payload_size != nullptr) {
        *payload_size = info.payload_size;
    }
    if (flags != nullptr) {
        *flags = info.flags;
    }
    return CU_OK;
}

CuI32 module_driver_load(const char* name)
{
    if (name == nullptr) {
        return CU_ERR_INVALID;
    }
    return driver::load(name) ? CU_OK : CU_ERR_STATE;
}

CuI32 module_driver_unload(const char* name)
{
    if (name == nullptr) {
        return CU_ERR_INVALID;
    }
    return driver::unload(name) ? CU_OK : CU_ERR_STATE;
}

CuI32 module_console_read_line(char* buffer, CuU32 capacity)
{
    if (buffer == nullptr || capacity < 2) {
        return CU_ERR_INVALID;
    }
    CuU32 length = 0;
    for (;;) {
        char value = 0;
        bool available = keyboard::poll(value);
        if (!available) {
            available = serial::poll(value);
        }
        if (!available) {
            thread::yield();
            continue;
        }
        if (value == '\r' || value == '\n') {
            console::put('\n');
            buffer[length] = '\0';
            return static_cast<CuI32>(length);
        }
        if ((value == 8 || value == 127) && length != 0) {
            --length;
            console::write("\b \b");
            continue;
        }
        if (value >= 32 && length + 1 < capacity) {
            buffer[length++] = value;
            console::put(value);
        }
    }
}

namespace {

u32 volume_for_device(CuU32 device_index)
{
    u32 volume = 0;
    for (CuU32 index = 0; index < device_index; ++index) {
        block::Device* device = block::device(index);
        if (device != nullptr && !device->boot) {
            ++volume;
        }
    }
    return volume;
}

} // namespace

CuI32 module_fs_format(CuU32 device_index, CuU32 format)
{
    block::Device* device = block::device(device_index);
    if (device == nullptr || !device->writable || device->boot) {
        return CU_ERR_CAPABILITY;
    }
    const u32 volume = volume_for_device(device_index);
    if (volume >= fs::MAX_VOLUMES) {
        return CU_ERR_NOMEM;
    }
    fs::unmount(volume);
    const bool ok = format == 2 ? fs::format_cufs(*device, volume)
                                : fs::format(*device, volume);
    return ok ? CU_OK : CU_ERR_IO;
}

CuI32 module_fs_mount(CuU32 device_index, CuU32 format)
{
    block::Device* device = block::device(device_index);
    if (device == nullptr || !device->writable) {
        return CU_ERR_INVALID;
    }
    const u32 volume = volume_for_device(device_index);
    if (volume >= fs::MAX_VOLUMES) {
        return CU_ERR_NOMEM;
    }
    const bool ok = format == 2 ? fs::mount_cufs(*device, volume)
                                : fs::mount(*device, volume);
    return ok ? CU_OK : CU_ERR_IO;
}

namespace {

constexpr u32 MAX_TESTS = 64;
constexpr u32 TEST_NAME_BYTES = 48;

struct TestSlot {
    bool used;
    char name[TEST_NAME_BYTES];
    CuI32 (*function)(void);
};

TestSlot g_tests[MAX_TESTS];
u32 g_test_count = 0;

} // namespace

CuI32 module_test_register(const char* name, CuI32 (*function)(void))
{
    if (name == nullptr || name[0] == '\0' || function == nullptr) {
        return CU_ERR_INVALID;
    }
    for (u32 index = 0; index < MAX_TESTS; ++index) {
        if (g_tests[index].used &&
            strcmp(g_tests[index].name, name) == 0) {
            g_tests[index].function = function;
            return CU_OK;
        }
    }
    for (u32 index = 0; index < MAX_TESTS; ++index) {
        if (g_tests[index].used) {
            continue;
        }
        g_tests[index].used = true;
        usize length = strlen(name);
        if (length >= TEST_NAME_BYTES) {
            length = TEST_NAME_BYTES - 1;
        }
        memcpy(g_tests[index].name, name, length);
        g_tests[index].name[length] = '\0';
        g_tests[index].function = function;
        ++g_test_count;
        return CU_OK;
    }
    return CU_ERR_NOMEM;
}

CuI32 module_test_unregister(const char* name)
{
    if (name == nullptr) {
        return CU_ERR_INVALID;
    }
    for (u32 index = 0; index < MAX_TESTS; ++index) {
        if (g_tests[index].used &&
            strcmp(g_tests[index].name, name) == 0) {
            g_tests[index] = TestSlot{};
            if (g_test_count != 0) {
                --g_test_count;
            }
            return CU_OK;
        }
    }
    return CU_ERR_INVALID;
}

CuI32 module_test_run_all(CuU32* passed, CuU32* failed)
{
    CuU32 pass = 0;
    CuU32 fail = 0;
    for (u32 index = 0; index < MAX_TESTS; ++index) {
        if (!g_tests[index].used || g_tests[index].function == nullptr) {
            continue;
        }
        const CuI32 status = g_tests[index].function();
        if (status == CU_OK) {
            ++pass;
            console::printf("[test] %s: PASS\n", g_tests[index].name);
        } else {
            ++fail;
            console::printf("[test] %s: FAIL (%d)\n", g_tests[index].name,
                            static_cast<int>(status));
        }
    }
    if (passed != nullptr) {
        *passed = pass;
    }
    if (failed != nullptr) {
        *failed = fail;
    }
    return CU_OK;
}

} // namespace module_api
} // namespace cu

namespace cu {
namespace module {

bool run_tests(u32& passed, u32& failed)
{
    CuU32 pass = 0;
    CuU32 fail = 0;
    if (module_api::module_test_run_all(&pass, &fail) != CU_OK) {
        passed = 0;
        failed = 0;
        return false;
    }
    passed = pass;
    failed = fail;
    return true;
}

} // namespace module
} // namespace cu
