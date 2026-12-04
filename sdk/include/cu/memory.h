#ifndef CU_MEMORY_H
#define CU_MEMORY_H

#include "abi.h"

#define CU_PAGE_SIZE 4096u

#define CU_PAGE_PRESENT     (1ull << 0)
#define CU_PAGE_WRITABLE    (1ull << 1)
#define CU_PAGE_USER        (1ull << 2)
#define CU_PAGE_NO_EXECUTE  (1ull << 63)

typedef struct CuHeapStatistics {
    CuU64 virtual_base;
    CuU64 mapped_bytes;
    CuU64 used_bytes;
    CuU64 free_bytes;
    CuU64 largest_free;
    CuU64 free_blocks;
    CuU64 allocated_blocks;
    CuU64 allocation_count;
} CuHeapStatistics;

/*
 * cu.memory v1.  The Beta v1 CuMemory module owns the kernel heap; the core
 * still owns the physical frame allocator and page-table walker, which the
 * module reaches through CuKernelApi.alloc_frame/free_frame/map_page.
 */
typedef struct CuMemoryVtable {
    CuU32 struct_size;
    void* (*alloc)(CuU64 size, CuU64 alignment);
    void (*free)(void* pointer);
    CuI32 (*statistics)(CuHeapStatistics* out);
} CuMemoryVtable;

#endif /* CU_MEMORY_H */
