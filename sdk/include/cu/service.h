#ifndef CU_SERVICE_H
#define CU_SERVICE_H

#include "abi.h"

/*
 * A service is a named, versioned vtable.  The producer allocates the
 * descriptor and keeps it alive while the module is loaded; the registry
 * stores a copy and maintains the reference count.  Consumers receive the
 * vtable and instance pointer and must check abi_major before calling.
 */
typedef struct CuService {
    const char* name;       /* "cu.memory", "cu.fs", ... */
    CuU16 abi_major;
    CuU16 abi_minor;
    CuU32 struct_size;      /* sizeof(CuService) at publication */
    const void* vtable;
    void* instance;
    CuU32 owner_module;     /* filled by the kernel */
    CuU32 refcount;         /* filled by the kernel */
} CuService;

#endif /* CU_SERVICE_H */
