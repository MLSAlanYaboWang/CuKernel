# CuKernel Module ABI v1.2 (Cooper 2026Y12M)

## Scope

This document is the normative core/module boundary for the fixed-slot CuKM
module set.  Per-slot service vtables and method signatures are in
[`SLOT_API_ABI.md`](SLOT_API_ABI.md); reserved and occupied symbol names per
slot are in [`SLOT_SYMBOLS.md`](SLOT_SYMBOLS.md); bundle composition is in
[`MODULE_SET.md`](MODULE_SET.md).

The kernel core loads every standard module as a CuKM from the embedded CuMB
bundle.  Modules run in ring 0 and share the kernel address space.  The ABI is
a C boundary; modules may use C++ internally but must export `cu_module_load`
with C linkage and must not rely on global constructors, exceptions, RTTI, or
a C++ runtime.  Modules are non-PIE with no relocations.

Reference version constants (`sdk/include/cu/abi.h`):

```c
#define CU_ABI_MAJOR        1u
#define CU_ABI_MINOR        2u
#define CU_MODULE_ABI_MAJOR 1u
#define CU_MODULE_ABI_MINOR 2u
#define CU_MODULE_ENTRY_SYMBOL "cu_module_load"
```

Service vtables use `CU_SERVICE_ABI_MAJOR = 1`, `CU_SERVICE_ABI_MINOR = 1`
(`include/cu/services/common.h`).  Individual module manifests currently
carry versions `1.1.0` (release slots 0..18), `0.1.0` (`cu.hello`, slot 19)
and `1.2.0` (`cu.driver` slot 20, `CuInstaller` slot 21).

## Entry point

```c
const CuModuleDescriptor* cu_module_load(const CuKernelApi* api,
                                         CuModuleSelf* self);
```

The loader calls this after mapping the module's segments and before any
service is used.  The entry may return `null` when `api == null`,
`self == null`, or `api->abi_major != CU_ABI_MAJOR`.  On success it returns a
descriptor whose `name` matches `module.tab`, whose capability set is
contained in the granted manifest mask, whose dependencies are resolved,
and whose `init` callback is non-null.

```c
typedef struct CuModuleSelf {
    CuU32 struct_size;
    CuU32 module_id;
    const char* name;
    CuU64 slot_base;
    CuU64 capabilities;
    void* reserved;
} CuModuleSelf;

typedef struct CuModuleDescriptor {
    CuU32 struct_size;
    CuU16 abi_major;
    CuU16 abi_minor;
    CuU32 flags;                 /* PERSISTENT, THREAD_SAFE, OPTIONAL */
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
```

`init` runs in dependency/slot order; `start` runs after all modules have
initialized; `stop`/`deinit` run in reverse order on unload.  A module
cannot be unloaded while any service reference, thread, IRQ, mapping, or
allocation remains.  The loader validates the CuKM header, SHA-256 digest,
slot bounds, and W^X segment permissions before executing any module code.

## Status codes

`CuStatus` (`sdk/include/cu/abi.h`): `CU_OK = 0`; negative failures
`CU_ERR_INVALID`, `CU_ERR_NOMEM`, `CU_ERR_BOUNDS`, `CU_ERR_FORMAT`,
`CU_ERR_ABI`, `CU_ERR_CAPABILITY`, `CU_ERR_DEPENDENCY`, `CU_ERR_BUSY`,
`CU_ERR_UNSUPPORTED`, `CU_ERR_IO`, `CU_ERR_FAULT`, `CU_ERR_STATE`.
Service proxies return `CU_ERR_DENIED` when a capability is missing.

## Capabilities

Capabilities are a policy boundary, not a sandbox.  The manifest capability
mask is checked on API entry and service lookup.  Current bits
(`sdk/include/cu/capability.h`):

```
 log(0) console(1) memory(2) device(3) irq(4) mmio(5) dma(6) disk(7)
 fs(8) net(9) thread(10) process(11) bridge(12) loader(13) snapshot(14)
 power(15) setting(16) drive(17) monitor(18) locker(19) test(20)
 module(21) time(22) phys(23) vmm(24) driver(25)
```

`CU_CAP_DRIVER` (bit 25) is the 1.2 addition used by `cu.driver`.

## Kernel API (`CuKernelApi`)

The single function table passed to every module is append-only.  Consumers
check `api->struct_size` (or `CU_API_HAS(api, field)` in
`services/common.h`) before touching fields added after ABI 1.0.  The layout
in order is:

| Version | Fields |
|---------|--------|
| 1.0 | `log`, `alloc`, `free`, `service_publish`, `service_lookup`, `service_unref`, `capabilities`, `cpu_id`, `ticks`, `panic`, `snapshot_register`, `snapshot_unregister`, `alloc_frame`, `free_frame`, `map_page` |
| 1.1 | `console_write`, `console_put`, `console_columns`, `console_rows`, `power_reboot`, `power_halt`, `setting_get`, `setting_set`, `fs_read`, `fs_write`, `module_count`, `module_name`, `service_count`, `service_name` |
| 1.2 | `thread_create`, `thread_yield`, `thread_sleep`, `thread_exit`, `thread_current`, `thread_count`, `thread_state`, `thread_terminate`, `process_spawn`, `process_wait`, `process_exit_status`, `process_kill`, `process_current`, `net_open`, `net_close`, `net_send`, `net_receive`, `net_ping`, `net_local_ipv4`, `net_links`, `net_configure`, `disk_count`, `disk_info`, `disk_read`, `disk_write`, `fs_stat`, `fs_list`, `fs_mkdir`, `fs_remove`, `fs_rename`, `fs_truncate`, `fs_volume_count`, `fs_volume_info`, `device_count`, `device_info`, `test_register`, `test_run_all`, `module_load`, `module_unload` |
| 1.2 CuDriver | `driver_count`, `driver_info`, `driver_load`, `driver_unload` |
| 1.2 CuInstaller | `console_read_line`, `fs_format`, `fs_mount` |
| reserved | `reserved[1]` |

`CuKernelApi` starts with `struct_size`, `abi_major`, `abi_minor`.  Exact
signatures are in `sdk/include/cu/kernel.h`; the signatures used by each slot
are listed in [`SLOT_API_ABI.md`](SLOT_API_ABI.md).

## Services

A module publishes a named, versioned vtable:

```c
CuService service = {
    "cu.hello", 1, 0, sizeof(CuService), &vtable, instance, 0, 0
};
api->service_publish(&service);
```

Every service vtable starts with `struct_size`, `abi_major`, `abi_minor`
and is append-only.  Consumers check `struct_size >= sizeof(UsedVtable)`
(or the end offset of a late field) and `abi_major` before reading a field.
`service_lookup` returns a copy with an incremented reference count released
by `service_unref`.  The kernel rejects duplicate service names,
incompatible major versions, and publications from a module that does not
own the declared capability.  Service names (`cu.log`, `cu.memory`, ...,
`cu.driver`) are reserved to their slots; see `SLOT_API_ABI.md`.

## Fixed slots and address windows

- AMD64: `CU_MODULE_SLOT_BASE = 0xFFFFFFFFD0000000`, `CU_MODULE_SLOT_SIZE =
  8 MiB`, `CU_MODULE_SLOT_COUNT = 32`; slot `N` is `base + N * 8 MiB`.
- AArch64: the architecture's 48-bit slot window with the same numbering and
  spacing; `sdk/ld/module-aarch64.ld` and
  `CuKernel-Standard-Modules/tools/build.py` define the link base.
- Linker symbols: `__slot_base` (absolute slot base), `__cukm_image_end`
  (BSS end); entry symbol `cu_module_load`; SDK helper symbols `memcpy`,
  `memmove`, `memset`, `strlen` provided by `sdk/src/cu_lib.cpp`.
- Slots 0..20 are the boot bundle (slots 0..18 required, `cu.hello` slot 19
  and `cu.driver` slot 20 optional); slot 21 is the on-demand `CuInstaller`;
  slots 22..31 are reserved.  See `SLOT_API_ABI.md` for the full address
  table and `SLOT_SYMBOLS.md` for symbol occupancy.

## Integrity and snapshot

CuMB entries carry SHA-256 of each CuKM.  The CuKM header carries a SHA-256
digest with the digest field zeroed.  The kernel validates both before
mapping code.  Signatures (Ed25519) are planned through CuLocker; the hash
is corruption detection, not a defence against a malicious boot loader.

Modules register per-domain snapshot providers through
`snapshot_register`; the core keeps the registry so modules loaded before
CuSnapshot can participate.  Providers are versioned and matched by module
name, module build id, and ABI.  Beta v1 restores user process active state
(A), kernel threads at registered safe points (B), and same-layout virtual
memory/register state (C); arbitrary kernel stacks across different layouts
(D) are not a release guarantee.

## ABI version history

- **1.0**: CuKM v1 fixed-slot entry, service registry, core allocation/
  logging/VM/snapshot fields.
- **1.1**: console, power, setting, whole-file fs, and module/service name
  queries; CuMagic `arch`/`sys` fields.
- **1.2** (`CU_ABI_MINOR = 2`, Cooper 2026Y12M baseline): thread, process,
  network, disk, extended fs, device, test, module load/unload, CuDriver
  (`CU_CAP_DRIVER`), and CuInstaller kernel extensions.  `cu.driver` slot 20
  and `CuInstaller` slot 21 are the optional 1.2 modules.
