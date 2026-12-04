#ifndef CU_ABI_H
#define CU_ABI_H

/*
 * CuKernel module SDK v1.0
 *
 * This header is the stable C boundary between the kernel core and every
 * standard or external CuKM.  Modules may be written in C or C++, but the
 * exported entry point and every structure crossing the boundary use this
 * C-compatible layout.  Add new fields only at the end of a structure and
 * bump the minor version; never reorder or resize an existing field.
 */

typedef unsigned char CuU8;
typedef signed char CuI8;
typedef unsigned short CuU16;
typedef short CuI16;
typedef unsigned int CuU32;
typedef int CuI32;
typedef unsigned long long CuU64;
typedef long long CuI64;
typedef unsigned long long CuUsize;
typedef long long CuIsize;
typedef CuU32 CuBool;

#define CU_TRUE 1u
#define CU_FALSE 0u

#define CU_ABI_MAJOR 1u
#define CU_ABI_MINOR 0u

/* Module ABI.  This is deliberately separate from the user syscall ABI. */
#define CU_MODULE_ABI_MAJOR 1u
#define CU_MODULE_ABI_MINOR 0u

/*
 * AMD64 module window.  It lives in PML4[511]/PDPT[511], outside the 1 GiB
 * higher-half map, the kernel heap and the VMM self-test region.  AArch64
 * defines its own window in the arch SDK header.
 */
#define CU_MODULE_SLOT_BASE 0xFFFFFFFFD0000000ull
#define CU_MODULE_SLOT_SIZE (8ull * 1024ull * 1024ull)
#define CU_MODULE_SLOT_COUNT 32u

/* Entry symbol every CuKM must export. */
#define CU_MODULE_ENTRY_SYMBOL "cu_module_load"

/* Status codes returned across the module boundary. */
typedef enum CuStatus {
    CU_OK = 0,
    CU_ERR_INVALID = -1,
    CU_ERR_NOMEM = -2,
    CU_ERR_BOUNDS = -3,
    CU_ERR_FORMAT = -4,
    CU_ERR_ABI = -5,
    CU_ERR_CAPABILITY = -6,
    CU_ERR_DEPENDENCY = -7,
    CU_ERR_BUSY = -8,
    CU_ERR_UNSUPPORTED = -9,
    CU_ERR_IO = -10,
    CU_ERR_FAULT = -11,
    CU_ERR_STATE = -12
} CuStatus;

/* Per-module identity passed to the entry point. */
typedef struct CuModuleSelf {
    CuU32 struct_size;
    CuU32 module_id;
    const char* name;
    CuU64 slot_base;
    CuU64 capabilities;
    void* reserved;
} CuModuleSelf;

#endif /* CU_ABI_H */
