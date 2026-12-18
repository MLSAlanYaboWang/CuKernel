#pragma once

#include "cu/capability.h"
#include "cu/kernel.h"
#include "types.hpp"

// Architecture-neutral implementations of the Beta 1.2 CuKernelApi
// extensions.  The AMD64 and AArch64 module loaders install the same
// function table; only the registry/log/allocation entries are per loader.
namespace cu {
namespace module_api {

CuI32 module_thread_create(const char* name, void (*entry)(void*),
                           void* argument, CuU32* id);
void module_thread_yield();
void module_thread_sleep(CuU32 milliseconds);
void module_thread_exit(CuU32 code);
CuU32 module_thread_current();
CuU32 module_thread_count();
CuI32 module_thread_state(CuU32 id, CuU32* state, CuU64* stack_bytes,
                          CuU64* wake_tick);
CuI32 module_thread_terminate(CuU32 id);

CuI32 module_process_spawn(const char* path, const char* const* arguments,
                           CuU32 argument_count, CuU32* id);
CuI32 module_process_wait(CuU32 id, CuI32* status);
CuI32 module_process_exit_status(CuU32 id, CuI32* status);
CuI32 module_process_kill(CuU32 id);
CuU32 module_process_current();

CuI32 module_net_open(CuU32 address, CuU32 port, CuU32* id);
CuI32 module_net_close(CuU32 id);
CuI32 module_net_send(CuU32 id, const void* data, CuU32 length);
CuI32 module_net_receive(CuU32 id, void* buffer, CuU32 capacity,
                         CuU32* length);
CuI32 module_net_ping(CuU32 address, CuU32 count, CuU32 timeout_ms,
                      CuU32* sent, CuU32* received, CuU32* min_ms,
                      CuU32* max_ms, CuU32* average_ms);
CuU32 module_net_local_ipv4();
CuU32 module_net_links();
CuI32 module_net_configure(CuU32 address, CuU32 netmask, CuU32 gateway);

CuU32 module_disk_count();
CuI32 module_disk_info(CuU32 index, char* name, CuU32 name_capacity,
                       CuU64* sector_count, CuU32* sector_size, CuU32* flags);
CuI32 module_disk_read(CuU32 index, CuU64 lba, void* buffer, CuU32 sectors);
CuI32 module_disk_write(CuU32 index, CuU64 lba, const void* buffer,
                        CuU32 sectors);

CuI32 module_fs_stat(const char* path, CuU64* size, CuU32* type);
CuI32 module_fs_list(const char* path, void* buffer, CuU64 capacity,
                     CuU64* size);
CuI32 module_fs_mkdir(const char* path);
CuI32 module_fs_remove(const char* path);
CuI32 module_fs_rename(const char* from, const char* to);
CuI32 module_fs_truncate(const char* path, CuU64 size);
CuU32 module_fs_volume_count();
CuI32 module_fs_volume_info(CuU32 index, char* name, CuU32 name_capacity,
                            CuU32* mounted, CuU32* format);

CuI32 module_test_register(const char* name, CuI32 (*function)(void));
CuI32 module_test_unregister(const char* name);
CuI32 module_test_run_all(CuU32* passed, CuU32* failed);

CuU32 module_device_count();
CuI32 module_device_info(CuU32 index, char* name, CuU32 name_capacity,
                         CuU32* kind, CuU64* size, CuU32* flags);

CuU32 module_driver_count();
CuI32 module_driver_info(CuU32 index, char* name, CuU32 name_capacity,
                         char* version, CuU32 version_capacity,
                         char* description, CuU32 description_capacity,
                         CuU32* arch, CuU64* payload_size, CuU32* flags);
CuI32 module_driver_load(const char* name);
CuI32 module_driver_unload(const char* name);

CuI32 module_console_read_line(char* buffer, CuU32 capacity);
CuI32 module_fs_format(CuU32 device_index, CuU32 format);
CuI32 module_fs_mount(CuU32 device_index, CuU32 format);

} // namespace module_api
} // namespace cu
