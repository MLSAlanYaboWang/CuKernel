#ifndef CU_SYSCALL_H
#define CU_SYSCALL_H

#include "abi.h"

/*
 * Native CuEx system call ABI (int 0x80).
 *
 * rax = number, rdi/rsi/rdx/r10 = arguments, result in rax.
 * A negative result is an error code (-CU_ERR_*).  Pointers are user
 * virtual addresses; the kernel validates the whole range against the
 * process address space before touching it.
 */

#define CU_SYSCALL_VECTOR 0x80

enum CuSyscallNumber {
    CU_SYS_EXIT = 0,     /* code */
    CU_SYS_WRITE = 1,    /* fd, buffer, length -> bytes */
    CU_SYS_OPEN = 2,     /* path, flags, mode -> fd */
    CU_SYS_READ = 3,     /* fd, buffer, length -> bytes */
    CU_SYS_CLOSE = 4,    /* fd -> 0 */
    CU_SYS_SEEK = 5,     /* fd, offset, whence -> position */
    CU_SYS_STAT = 6,     /* path, CuStat* -> 0 */
    CU_SYS_ARGS = 7,     /* buffer, capacity -> bytes */
    CU_SYS_MKDIR = 8,    /* path, mode -> 0 */
    CU_SYS_UNLINK = 9,   /* path -> 0 */
    CU_SYS_LIST = 10,    /* path, buffer, capacity -> bytes */
    CU_SYS_GETCWD = 11,  /* buffer, capacity -> bytes */
    CU_SYS_CHDIR = 12,   /* path -> 0 */
    CU_SYS_TICKS = 13,   /* -> ticks since boot */
    CU_SYS_SLEEP = 14,   /* milliseconds -> 0 */
    CU_SYS_GETPID = 15,  /* -> process id */
    CU_SYS_ARCH = 16,    /* -> CuArch */
    CU_SYS_SYS = 17,     /* -> CuSys */
    CU_SYS_RENAME = 18,  /* old, new -> 0 */
    CU_SYS_TRUNCATE = 19 /* path, size -> 0 */
};

enum CuOpenFlags {
    CU_O_RDONLY = 0x0000,
    CU_O_WRONLY = 0x0001,
    CU_O_RDWR = 0x0002,
    CU_O_ACCMODE = 0x0003,
    CU_O_CREAT = 0x0040,
    CU_O_EXCL = 0x0080,
    CU_O_TRUNC = 0x0200,
    CU_O_APPEND = 0x0400
};

enum CuSeekWhence {
    CU_SEEK_SET = 0,
    CU_SEEK_CUR = 1,
    CU_SEEK_END = 2
};

enum CuArch {
    CU_ARCH_ANY = 0,
    CU_ARCH_X86_64 = 1,
    CU_ARCH_AARCH64 = 2
};

enum CuSys {
    CU_SYS_ABI_ANY = 0,
    CU_SYS_ABI_CU = 1,
    CU_SYS_ABI_POSIX = 2,
    CU_SYS_ABI_NT = 3
};

#define CU_STAT_NAME 32u

typedef struct __attribute__((packed)) CuStat {
    CuU32 mode;              /* 1 file, 2 directory */
    CuU32 uid;
    CuU32 gid;
    CuU32 reserved0;
    CuU64 size;
    CuU64 mtime;
    CuU64 inode;
    char name[CU_STAT_NAME];
} CuStat;

/* Directory record emitted by CU_SYS_LIST. */
typedef struct __attribute__((packed)) CuDirEntry {
    CuU16 name_length;
    CuU8 type;               /* 1 file, 2 directory */
    CuU8 reserved;
    char name[1];            /* name_length bytes follow; not NUL-terminated */
} CuDirEntry;

#endif /* CU_SYSCALL_H */
