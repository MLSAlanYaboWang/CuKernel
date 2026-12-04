#ifndef CU_MODULE_FORMAT_H
#define CU_MODULE_FORMAT_H

#include "abi.h"

/*
 * CuKM v1 fixed-base profile and CuMB bundle transport.
 *
 * All records are little-endian, fixed-size and 8-byte aligned.  The loader
 * validates every offset, size, name, hash and segment permission before it
 * maps code.  The Python reference writer (tools/cutool) mirrors these
 * structures byte for byte.
 */

#define CU_KM_MAGIC "CUKM\0\0\0\0"
#define CU_MB_MAGIC "CuMB"
#define CU_KM_HEADER_SIZE 256u
#define CU_KM_TOC_ENTRY_SIZE 64u
#define CU_KM_MODULE_TAB_SIZE 80u
#define CU_KM_CAPABILITY_TAB_SIZE 32u
#define CU_KM_BINARY_TABLE_SIZE 16u
#define CU_KM_SEGMENT_RECORD_SIZE 40u
#define CU_KIND_KM 4u
#define CU_FORMAT_MAJOR 1u
#define CU_FORMAT_MINOR 0u
#define CU_KM_MAX_SEGMENTS 16u

#define CU_SEGMENT_READ  (1u << 0)
#define CU_SEGMENT_WRITE (1u << 1)
#define CU_SEGMENT_EXEC  (1u << 2)
#define CU_SEGMENT_BSS   (1u << 3)

#define CU_MODULE_TAB_MAGIC 0x444D5543u /* 'CUMD' */
#define CU_CAPABILITY_TAB_MAGIC 0x50435543u /* 'CUCP' */
#define CU_BINARY_TABLE_MAGIC 0x54425543u /* 'CUBT' */

typedef struct __attribute__((packed)) CuKmHeader {
    char magic[8];
    CuU16 format_major;
    CuU16 format_minor;
    CuU16 kind;
    CuU16 header_size;
    CuU32 flags;
    CuU32 abi_major;
    CuU32 abi_minor;
    CuU32 reserved0;
    CuU64 file_size;
    CuU64 toc_offset;
    CuU32 toc_count;
    CuU16 toc_entry_size;
    CuU16 toc_reserved;
    CuU64 string_offset;
    CuU64 string_size;
    CuU64 data_offset;
    CuU64 entry_point;
    CuU64 image_base;
    CuU8 build_id[16];
    CuU8 header_digest[32];
    CuU64 hash_offset;
    CuU64 hash_size;
    CuU8 reserved[96];
} CuKmHeader;

typedef struct __attribute__((packed)) CuKmTocEntry {
    CuU32 name_offset;
    CuU16 name_length;
    CuU16 flags;
    CuU64 offset;
    CuU64 stored_size;
    CuU64 logical_size;
    CuU32 compression;
    CuU32 alignment;
    CuU32 entry_flags;
    CuU32 reserved;
    CuU32 reserved2;
    CuU8 reserved3[12];
} CuKmTocEntry;

typedef struct __attribute__((packed)) CuModuleTab {
    CuU32 magic;
    CuU16 version;
    CuU16 flags;
    CuU32 name;
    CuU32 version_string;
    CuU32 author;
    CuU32 license;
    CuU32 description;
    CuU32 load_symbol;
    CuU32 unload_symbol;
    CuU32 param_offset;
    CuU32 param_count;
    CuU32 reserved0;
    CuU64 kernel_abi;
    CuU64 vermagic;
    CuU8 reserved[16];
} CuModuleTab;

typedef struct __attribute__((packed)) CuCapabilityTab {
    CuU32 magic;
    CuU16 version;
    CuU16 reserved;
    CuU64 mask;
    CuU8 reserved2[16];
} CuCapabilityTab;

typedef struct __attribute__((packed)) CuBinaryTable {
    CuU32 magic;
    CuU16 version;
    CuU16 count;
    CuU32 entry_size;
    CuU32 reserved;
} CuBinaryTable;

typedef struct __attribute__((packed)) CuSegmentRecord {
    CuU32 flags;
    CuU32 name_offset;
    CuU64 vaddr;
    CuU64 file_size;
    CuU64 mem_size;
    CuU64 align;
} CuSegmentRecord;

#define CU_MB_HEADER_SIZE 128u
#define CU_MB_ENTRY_SIZE 128u

typedef struct __attribute__((packed)) CuMbHeader {
    char magic[4];
    CuU16 version;
    CuU16 header_size;
    CuU32 flags;
    CuU32 count;
    CuU32 entry_size;
    CuU64 toc_offset;
    CuU64 total_size;
    CuU8 reserved[92];
} CuMbHeader;

typedef struct __attribute__((packed)) CuMbEntry {
    char name[48];
    CuU32 flags; /* 1 = required, 2 = optional */
    CuU32 slot;
    CuU64 offset;
    CuU64 size;
    CuU8 sha256[32];
    CuU8 reserved[24];
} CuMbEntry;

#define CU_MB_ENTRY_REQUIRED 1u
#define CU_MB_ENTRY_OPTIONAL 2u

#endif /* CU_MODULE_FORMAT_H */
