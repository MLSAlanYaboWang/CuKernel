#ifndef CU_CAPABILITY_H
#define CU_CAPABILITY_H

#include "abi.h"

/*
 * Capabilities are policy, not isolation.  Every module runs in ring 0 and
 * shares the kernel address space; a capability check prevents accidental
 * use of an undeclared service and gives the loader a precise resource
 * contract.  It cannot contain malicious module code.
 */
typedef CuU64 CuCapability;

#define CU_CAP_LOG        (1ull << 0)
#define CU_CAP_CONSOLE    (1ull << 1)
#define CU_CAP_MEMORY     (1ull << 2)
#define CU_CAP_DEVICE     (1ull << 3)
#define CU_CAP_IRQ        (1ull << 4)
#define CU_CAP_MMIO       (1ull << 5)
#define CU_CAP_DMA        (1ull << 6)
#define CU_CAP_DISK       (1ull << 7)
#define CU_CAP_FS         (1ull << 8)
#define CU_CAP_NET        (1ull << 9)
#define CU_CAP_THREAD     (1ull << 10)
#define CU_CAP_PROCESS    (1ull << 11)
#define CU_CAP_BRIDGE     (1ull << 12)
#define CU_CAP_LOADER     (1ull << 13)
#define CU_CAP_SNAPSHOT   (1ull << 14)
#define CU_CAP_POWER      (1ull << 15)
#define CU_CAP_SETTING    (1ull << 16)
#define CU_CAP_DRIVE      (1ull << 17)
#define CU_CAP_MONITOR    (1ull << 18)
#define CU_CAP_LOCKER     (1ull << 19)
#define CU_CAP_TEST       (1ull << 20)
#define CU_CAP_MODULE     (1ull << 21)
#define CU_CAP_TIME       (1ull << 22)
#define CU_CAP_PHYS       (1ull << 23)
#define CU_CAP_VMM        (1ull << 24)
#define CU_CAP_DRIVER     (1ull << 25)

#endif /* CU_CAPABILITY_H */
