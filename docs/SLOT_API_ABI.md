# Slot module API/ABI reference — Cooper 2026Y12M

This document is the per-slot API/ABI reference for the CuKernel fixed-slot
module set.  It complements `MODULE_ABI.md` (core boundary and ABI rules),
`MODULE_SET.md` (bundle composition) and `SLOT_SYMBOLS.md` (reserved and
occupied symbol names per slot).

Reference versions for Cooper 2026Y12M:

- Kernel/module ABI: `CU_ABI_MAJOR = 1`, `CU_ABI_MINOR = 2`,
  `CU_MODULE_ABI_MAJOR = 1`, `CU_MODULE_ABI_MINOR = 2`.
- Service vtable ABI: `CU_SERVICE_ABI_MAJOR = 1`, `CU_SERVICE_ABI_MINOR = 1`.
- Standard-module manifests (`module.json`) currently carry per-module
  versions `1.1.0` (release services 0..18), `0.1.0` (`cu.hello`, slot 19)
  and `1.2.0` (`cu.driver` slot 20, `CuInstaller` slot 21).
- The module entry is `cu_module_load`; the CuKM member set and fixed-slot
  layout are described in `docs/formats/SPEC.md` and `sdk/include/cu/`.

## Fixed slot window

AMD64 slot base is `CU_MODULE_SLOT_BASE = 0xFFFFFFFFD0000000`; each slot is
`CU_MODULE_SLOT_SIZE = 8 MiB`; `CU_MODULE_SLOT_COUNT = 32`.  Slot `N` owns
`[base + N*8MiB, base + (N+1)*8MiB)`.  AArch64 uses the architecture's
48-bit window in its module linker script with the same slot numbering and
8 MiB spacing.  CuKM images are non-PIE with no relocations; every segment
must fit in its slot and W+X is rejected.  The linker defines
`__slot_base = CU_MODULE_SLOT_BASE + slot * CU_MODULE_SLOT_SIZE`.

| Slot | Base address (AMD64) | Module | Bundle | Service |
|------|---------------------|--------|--------|---------|
| 0 | `0xFFFFFFFFD0000000` | `cu.log` | required | `cu.log` |
| 1 | `0xFFFFFFFFD0800000` | `cu.memory` | required | `cu.memory` |
| 2 | `0xFFFFFFFFD1000000` | `cu.console` | required | `cu.console` |
| 3 | `0xFFFFFFFFD1800000` | `cu.time` | required | `cu.time` |
| 4 | `0xFFFFFFFFD2000000` | `cu.thread` | required | `cu.thread` |
| 5 | `0xFFFFFFFFD2800000` | `cu.device` | required | `cu.device` |
| 6 | `0xFFFFFFFFD3000000` | `cu.disk` | required | `cu.disk` |
| 7 | `0xFFFFFFFFD3800000` | `cu.fs` | required | `cu.fs` |
| 8 | `0xFFFFFFFFD4000000` | `cu.net` | required | `cu.net` |
| 9 | `0xFFFFFFFFD4800000` | `cu.process` | required | `cu.process` |
| 10 | `0xFFFFFFFFD5000000` | `cu.loader` | required | `cu.loader` |
| 11 | `0xFFFFFFFFD5800000` | `cu.setting` | required | `cu.setting` |
| 12 | `0xFFFFFFFFD6000000` | `cu.power` | required | `cu.power` |
| 13 | `0xFFFFFFFFD6800000` | `cu.monitor` | required | `cu.monitor` |
| 14 | `0xFFFFFFFFD7000000` | `cu.locker` | required | `cu.locker` |
| 15 | `0xFFFFFFFFD7800000` | `cu.snapshot` | required | `cu.snapshot` |
| 16 | `0xFFFFFFFFD8000000` | `cu.bridge` | required | `cu.bridge` |
| 17 | `0xFFFFFFFFD8800000` | `cu.module` | required | `cu.module` |
| 18 | `0xFFFFFFFFD9000000` | `cu.test` | required | `cu.test` |
| 19 | `0xFFFFFFFFD9800000` | `cu.hello` | optional | `cu.hello` |
| 20 | `0xFFFFFFFFDA000000` | `cu.driver` | optional | `cu.driver` |
| 21 | `0xFFFFFFFFDA800000` | `CuInstaller` | on demand | none (no publish) |
| 22..31 | `0xFFFFFFFFDB000000`.. | reserved | — | — |

Bundle order is slot order (0..20 in the boot bundle; 21 is excluded and
built into `dist/installer/`).  A dependency must have a smaller slot number;
duplicate slots and forward dependencies are rejected by the module build
tool.

## Common module contract

Every module image exports:

```c
const CuModuleDescriptor* cu_module_load(const CuKernelApi* api,
                                         CuModuleSelf* self);
```

`cu_module_load` may return `null` if `api->abi_major != CU_ABI_MAJOR` or
the arguments are null.  The kernel calls `init(api, self)`, then `start()`
in dependency/slot order after all modules have initialized; `stop()` and
`deinit()` run in reverse order on unload.  `CuModuleSelf` supplies
`module_id`, `slot_base`, `capabilities` and the module name; `CuModuleSelf`
is read-only to the module.

`CuModuleDescriptor` is a C struct with `struct_size` (must be at least the
Beta v1 size), `abi_major`/`abi_minor`, `flags`
(`PERSISTENT`, `THREAD_SAFE`, `OPTIONAL`), `name`, `version`, capability
mask, `dependencies` + count, lifecycle callbacks `init/start/stop/deinit`,
and `snapshot_ops`.  The names, versions, capability masks and slots must
match `module.json` and the CuMB entry.

### Kernel API used by modules

`CuKernelApi` (`sdk/include/cu/kernel.h`) is append-only and passed as the
same pointer to every module.  A module must check `api->struct_size` (or
the `CU_API_HAS(api, field)` helper) before calling any field added after
ABI 1.0.  The current layout, in order:

| Group | Fields |
|-------|--------|
| ABI identity | `struct_size`, `abi_major`, `abi_minor` |
| Core | `log`, `alloc`, `free`, `service_publish`, `service_lookup`, `service_unref`, `capabilities`, `cpu_id`, `ticks`, `panic` |
| Snapshot/VM | `snapshot_register`, `snapshot_unregister`, `alloc_frame`, `free_frame`, `map_page` |
| 1.1 additions | `console_write`, `console_put`, `console_columns`, `console_rows`, `power_reboot`, `power_halt`, `setting_get`, `setting_set`, `fs_read`, `fs_write`, `module_count`, `module_name`, `service_count`, `service_name` |
| 1.2 execution | `thread_create`, `thread_yield`, `thread_sleep`, `thread_exit`, `thread_current`, `thread_count`, `thread_state`, `thread_terminate`, `process_spawn`, `process_wait`, `process_exit_status`, `process_kill`, `process_current` |
| 1.2 network/storage | `net_open`, `net_close`, `net_send`, `net_receive`, `net_ping`, `net_local_ipv4`, `net_links`, `net_configure`, `disk_count`, `disk_info`, `disk_read`, `disk_write`, `fs_stat`, `fs_list`, `fs_mkdir`, `fs_remove`, `fs_rename`, `fs_truncate`, `fs_volume_count`, `fs_volume_info`, `device_count`, `device_info`, `test_register`, `test_run_all`, `module_load`, `module_unload` |
| 1.2 CuDriver | `driver_count`, `driver_info`, `driver_load`, `driver_unload` |
| 1.2 CuInstaller | `console_read_line`, `fs_format`, `fs_mount` |
| Reserved | `reserved[1]` |

Status codes are `CU_OK = 0` and negative `CuStatus` values
`CU_ERR_INVALID`, `CU_ERR_NOMEM`, `CU_ERR_BOUNDS`, `CU_ERR_FORMAT`,
`CU_ERR_ABI`, `CU_ERR_CAPABILITY`, `CU_ERR_DEPENDENCY`, `CU_ERR_BUSY`,
`CU_ERR_UNSUPPORTED`, `CU_ERR_IO`, `CU_ERR_FAULT`, `CU_ERR_STATE`.  API
calls gated by a module capability return `CU_ERR_CAPABILITY` (or
`CU_ERR_DENIED` for service proxies) when the caller's manifest mask lacks
the bit.  Capability bits are defined in `sdk/include/cu/capability.h`
(`log, console, memory, device, irq, mmio, dma, disk, fs, net, thread,
process, bridge, loader, snapshot, power, setting, drive, monitor, locker,
test, module, time, phys, vmm, driver`).

### Service publication

A service is a `CuService` descriptor:

```c
typedef struct CuService {
    const char* name;
    CuU16 abi_major;
    CuU16 abi_minor;
    CuU32 struct_size;
    const void* vtable;
    void* instance;
    CuU32 owner_module;   /* filled by kernel */
    CuU32 refcount;       /* filled by kernel */
} CuService;
```

Every vtable starts with `struct_size`, `abi_major`, `abi_minor` and is
append-only.  Consumers check `struct_size >= sizeof(UsedVtable)` (or the
individual late field's end offset) and `abi_major == 1` before calling.
`service_publish` rejects duplicate names and capability violations;
`service_lookup` returns a referenced copy that the consumer releases with
`service_unref`.  Modules must keep the descriptor and vtable in static
storage for the module lifetime.  Service names are reserved to their slots:
no other module may publish the same name.

## Slot API/ABI

The detailed signatures below are the normative C ABI from
`CuKernel-Standard-Modules/include/cu/services/*.h`.

### Slot 0 — `cu.log`

- Service: `cu.log`, vtable `CuLogVtable`, header `services/log.h`.
- Capability: `log`; dependencies: none; self-test: `cu.log`.
- API:

```c
typedef CuI32 (*CuLogDumpCallback)(CuU32 level, const char* text,
                                   void* context);
typedef struct CuLogVtable {
    CuU32 struct_size;
    CuU16 abi_major;
    CuU16 abi_minor;
    CuI32 (*emit)(CuU32 level, const char* text); /* 4 KiB ring + kernel log */
    CuU32 (*count)(void);                          /* monotonic emitted count */
    CuU32 (*dump)(CuLogDumpCallback cb, void* ctx);/* oldest first; returns count */
} CuLogVtable;
```

### Slot 1 — `cu.memory`

- Service: `cu.memory`, vtable `CuMemoryVtable`, header `cu/memory.h`.
- Capabilities: `memory, log`; dependencies: none; self-test: `cu.memory`.
- API:

```c
typedef struct CuHeapStatistics {
    CuU64 virtual_base, mapped_bytes, used_bytes, free_bytes;
    CuU64 largest_free, free_blocks, allocated_blocks, allocation_count;
} CuHeapStatistics;

typedef struct CuMemoryVtable {
    CuU32 struct_size;
    void* (*alloc)(CuU64 size, CuU64 alignment);
    void (*free)(void* pointer);
    CuI32 (*statistics)(CuHeapStatistics* out);
} CuMemoryVtable;
```

  This v1 vtable is the legacy layout (it has no `abi_major`/`abi_minor`
  prefix; consumers check `struct_size >= sizeof(CuMemoryVtable)`).  The
  service descriptor is published with `CU_ABI_MAJOR/CU_ABI_MINOR` (1.2)
  and the module owns the kernel heap; `alloc` returns 16-byte-aligned
  blocks, `free` coalesces adjacent blocks, and `statistics` fills the
  `CuHeapStatistics` snapshot.  The core's physical frame allocator and
  page-table walker remain in the kernel and are reached through
  `api->alloc_frame/free_frame/map_page`.

### Slot 2 — `cu.console`

- Service: `cu.console`, vtable `CuConsoleVtable`, header `services/console.h`.
- Capabilities: `console, log`; dependencies: `cu.log`; self-test:
  `cu.console`.
- API:

```c
typedef struct CuConsoleVtable {
    CuU32 struct_size; CuU16 abi_major; CuU16 abi_minor;
    void (*write)(const char* text);
    void (*put)(CuU8 value);
    CuU32 (*columns)(void);
    CuU32 (*rows)(void);
} CuConsoleVtable;
```

Each operation forwards to the matching 1.1 kernel API field and returns
`CU_ERR_UNSUPPORTED` when the field is absent or returns zero for queries.

### Slot 3 — `cu.time`

- Service: `cu.time`, vtable `CuTimeVtable`, header `services/time.h`.
- Capabilities: `time, log`; dependencies: `cu.log`; self-test: `cu.time`.
- API: `ticks()` (`CuU64`), `frequency()` (`CuU32`, 100 Hz),
  `milliseconds()` (`CuU64` = ticks*1000/frequency), `delay(CuU32 ms)`
  (busy backoff using `thread_sleep` when present, otherwise yield loop).
  `CU_TIME_FREQUENCY_HZ = 100`.

### Slot 4 — `cu.thread`

- Service: `cu.thread`, vtable `CuThreadVtable`, header `services/thread.h`.
- Capabilities: `thread, time`; dependencies: none; self-test: `cu.thread`.
- API:

```c
typedef struct CuThreadVtable {
    CuU32 struct_size; CuU16 abi_major; CuU16 abi_minor;
    CuI32 (*register_self)(const char* name, CuU32* id);
    CuU32 (*count)(void);
    const char* (*name)(CuU32 index);
    CuI32 (*create)(const char* name, void (*entry)(void*), void* arg,
                    CuU32* id);
    CuI32 (*spawn)(const char* name, void (*entry)(void*), void* arg,
                   CuU32* id);
    void (*yield)(void);
    void (*sleep)(CuU32 milliseconds);
    CuI32 (*exit)(CuU32 code);
} CuThreadVtable;
```

The named-context registry stores up to `CU_THREAD_MAX_NAMES = 32` names of
`CU_THREAD_NAME_BYTES = 32` bytes.

### Slot 5 — `cu.device`

- Service: `cu.device`, vtable `CuDeviceVtable`, header `services/device.h`.
- Capabilities: `device, mmio, log`; dependencies: `cu.log`; self-test:
  `cu.device`.
- API: `count()`, `info(index, CuDeviceInfo*)`, `register_device(info)`.
- Data:

```c
typedef struct CuDeviceInfo {
    CuU32 id, bus, class_code, vendor, device, flags;
    char name[48];
} CuDeviceInfo;
```

`CU_DEVICE_MAX = 32`, `CU_DEVICE_NAME_BYTES = 48`.  The table starts empty
and is fed by `register_device()`; the module also exports the weak symbol
`cu_device_register(const CuDeviceInfo*)` as the discoverer hook.  Slot 5
reserves the symbol name `cu_device_register`.

### Slot 6 — `cu.disk`

- Service: `cu.disk`, vtable `CuDiskVtable`, header `services/disk.h`.
- Capabilities: `disk, drive, log`; dependencies: `cu.log`; self-test:
  `cu.disk`.
- API: `count()`, `info(index, CuDiskInfo*)`, `read(disk, lba, buffer,
  sectors)`, `write(disk, lba, buffer, sectors)`.  Metadata:

```c
typedef struct CuDiskInfo {
    CuU32 index, sector_size;
    CuU64 sector_count;
    CuU32 flags;
    char name[48];
} CuDiskInfo;
```

`CU_DISK_MAX = 8`, `CU_DISK_NAME_BYTES = 48`; I/O forwards to
`api->disk_read/disk_write` and returns `CU_ERR_IO`/`CU_ERR_UNSUPPORTED`
on failure.

### Slot 7 — `cu.fs`

- Service: `cu.fs`, vtable `CuFsVtable`, header `services/fs.h`.
- Capabilities: `fs, disk`; dependencies: none; self-test: `cu.fs`.
- API:

```c
typedef struct CuFsVtable {
    CuU32 struct_size; CuU16 abi_major; CuU16 abi_minor;
    CuI32 (*read)(const char* path, void* buffer, CuU64 capacity, CuU64* size);
    CuI32 (*write)(const char* path, const void* buffer, CuU64 size,
                   CuU32 flags);
    CuI32 (*open)(const char* path, CuU32 flags, CuU32* handle);
    CuI32 (*close)(CuU32 handle);
    CuI32 (*list)(const char* path, void* buffer, CuU64 capacity, CuU64* size);
    CuI32 (*mkdir)(const char* path);
    CuI32 (*remove)(const char* path);
} CuFsVtable;
```

`CU_FS_WRITE_TRUNCATE = 0`, `CU_FS_WRITE_APPEND = 1`.  Whole-file
read/write use `api->fs_read/fs_write`; stat/list/mkdir/remove/rename/
truncate/volume queries are gated through the 1.2 `api->fs_*` additions.

### Slot 8 — `cu.net`

- Service: `cu.net`, vtable `CuNetVtable`, header `services/net.h`.
- Capabilities: `net, log`; dependencies: `cu.log`; self-test: `cu.net`.
- API (1.2 vtable; early fields are the loopback queue and late fields are
  guarded by `struct_size`):

```c
typedef struct CuNetPingStats {
    CuU32 sent, received, min_ms, max_ms, average_ms;
} CuNetPingStats;

typedef struct CuNetVtable {
    CuU32 struct_size; CuU16 abi_major; CuU16 abi_minor;
    CuI32 (*send)(CuU32 destination, const void* data, CuU32 length);
    CuI32 (*receive)(void* buffer, CuU32 capacity, CuU32* length,
                     CuU32* source);
    CuU32 (*address)(void);
    CuU32 (*queued)(void);
    CuI32 (*open_connection)(CuU32 address, CuU32 port, CuU32* id);
    CuI32 (*close_connection)(CuU32 id);
    CuI32 (*send_to)(CuU32 id, const void* data, CuU32 length);
    CuI32 (*receive_from)(CuU32 id, void* buffer, CuU32 capacity,
                          CuU32* length);
    CuI32 (*ping)(CuU32 address, CuU32 count, CuU32 timeout_ms,
                  CuNetPingStats* stats);
    CuU32 (*link_count)(void);
    CuI32 (*configure)(CuU32 address, CuU32 netmask, CuU32 gateway);
} CuNetVtable;
```

`CU_NET_QUEUE_DEPTH = 8`, `CU_NET_PACKET_BYTES = 256`.  Connections and
ICMP use the 1.2 kernel API (`net_open/close/send/receive/ping/configure`).

### Slot 9 — `cu.process`

- Service: `cu.process`, vtable `CuProcessVtable`, header
  `services/process.h`.
- Capabilities: `process, loader`; dependencies: none; self-test:
  `cu.process`.
- API:

```c
typedef struct CuProcessVtable {
    CuU32 struct_size; CuU16 abi_major; CuU16 abi_minor;
    CuI32 (*register_process)(const char* name, CuU32* id);
    CuU32 (*count)(void);
    const char* (*name)(CuU32 index);
    CuI32 (*spawn)(const char* path, const char* const* arguments,
                   CuU32 argument_count, CuU32* id);
    CuI32 (*wait)(CuU32 id, CuI32* status);
    CuI32 (*exit_status)(CuU32 id, CuI32* status);
} CuProcessVtable;
```

`CU_PROCESS_MAX = 32`, `CU_PROCESS_NAME_BYTES = 32`.  Spawn/wait/status/
kill use `api->process_spawn/process_wait/process_exit_status/process_kill`
where present; exit status is a signed `CuI32`.

### Slot 10 — `cu.loader`

- Service: `cu.loader`, vtable `CuLoaderVtable`, header
  `services/loader.h`.
- Capabilities: `loader, memory`; dependencies: none; self-test:
  `cu.loader`.
- API:

```c
typedef enum CuLoaderFormat {
    CU_LOADER_FORMAT_UNKNOWN = 0,
    CU_LOADER_FORMAT_CUEX = 1,
    CU_LOADER_FORMAT_POEX = 2
} CuLoaderFormat;

typedef struct CuLoaderImageInfo {
    CuU64 size;
    CuU32 magic;
    CuU32 format;
} CuLoaderImageInfo;

typedef struct CuLoaderVtable {
    CuU32 struct_size; CuU16 abi_major; CuU16 abi_minor;
    CuI32 (*validate)(const char* path, CuLoaderImageInfo* output);
    CuI32 (*inspect)(const char* path, CuLoaderImageInfo* output);
    CuI32 (*run)(const char* path, const char* const* arguments,
                 CuU32 argument_count);
} CuLoaderVtable;
```

`CU_LOADER_BUFFER_BYTES = 4096`, magic constants `CUEX` (`0x58455543`) and
`PoEx` (`0x78456F50`).  Images up to 8 MiB are read through the module heap;
`run` delegates to `cu.process` and returns its exit status.

### Slot 11 — `cu.setting`

- Service: `cu.setting`, vtable `CuSettingVtable`, header
  `services/setting.h`.
- Capabilities: `setting, fs`; dependencies: none; self-test:
  `cu.setting`.
- API: `get(key, output, capacity)`, `set(key, value)`, `flush()`.  `get`/
  `set` forward to `api->setting_get/setting_set` (`/system/settings.cfg`);
  `flush` is a compatibility no-op returning `CU_OK` when the API exists and
  `CU_ERR_UNSUPPORTED` otherwise.

### Slot 12 — `cu.power`

- Service: `cu.power`, vtable `CuPowerVtable`, header `services/power.h`.
- Capabilities: `power, log`; dependencies: `cu.log`; self-test:
  `cu.power`.
- API: `reboot()`, `halt()`, `shutdown()`.  `reboot`/`halt` forward to
  `api->power_reboot/power_halt`; `shutdown` is `halt` when supported.

### Slot 13 — `cu.monitor`

- Service: `cu.monitor`, vtable `CuMonitorVtable`, header
  `services/monitor.h`.
- Capabilities: `monitor, log`; dependencies: `cu.log`; self-test:
  `cu.monitor`.
- API: `note_call()`, `note_error()`, `snapshot(CuMonitorSnapshot*)`,
  `uptime_milliseconds()`.  `CuMonitorSnapshot` holds `calls`, `errors`,
  `uptime_ticks`, `uptime_milliseconds` (`CuU64` each); uptime uses the
  100 Hz `cu.time` frequency.

### Slot 14 — `cu.locker`

- Service: `cu.locker`, vtable `CuLockerVtable`, header
  `services/locker.h`.
- Capabilities: `locker, thread`; dependencies: none; self-test:
  `cu.locker`.
- API: `init(CuLock*)`, `lock(CuLock*)`, `trylock(CuLock*)`,
  `unlock(CuLock*)`.  `CuLock` is a caller-owned `volatile CuU32 state`
  (zero-initialize or `init`); lock/trylock are atomic test-and-set spin
  locks returning `CU_OK`/`CU_ERR_BUSY`.

### Slot 15 — `cu.snapshot`

- Service: `cu.snapshot`, vtable `CuSnapshotVtable`, header
  `services/snapshot.h`.
- Capabilities: `snapshot, memory`; dependencies: none; self-test:
  `cu.snapshot`.
- API: `register_provider(const CuSnapshotProvider*)`,
  `unregister_provider(const char* name)`, `count()`, `enumerate(index)`.
  `CU_SNAPSHOT_MAX_PROVIDERS = 16`, `CU_SNAPSHOT_NAME_BYTES = 48`.  The
  module keeps a private registry and also registers itself through
  `api->snapshot_register` when available.  `CuSnapshotProvider`
  (`sdk/include/cu/snapshot.h`) carries `struct_size`, `name`, `version`,
  `flags`, `save`, `restore`, `instance`.

### Slot 16 — `cu.bridge`

- Service: `cu.bridge`, vtable `CuBridgeVtable`, header
  `services/bridge.h`.
- Capabilities: `bridge, process`; dependencies: none; self-test:
  `cu.bridge`.
- API:

```c
typedef struct CuSyscallMapping {
    CuU32 cu_number, posix_number, nt_number;
    const char* name;
} CuSyscallMapping;

typedef struct CuSyscallInfo {
    CuU32 cu_number, posix_number, nt_number;
    char name[32];
} CuSyscallInfo;

typedef struct CuBridgeVtable {
    CuU32 struct_size; CuU16 abi_major; CuU16 abi_minor;
    CuI32 (*register_mapping)(const CuSyscallMapping* mapping);
    CuI32 (*lookup)(CuU32 cu_number, CuSyscallInfo* output);
    CuI32 (*translate)(CuU32 from_system, CuU32 from_number,
                       CuU32 to_system, CuU32* output_number);
    CuU32 (*count)(void);
} CuBridgeVtable;
```

`CU_BRIDGE_MAX_MAPPINGS = 48`, `CU_BRIDGE_NAME_BYTES = 32`,
`CU_BRIDGE_UNMAPPED = 0xFFFFFFFF`.  The table is seeded from
`sdk/include/cu/syscall.h`; `translate` uses `CU_SYS_ABI_CU`, `_POSIX`,
`_NT`.

### Slot 17 — `cu.module`

- Service: `cu.module`, vtable `CuModuleServiceVtable`, header
  `services/module.h`.
- Capabilities: `module, loader`; dependencies: none; self-test:
  `cu.module`.
- API:

```c
typedef struct CuModuleServiceVtable {
    CuU32 struct_size; CuU16 abi_major; CuU16 abi_minor;
    CuU32 (*count)(void);
    const char* (*name)(CuU32 index);
    CuU32 (*service_count)(void);
    const char* (*service_name)(CuU32 index);
    CuI32 (*list)(char* buffer, CuU32 capacity, CuU32* written);
    CuI32 (*load)(const char* path);
    CuI32 (*unload)(const char* name);
} CuModuleServiceVtable;
```

`count/name/service_count/service_name` forward to the registry API;
`list` formats module lines into `buffer` and sets `written`; `load/unload`
forward to `api->module_load/module_unload` and return
`CU_ERR_UNSUPPORTED` when the 1.2 API is absent.

### Slot 18 — `cu.test`

- Service: `cu.test`, vtable `CuTestVtable`, header `services/test.h`.
- Capabilities: `test, log`; dependencies: `cu.log`; self-test:
  `cu.test`.
- API: `register_test(name, function)`, `count()`,
  `run_all(CuU32* passed, CuU32* failed)`, `test_name(index)`.
  `CuTestFunction` is `CuI32 (*)(void)`, `CU_TEST_MAX = 32`,
  `CU_TEST_NAME_BYTES = 40`.  `cu_test_register(api, name, fn)` helper
  first uses `api->test_register` (1.2 core registry) and otherwise falls
  back to looking up the `cu.test` service vtable, so earlier modules can
  still register self-tests.  `run_all` calls each callback and logs
  pass/fail.

### Slot 19 — `cu.hello` (optional probe)

- Module version `0.1.0`, optional, `PERSISTENT | OPTIONAL`.
- Capability: `log`; dependency: `cu.log`.
- Service: `cu.hello`, private probe vtable in `modules/hello/hello.cpp`:
  `struct_size`, `abi_major`, `abi_minor`, `CuU32 (*ping)(void)`; `ping()`
  returns `0x43554B4E` (`'CUKN'`).  The module publishes `cu.hello`,
  registers a self-test named `cu.hello`, and is retained in the default
  bundle for ABI smoke testing.

### Slot 20 — `cu.driver` (optional CuDv registry)

- Module version `1.2.0`, optional.
- Capabilities: `driver, log`; dependency: `cu.log`.
- Service: `cu.driver`, vtable `CuDriverVtable`, header
  `services/driver.h`.

```c
typedef struct CuDriverInfo {
    CuU32 id;
    CuU32 arch;          /* 1 x86_64, 2 aarch64, 0 any */
    CuU64 payload_size;
    CuU32 flags;         /* 1 validated, 2 payload for this arch */
    char name[48];
    char version[24];
    char description[96];
} CuDriverInfo;

typedef struct CuDriverVtable {
    CuU32 struct_size; CuU16 abi_major; CuU16 abi_minor;
    CuU32 (*count)(void);
    CuI32 (*info)(CuU32 index, CuDriverInfo* output);
    CuI32 (*load)(const char* name);
    CuI32 (*unload)(const char* name);
} CuDriverVtable;
```

`CU_DRIVER_MAX = 16`; the registry mirrors `/system/drivers`,
`/disk1/system/drivers`, `/disk1/drivers`, `/disk1`, `/software/drivers`.
`load` validates and marks a package `[loaded]`; `unload` clears the state.
The 1.2 kernel API fields `driver_count/driver_info/driver_load/
driver_unload` are append-only and guarded by `CU_API_HAS`.

### Slot 21 — `CuInstaller` (on-demand, not in boot bundle)

- Manifest name `CuInstaller`, version `1.2.0`, `bundle: false`; built for
  AMD64 and AArch64 into `dist/installer/CuInstaller.cukm` and
  `CuInstaller-aarch64.cukm`.
- Capabilities: `log, console, fs, drive`; dependencies: `cu.log`,
  `cu.fs`, `cu.disk`.
- No service is published.  `LoadModule CuInstaller` starts it; it takes
  over the console, lists block devices, asks for a target disk, formats it
  as CuFS (`api->fs_format(device, 2)`), mounts it
  (`api->fs_mount(device, 2)`), recursively copies `/disk1`, writes
  `system/install.log`, and returns to the shell.  It requires the 1.2
  kernel fields `console_read_line`, `fs_format`, `fs_mount` and reports
  `CU_ERR_UNSUPPORTED` when absent.

### Slots 22..31 (reserved)

Slots 22..31 are reserved for future Cooper releases.  They have no
standard module, service name or symbol occupancy.  Do not assign a slot
outside a published slot table; new slots must be appended after 21 and
documented in this file and `SLOT_SYMBOLS.md`.

## Compatibility rules

1. ABI fields and vtable entries are append-only; never reorder or resize
   an existing field.  Bump the minor version for additions and the major
   version for incompatible changes.
2. Consumers check `struct_size`/`abi_major`/`abi_minor` before touching a
   late field; producers reject incompatible majors in `cu_module_load`.
3. Capability masks are policy boundaries checked on API entry and service
   lookup; a module may only call API entries granted by its manifest.
4. Modules are non-PIE fixed-slot images; no dynamic imports or
   relocations.  All code/data must stay inside the assigned 8 MiB slot.
5. Service names, `cu_module_load`, `__slot_base`, `__cukm_image_end` and
   SDK helper symbols (`memcpy`, `memmove`, `memset`, `strlen`) are
   reserved; see `SLOT_SYMBOLS.md` for the per-slot occupied names.
