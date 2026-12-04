#ifndef CU_MODULE_H
#define CU_MODULE_H

#include "abi.h"
#include "kernel.h"

#define CU_MODULE_FLAG_PERSISTENT  (1u << 0)
#define CU_MODULE_FLAG_THREAD_SAFE (1u << 1)
#define CU_MODULE_FLAG_OPTIONAL    (1u << 2)

typedef struct CuModuleDescriptor {
    CuU32 struct_size;
    CuU16 abi_major;
    CuU16 abi_minor;
    CuU32 flags;
    const char* name;
    const char* version;
    CuU64 capabilities;
    const char* const* dependencies;
    CuU32 dependency_count;
    CuI32 (*init)(const CuKernelApi* api, CuModuleSelf* self);
    CuI32 (*start)(void);
    void (*stop)(void);
    void (*deinit)(void);
    const void* snapshot_ops;
} CuModuleDescriptor;

typedef const CuModuleDescriptor* (*CuModuleEntry)(const CuKernelApi* api,
                                                   CuModuleSelf* self);

/*
 * Every CuKM exports this symbol.  It must return a descriptor after the
 * module's static data is mapped and before any service is used.  Returning
 * null or a descriptor with an incompatible ABI fails the load.
 */
#ifdef __cplusplus
extern "C" {
#endif
const CuModuleDescriptor* cu_module_load(const CuKernelApi* api,
                                         CuModuleSelf* self);
#ifdef __cplusplus
}
#endif

#endif /* CU_MODULE_H */
