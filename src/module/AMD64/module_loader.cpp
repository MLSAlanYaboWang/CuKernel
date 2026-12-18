#include "module.hpp"

#include "block.hpp"
#include "bundle.hpp"
#include "console.hpp"
#include "cupack.hpp"
#include "heap.hpp"
#include "file.hpp"
#include "fileio.hpp"
#include "fs.hpp"
#include "setting.hpp"
#include "cpu.hpp"
#include "lib.hpp"
#include "memory.hpp"
#include "module_api.hpp"
#include "net.hpp"
#include "process.hpp"
#include "snapshot.hpp"
#include "thread.hpp"
#include "panic.hpp"
#include "timer.hpp"
#include "vmm.hpp"

#include "cu/abi.h"
#include "cu/capability.h"
#include "cu/kernel.h"
#include "cu/module.h"
#include "cu/memory.h"
#include "cu/module_format.h"
#include "cu/service.h"
#include "cu/snapshot.h"

extern "C" cu::u8 cu_module_bundle_start[];
extern "C" cu::u8 cu_module_bundle_end[];

namespace cu {
namespace module {

namespace {

constexpr u32 MAX_SERVICES = 64;

Info g_modules[CU_MODULE_SLOT_COUNT];
cupack::ModuleView g_views[CU_MODULE_SLOT_COUNT];
u32 g_module_count = 0;
u32 g_current_id = 0;
u64 g_current_capabilities = 0;

CuService g_services[MAX_SERVICES];
u32 g_service_count = 0;

CuKernelApi g_api;

void api_log(CuU32 level, const char* message)
{
    (void)level;
    console::write("[mod] ");
    console::write(message != nullptr ? message : "(null)");
    console::put('\n');
}

void* api_alloc(CuU64 size, CuU64 alignment)
{
    if (size == 0 || alignment > 16) {
        return nullptr;
    }
    return heap::allocate(static_cast<usize>(size));
}

void api_free(void* pointer)
{
    heap::deallocate(pointer);
}

CuI32 api_service_publish(const CuService* service)
{
    if (service == nullptr || service->name == nullptr ||
        service->struct_size < sizeof(CuService) || service->vtable == nullptr) {
        return CU_ERR_INVALID;
    }
    for (u32 index = 0; index < g_service_count; ++index) {
        if (strcmp(g_services[index].name, service->name) == 0) {
            return CU_ERR_BUSY;
        }
    }
    if (g_service_count >= MAX_SERVICES) {
        return CU_ERR_NOMEM;
    }
    CuService& slot = g_services[g_service_count++];
    slot = *service;
    slot.owner_module = g_current_id;
    slot.refcount = 1;
    return CU_OK;
}

CuI32 api_service_lookup(const char* name, CuU16 major, CuU16 minor,
                         CuService* out)
{
    if (name == nullptr || out == nullptr) {
        return CU_ERR_INVALID;
    }
    for (u32 index = 0; index < g_service_count; ++index) {
        CuService& service = g_services[index];
        if (strcmp(service.name, name) != 0) {
            continue;
        }
        if (service.abi_major != major || service.abi_minor < minor) {
            return CU_ERR_ABI;
        }
        service.refcount++;
        *out = service;
        return CU_OK;
    }
    return CU_ERR_INVALID;
}

void api_service_unref(CuService* service)
{
    if (service == nullptr) {
        return;
    }
    for (u32 index = 0; index < g_service_count; ++index) {
        if (strcmp(g_services[index].name, service->name) == 0) {
            if (g_services[index].refcount != 0) {
                g_services[index].refcount--;
            }
            return;
        }
    }
}

CuU32 api_cpu_id()
{
    return 0;
}

CuU64 api_ticks()
{
    return timer::ticks();
}


void api_console_write(const char* text)
{
    console::write(text != nullptr ? text : "");
}

void api_console_put(CuU8 value)
{
    console::put(static_cast<char>(value));
}

CuU32 api_console_columns()
{
    return static_cast<CuU32>(console::columns());
}

CuU32 api_console_rows()
{
    return static_cast<CuU32>(console::rows());
}

void api_power_reboot()
{
    cpu_reboot();
}

void api_power_halt()
{
    cpu_shutdown();
}

CuI32 api_setting_get(const char* key, char* output, CuU32 capacity)
{
    return setting::get(key, output, static_cast<usize>(capacity))
               ? CU_OK : CU_ERR_INVALID;
}

CuI32 api_setting_set(const char* key, const char* value)
{
    return setting::set(key, value) ? CU_OK : CU_ERR_IO;
}

CuI32 api_fs_read(const char* path, void* buffer, CuU64 capacity,
                  CuU64* size)
{
    usize read = 0;
    if (!fileio::read(path, buffer, static_cast<usize>(capacity), read)) {
        return CU_ERR_IO;
    }
    if (size != nullptr) {
        *size = static_cast<CuU64>(read);
    }
    return CU_OK;
}

CuI32 api_fs_write(const char* path, const void* buffer, CuU64 size,
                   CuU32 flags)
{
    return fileio::write(path, buffer, static_cast<usize>(size), flags)
               ? CU_OK : CU_ERR_IO;
}

CuU32 api_module_count()
{
    return g_module_count;
}

const char* api_module_name(CuU32 index)
{
    return index < g_module_count ? g_modules[index].name : nullptr;
}

CuU32 api_service_count()
{
    return g_service_count;
}

const char* api_service_name(CuU32 index)
{
    return index < g_service_count ? g_services[index].name : nullptr;
}

CuCapability api_capabilities()
{
    return g_current_capabilities;
}

[[noreturn]] void api_panic(const char* message)
{
    cu::panic("%s", message != nullptr ? message : "module panic");
}

CuI32 api_snapshot_register(const CuSnapshotProvider* provider)
{
    return static_cast<CuI32>(snapshot::register_provider(provider));
}

CuI32 api_snapshot_unregister(const char* name)
{
    return static_cast<CuI32>(snapshot::unregister_provider(name));
}

CuI32 api_module_load(const char* path)
{
    return module::load_file(path) ? CU_OK : CU_ERR_IO;
}

CuI32 api_module_unload(const char* name)
{
    return module::unload(name) ? CU_OK : CU_ERR_INVALID;
}

CuU64 api_alloc_frame()
{
    return memory::allocate_frame();
}

void api_free_frame(CuU64 frame)
{
    memory::release_frame(frame);
}

CuI32 api_map_page(CuU64 virtual_address, CuU64 physical_address, CuU64 flags)
{
    return vmm::map_page(virtual_address, physical_address, flags)
               ? CU_OK
               : CU_ERR_FAULT;
}

void remove_services_for_module(u32 module_id)
{
    u32 write = 0;
    for (u32 read = 0; read < g_service_count; ++read) {
        if (g_services[read].owner_module != module_id) {
            if (write != read) {
                g_services[write] = g_services[read];
            }
            ++write;
        }
    }
    g_service_count = write;
}

bool module_loaded(const char* name)
{
    for (u32 index = 0; index < g_module_count; ++index) {
        if (strcmp(g_modules[index].name, name) == 0) {
            return true;
        }
    }
    return false;
}

void unmap_module(const cupack::ModuleView& module)
{
    for (u32 index = 0; index < module.segment_count; ++index) {
        const cupack::SegmentView& segment = module.segments[index];
        const u64 pages = (segment.mem_size + PAGE_SIZE - 1) / PAGE_SIZE;
        for (u64 page = 0; page < pages; ++page) {
            const u64 address = segment.vaddr + page * PAGE_SIZE;
            u64 physical = 0;
            if (vmm::translate(address, physical)) {
                vmm::unmap_page(address);
                memory::release_frame(physical);
            }
        }
    }
}

bool map_module(const cupack::ModuleView& module)
{
    // Map writable first: the loader must copy segment bytes into the slot
    // even when the final permission is read-only (CR0.WP may be set by the
    // UEFI firmware path).  Final permissions are installed after the copy.
    for (u32 index = 0; index < module.segment_count; ++index) {
        const cupack::SegmentView& segment = module.segments[index];
        const u64 pages = (segment.mem_size + PAGE_SIZE - 1) / PAGE_SIZE;
        for (u64 page = 0; page < pages; ++page) {
            const u64 physical = memory::allocate_frame();
            if (physical == 0) {
                unmap_module(module);
                return false;
            }
            const u64 temporary_flags = vmm::PAGE_PRESENT | vmm::PAGE_WRITABLE;
            if (!vmm::map_page(segment.vaddr + page * PAGE_SIZE, physical,
                               temporary_flags)) {
                memory::release_frame(physical);
                unmap_module(module);
                return false;
            }
        }
        u8* destination = reinterpret_cast<u8*>(
            static_cast<uptr>(segment.vaddr));
        if (segment.file_size != 0) {
            memcpy(destination, segment.data, static_cast<usize>(segment.file_size));
        }
        if (segment.mem_size > segment.file_size) {
            memset(destination + segment.file_size, 0,
                   static_cast<usize>(segment.mem_size - segment.file_size));
        }
    }

    for (u32 index = 0; index < module.segment_count; ++index) {
        const cupack::SegmentView& segment = module.segments[index];
        u64 final_flags = vmm::PAGE_PRESENT;
        if ((segment.flags & CU_SEGMENT_WRITE) != 0) {
            final_flags |= vmm::PAGE_WRITABLE;
        }
        if ((segment.flags & CU_SEGMENT_EXEC) == 0 && vmm::nx_enabled()) {
            final_flags |= vmm::PAGE_NO_EXECUTE;
        }
        const u64 pages = (segment.mem_size + PAGE_SIZE - 1) / PAGE_SIZE;
        for (u64 page = 0; page < pages; ++page) {
            const u64 address = segment.vaddr + page * PAGE_SIZE;
            u64 physical = 0;
            if (!vmm::translate(address, physical) ||
                !vmm::map_page(address, physical, final_flags)) {
                unmap_module(module);
                return false;
            }
        }
    }
    return true;
}

bool check_descriptor(const CuModuleDescriptor& descriptor,
                      const cupack::ModuleView& module)
{
    if (descriptor.struct_size < sizeof(CuModuleDescriptor)) {
        console::write("descriptor is too small\n");
        return false;
    }
    if (descriptor.abi_major != CU_ABI_MAJOR) {
        console::write("descriptor ABI mismatch\n");
        return false;
    }
    if (descriptor.name == nullptr ||
        strcmp(descriptor.name, module.name) != 0) {
        console::write("descriptor name mismatch\n");
        return false;
    }
    if ((descriptor.capabilities & ~module.capability_mask) != 0) {
        console::write("descriptor requests an ungranted capability\n");
        return false;
    }
    if (descriptor.init == nullptr) {
        console::write("descriptor has no init callback\n");
        return false;
    }
    for (u32 index = 0; index < descriptor.dependency_count; ++index) {
        if (descriptor.dependencies == nullptr ||
            descriptor.dependencies[index] == nullptr ||
            !module_loaded(descriptor.dependencies[index])) {
            console::write("unresolved module dependency\n");
            return false;
        }
    }
    return true;
}

bool load_one(const bundle::Entry& entry)
{
    const cupack::ModuleView& module = entry.module;
    if (!map_module(module)) {
        console::write("segment mapping failed\n");
        return false;
    }

    g_current_id = g_module_count;
    g_current_capabilities = module.capability_mask;
    CuModuleSelf self = {
        sizeof(CuModuleSelf),
        g_module_count,
        module.name,
        module.header->image_base,
        module.capability_mask,
        nullptr,
    };
    using EntryPoint = const CuModuleDescriptor* (*)(const CuKernelApi*,
                                                      CuModuleSelf*);
    EntryPoint entry_point = reinterpret_cast<EntryPoint>(
        static_cast<uptr>(module.header->entry_point));
    const CuModuleDescriptor* descriptor = entry_point(&g_api, &self);
    if (descriptor == nullptr) {
        console::write("entry returned no descriptor\n");
        unmap_module(module);
        return false;
    }
    if (!check_descriptor(*descriptor, module)) {
        unmap_module(module);
        return false;
    }
    if (descriptor->init != nullptr && descriptor->init(&g_api, &self) != CU_OK) {
        console::write("init failed\n");
        unmap_module(module);
        remove_services_for_module(g_current_id);
        return false;
    }
    if (descriptor->start != nullptr && descriptor->start() != CU_OK) {
        console::write("start failed\n");
        if (descriptor->stop != nullptr) {
            descriptor->stop();
        }
        if (descriptor->deinit != nullptr) {
            descriptor->deinit();
        }
        remove_services_for_module(g_current_id);
        unmap_module(module);
        return false;
    }

    Info& info = g_modules[g_module_count];
    info.id = g_module_count;
    info.name = module.name;
    info.version = module.version;
    info.slot = entry.slot;
    info.base = module.header->image_base;
    info.capabilities = module.capability_mask;
    info.started = true;
    info.descriptor = descriptor;
    info.blob = nullptr;
    info.blob_size = 0;
    g_views[g_module_count] = module;
    g_module_count++;

    if (strcmp(module.name, "cu.memory") == 0) {
        CuService service = {};
        if (api_service_lookup("cu.memory", CU_ABI_MAJOR, CU_ABI_MINOR,
                               &service) == CU_OK) {
            heap::bind_service(service.vtable);
        } else {
            console::write("[warn] cu.memory published no service\n");
        }
    }
    return true;
}

} // namespace

bool initialize()
{
    const usize bundle_size = static_cast<usize>(
        cu_module_bundle_end - cu_module_bundle_start);
    if (bundle_size == 0) {
        console::write("[warn] no embedded module bundle\n");
        return true;
    }

    static bundle::View view;
    if (!bundle::parse(cu_module_bundle_start, bundle_size, view)) {
        console::printf("[warn] module bundle rejected: %s\n",
                        bundle::last_error());
        return false;
    }

    g_api.struct_size = sizeof(CuKernelApi);
    g_api.abi_major = CU_ABI_MAJOR;
    g_api.abi_minor = CU_ABI_MINOR;
    g_api.log = api_log;
    g_api.alloc = api_alloc;
    g_api.free = api_free;
    g_api.service_publish = api_service_publish;
    g_api.service_lookup = api_service_lookup;
    g_api.service_unref = api_service_unref;
    g_api.cpu_id = api_cpu_id;
    g_api.ticks = api_ticks;
    g_api.capabilities = api_capabilities;
    g_api.panic = api_panic;
    g_api.snapshot_register = api_snapshot_register;
    g_api.snapshot_unregister = api_snapshot_unregister;
    g_api.alloc_frame = api_alloc_frame;
    g_api.free_frame = api_free_frame;
    g_api.map_page = api_map_page;
    g_api.console_write = api_console_write;
    g_api.console_put = api_console_put;
    g_api.console_columns = api_console_columns;
    g_api.console_rows = api_console_rows;
    g_api.power_reboot = api_power_reboot;
    g_api.power_halt = api_power_halt;
    g_api.setting_get = api_setting_get;
    g_api.setting_set = api_setting_set;
    g_api.fs_read = api_fs_read;
    g_api.fs_write = api_fs_write;
    g_api.module_count = api_module_count;
    g_api.module_name = api_module_name;
    g_api.service_count = api_service_count;
    g_api.service_name = api_service_name;
    g_api.thread_create = module_api::module_thread_create;
    g_api.thread_yield = module_api::module_thread_yield;
    g_api.thread_sleep = module_api::module_thread_sleep;
    g_api.thread_exit = module_api::module_thread_exit;
    g_api.thread_current = module_api::module_thread_current;
    g_api.thread_count = module_api::module_thread_count;
    g_api.thread_state = module_api::module_thread_state;
    g_api.thread_terminate = module_api::module_thread_terminate;
    g_api.process_spawn = module_api::module_process_spawn;
    g_api.process_wait = module_api::module_process_wait;
    g_api.process_exit_status = module_api::module_process_exit_status;
    g_api.process_kill = module_api::module_process_kill;
    g_api.process_current = module_api::module_process_current;
    g_api.net_open = module_api::module_net_open;
    g_api.net_close = module_api::module_net_close;
    g_api.net_send = module_api::module_net_send;
    g_api.net_receive = module_api::module_net_receive;
    g_api.net_ping = module_api::module_net_ping;
    g_api.net_local_ipv4 = module_api::module_net_local_ipv4;
    g_api.net_links = module_api::module_net_links;
    g_api.net_configure = module_api::module_net_configure;
    g_api.disk_count = module_api::module_disk_count;
    g_api.disk_info = module_api::module_disk_info;
    g_api.disk_read = module_api::module_disk_read;
    g_api.disk_write = module_api::module_disk_write;
    g_api.fs_stat = module_api::module_fs_stat;
    g_api.fs_list = module_api::module_fs_list;
    g_api.fs_mkdir = module_api::module_fs_mkdir;
    g_api.fs_remove = module_api::module_fs_remove;
    g_api.fs_rename = module_api::module_fs_rename;
    g_api.fs_truncate = module_api::module_fs_truncate;
    g_api.fs_volume_count = module_api::module_fs_volume_count;
    g_api.fs_volume_info = module_api::module_fs_volume_info;
    g_api.device_count = module_api::module_device_count;
    g_api.device_info = module_api::module_device_info;
    g_api.test_register = module_api::module_test_register;
    g_api.test_run_all = module_api::module_test_run_all;
    g_api.module_load = api_module_load;
    g_api.module_unload = api_module_unload;
    g_api.driver_count = module_api::module_driver_count;
    g_api.driver_info = module_api::module_driver_info;
    g_api.driver_load = module_api::module_driver_load;
    g_api.driver_unload = module_api::module_driver_unload;
    g_api.console_read_line = module_api::module_console_read_line;
    g_api.fs_format = module_api::module_fs_format;
    g_api.fs_mount = module_api::module_fs_mount;
    for (usize index = 0; index < sizeof(g_api.reserved) / sizeof(g_api.reserved[0]);
         ++index) {
        g_api.reserved[index] = nullptr;
    }

    bool all_required = true;
    for (u32 index = 0; index < view.count; ++index) {
        const bundle::Entry& entry = view.entries[index];
        if (!load_one(entry)) {
            console::printf("[warn] module %s failed\n", entry.name);
            if ((entry.flags & CU_MB_ENTRY_OPTIONAL) == 0) {
                all_required = false;
            }
        }
    }
    return all_required;
}

bool load_file(const char* path)
{
    if (path == nullptr) {
        return false;
    }
    File file(File::DiskFile, path);
    if (!file.open()) {
        console::printf("[module] %s: cannot open file\n", path);
        return false;
    }
    const usize size = file.size();
    if (size == 0 || size > 8 * 1024 * 1024) {
        console::printf("[module] %s: invalid image size (%llu bytes)\n", path,
                        static_cast<unsigned long long>(size));
        file.close();
        return false;
    }
    u8* blob = static_cast<u8*>(heap::allocate(size));
    if (blob == nullptr) {
        console::printf("[module] %s: out of memory\n", path);
        file.close();
        return false;
    }
    const isize read = file.read(blob, size);
    file.close();
    if (read != static_cast<isize>(size)) {
        console::printf("[module] %s: short read\n", path);
        heap::deallocate(blob);
        return false;
    }
    cupack::ModuleView module;
    if (!cupack::parse(blob, size, module)) {
        console::printf("[module] %s: %s\n", path, cupack::last_error());
        heap::deallocate(blob);
        return false;
    }
    for (u32 index = 0; index < g_module_count; ++index) {
        if (g_modules[index].started && g_modules[index].name != nullptr &&
            strcmp(g_modules[index].name, module.name) == 0) {
            console::printf("[module] %s: '%s' is already loaded\n", path,
                            module.name);
            heap::deallocate(blob);
            return false;
        }
        if (g_modules[index].started &&
            g_modules[index].base == module.header->image_base) {
            console::printf("[module] %s: image base 0x%llx is already in use\n",
                            path,
                            static_cast<unsigned long long>(
                                module.header->image_base));
            heap::deallocate(blob);
            return false;
        }
    }
    if (g_module_count >= CU_MODULE_SLOT_COUNT) {
        console::printf("[module] %s: no free module slot\n", path);
        heap::deallocate(blob);
        return false;
    }
    if (!map_module(module)) {
        console::printf("[module] %s: cannot map image "
                        "(wrong architecture or conflicting address)\n", path);
        heap::deallocate(blob);
        return false;
    }

    g_current_id = g_module_count;
    g_current_capabilities = module.capability_mask;
    CuModuleSelf self = {
        sizeof(CuModuleSelf),
        g_module_count,
        module.name,
        module.header->image_base,
        module.capability_mask,
        nullptr,
    };
    using EntryPoint = const CuModuleDescriptor* (*)(const CuKernelApi*,
                                                      CuModuleSelf*);
    EntryPoint entry_point = reinterpret_cast<EntryPoint>(
        static_cast<uptr>(module.header->entry_point));
    const CuModuleDescriptor* descriptor = entry_point(&g_api, &self);
    if (descriptor == nullptr) {
        console::printf("[module] %s: entry returned no descriptor\n", path);
        unmap_module(module);
        heap::deallocate(blob);
        return false;
    }
    if (!check_descriptor(*descriptor, module)) {
        console::printf("[module] %s: descriptor rejected\n", path);
        unmap_module(module);
        heap::deallocate(blob);
        return false;
    }
    if (descriptor->init != nullptr &&
        descriptor->init(&g_api, &self) != CU_OK) {
        console::printf("[module] %s: init failed\n", path);
        unmap_module(module);
        heap::deallocate(blob);
        return false;
    }
    if (descriptor->start != nullptr && descriptor->start() != CU_OK) {
        console::printf("[module] %s: start failed\n", path);
        if (descriptor->stop != nullptr) {
            descriptor->stop();
        }
        if (descriptor->deinit != nullptr) {
            descriptor->deinit();
        }
        remove_services_for_module(g_current_id);
        unmap_module(module);
        heap::deallocate(blob);
        return false;
    }

    Info& info = g_modules[g_module_count];
    info.id = g_module_count;
    info.name = module.name;
    info.version = module.version;
    info.slot = module.header->image_base >= CU_MODULE_SLOT_BASE
                    ? static_cast<u32>(
                          (module.header->image_base - CU_MODULE_SLOT_BASE) /
                          CU_MODULE_SLOT_SIZE)
                    : 0;
    info.base = module.header->image_base;
    info.capabilities = module.capability_mask;
    info.started = true;
    info.descriptor = descriptor;
    info.blob = blob;
    info.blob_size = size;
    g_views[g_module_count] = module;
    g_module_count++;

    if (strcmp(module.name, "cu.memory") == 0) {
        CuService service = {};
        if (api_service_lookup("cu.memory", CU_ABI_MAJOR, CU_ABI_MINOR,
                               &service) == CU_OK) {
            heap::bind_service(service.vtable);
        }
    }
    return true;
}

bool unload(const char* name)
{
    if (name == nullptr || strcmp(name, "cu.memory") == 0) {
        return false;
    }
    int index = -1;
    for (u32 scan = 0; scan < g_module_count; ++scan) {
        if (g_modules[scan].started && g_modules[scan].name != nullptr &&
            strcmp(g_modules[scan].name, name) == 0) {
            index = static_cast<int>(scan);
            break;
        }
    }
    if (index < 0) {
        return false;
    }
    Info& info = g_modules[index];
    const CuModuleDescriptor* descriptor =
        static_cast<const CuModuleDescriptor*>(info.descriptor);
    if (descriptor != nullptr) {
        if (descriptor->stop != nullptr) {
            descriptor->stop();
        }
        if (descriptor->deinit != nullptr) {
            descriptor->deinit();
        }
    }
    remove_services_for_module(info.id);
    (void)module_api::module_test_unregister(name);
    unmap_module(g_views[index]);
    if (info.blob != nullptr) {
        heap::deallocate(info.blob);
    }
    for (u32 move = static_cast<u32>(index); move + 1 < g_module_count;
         ++move) {
        g_modules[move] = g_modules[move + 1];
        g_views[move] = g_views[move + 1];
    }
    --g_module_count;
    for (u32 service = 0; service < g_service_count; ++service) {
        if (g_services[service].owner_module > static_cast<u32>(index)) {
            --g_services[service].owner_module;
        }
    }
    return true;
}

bool lookup_service(const char* name, CuService& out)
{
    if (name == nullptr) {
        return false;
    }
    return api_service_lookup(name, CU_ABI_MAJOR, CU_ABI_MINOR, &out) ==
           CU_OK;
}

u32 count()
{
    return g_module_count;
}

const Info* info(u32 index)
{
    return index < g_module_count ? &g_modules[index] : nullptr;
}

void list()
{
    console::printf("loaded modules: %u\n", g_module_count);
    for (u32 index = 0; index < g_module_count; ++index) {
        const Info& entry = g_modules[index];
        console::printf("  %s %s slot=%u base=0x%llx caps=0x%llx\n",
                        entry.name, entry.version,
                        static_cast<unsigned int>(entry.slot),
                        static_cast<unsigned long long>(entry.base),
                        static_cast<unsigned long long>(entry.capabilities));
    }
}

} // namespace module
} // namespace cu
