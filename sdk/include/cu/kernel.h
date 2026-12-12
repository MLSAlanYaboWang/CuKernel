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

    void* reserved[3];
} CuKernelApi;

#endif /* CU_KERNEL_H */
