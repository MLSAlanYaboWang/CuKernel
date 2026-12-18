#ifndef CU_KERNEL_H
#define CU_KERNEL_H

#include "abi.h"
#include "service.h"

typedef enum CuLogLevel {
    CU_LOG_DEBUG = 0,
    CU_LOG_INFO = 1,
    CU_LOG_WARN = 2,
    CU_LOG_ERROR = 3,
    CU_LOG_FATAL = 4
} CuLogLevel;

struct CuSnapshotProvider;

/*
 * The only function table the core passes to a module.  The layout is
 * append-only: check struct_size before reading a field added after ABI 1.0.
 */
typedef struct CuKernelApi {
    CuU32 struct_size;
    CuU16 abi_major;
    CuU16 abi_minor;

    void (*log)(CuU32 level, const char* message);
    void* (*alloc)(CuU64 size, CuU64 alignment);
    void (*free)(void* pointer);

    CuI32 (*service_publish)(const CuService* service);
    CuI32 (*service_lookup)(const char* name, CuU16 major, CuU16 minor,
                            CuService* out);
    void (*service_unref)(CuService* service);

    CuU32 (*cpu_id)(void);
    CuU64 (*ticks)(void);
    CuCapability (*capabilities)(void);

    void (*panic)(const char* message);

    CuI32 (*snapshot_register)(const struct CuSnapshotProvider* provider);
    CuI32 (*snapshot_unregister)(const char* name);

    CuU64 (*alloc_frame)(void);
    void (*free_frame)(CuU64 frame);
    CuI32 (*map_page)(CuU64 virtual_address, CuU64 physical_address, CuU64 flags);

    /* Beta 1.1 additions.  Consumers must check struct_size. */
    void (*console_write)(const char* text);
    void (*console_put)(CuU8 value);
    CuU32 (*console_columns)(void);
    CuU32 (*console_rows)(void);
    void (*power_reboot)(void);
    void (*power_halt)(void);
    CuI32 (*setting_get)(const char* key, char* output, CuU32 capacity);
    CuI32 (*setting_set)(const char* key, const char* value);
    CuI32 (*fs_read)(const char* path, void* buffer, CuU64 capacity,
                     CuU64* size);
    CuI32 (*fs_write)(const char* path, const void* buffer, CuU64 size,
                      CuU32 flags);
    CuU32 (*module_count)(void);
    const char* (*module_name)(CuU32 index);
    CuU32 (*service_count)(void);
    const char* (*service_name)(CuU32 index);

    /*
     * Beta 1.2 execution, network and storage extensions.  The layout stays
     * append-only; a module must check api->struct_size (or CU_API_HAS)
     * before touching anything below the original fields.
     */
    CuI32 (*thread_create)(const char* name, void (*entry)(void* argument),
                           void* argument, CuU32* id);
    void (*thread_yield)(void);
    void (*thread_sleep)(CuU32 milliseconds);
    void (*thread_exit)(CuU32 code);
    CuU32 (*thread_current)(void);
    CuU32 (*thread_count)(void);
    CuI32 (*thread_state)(CuU32 id, CuU32* state, CuU64* stack_bytes,
                          CuU64* wake_tick);
    CuI32 (*thread_terminate)(CuU32 id);

    CuI32 (*process_spawn)(const char* path, const char* const* arguments,
                           CuU32 argument_count, CuU32* id);
    CuI32 (*process_wait)(CuU32 id, CuI32* status);
    CuI32 (*process_exit_status)(CuU32 id, CuI32* status);
    CuI32 (*process_kill)(CuU32 id);
    CuU32 (*process_current)(void);

    CuI32 (*net_open)(CuU32 address, CuU32 port, CuU32* id);
    CuI32 (*net_close)(CuU32 id);
    CuI32 (*net_send)(CuU32 id, const void* data, CuU32 length);
    CuI32 (*net_receive)(CuU32 id, void* buffer, CuU32 capacity,
                         CuU32* length);
    CuI32 (*net_ping)(CuU32 address, CuU32 count, CuU32 timeout_ms,
                      CuU32* sent, CuU32* received, CuU32* min_ms,
                      CuU32* max_ms, CuU32* average_ms);
    CuU32 (*net_local_ipv4)(void);
    CuU32 (*net_links)(void);
    CuI32 (*net_configure)(CuU32 address, CuU32 netmask, CuU32 gateway);

    CuU32 (*disk_count)(void);
    CuI32 (*disk_info)(CuU32 index, char* name, CuU32 name_capacity,
                       CuU64* sector_count, CuU32* sector_size, CuU32* flags);
    CuI32 (*disk_read)(CuU32 index, CuU64 lba, void* buffer, CuU32 sectors);
    CuI32 (*disk_write)(CuU32 index, CuU64 lba, const void* buffer,
                        CuU32 sectors);

    CuI32 (*fs_stat)(const char* path, CuU64* size, CuU32* type);
    CuI32 (*fs_list)(const char* path, void* buffer, CuU64 capacity,
                     CuU64* size);
    CuI32 (*fs_mkdir)(const char* path);
    CuI32 (*fs_remove)(const char* path);
    CuI32 (*fs_rename)(const char* from, const char* to);
    CuI32 (*fs_truncate)(const char* path, CuU64 size);
    CuU32 (*fs_volume_count)(void);
    CuI32 (*fs_volume_info)(CuU32 index, char* name, CuU32 name_capacity,
                            CuU32* mounted, CuU32* format);

    CuU32 (*device_count)(void);
    CuI32 (*device_info)(CuU32 index, char* name, CuU32 name_capacity,
                         CuU32* kind, CuU64* size, CuU32* flags);

    CuI32 (*test_register)(const char* name, CuI32 (*function)(void));
    CuI32 (*test_run_all)(CuU32* passed, CuU32* failed);

    CuI32 (*module_load)(const char* path);
    CuI32 (*module_unload)(const char* name);

    /* Beta 1.2 CuDriver extensions. */
    CuU32 (*driver_count)(void);
    CuI32 (*driver_info)(CuU32 index, char* name, CuU32 name_capacity,
                         char* version, CuU32 version_capacity,
                         char* description, CuU32 description_capacity,
                         CuU32* arch, CuU64* payload_size, CuU32* flags);
    CuI32 (*driver_load)(const char* name);
    CuI32 (*driver_unload)(const char* name);

    /* Beta 1.2 CuInstaller extensions. */
    CuI32 (*console_read_line)(char* buffer, CuU32 capacity);
    CuI32 (*fs_format)(CuU32 device_index, CuU32 format);
    CuI32 (*fs_mount)(CuU32 device_index, CuU32 format);

    void* reserved[1];
} CuKernelApi;

#endif /* CU_KERNEL_H */
