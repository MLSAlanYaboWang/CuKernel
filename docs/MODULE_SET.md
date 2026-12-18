# Standard module set — Cooper 2026Y12M

The Cooper 2026Y12M standard bundle contains twenty-one runtime-loaded CuKM
images on both AMD64 and AArch64: nineteen required release services in slots
0..18, the optional `cu.hello` probe in slot 19, and the optional `cu.driver`
CuDv registry in slot 20.  `CuInstaller` (slot 21) is built for both
architectures but excluded from the boot bundle; load it on demand with
`LoadModule CuInstaller`.  Slots 22..31 are reserved.

| Slot | Module | Version | Capabilities | Service |
|------|--------|---------|--------------|---------|
| 0 | cu.log | 1.1.0 | log | `cu.log` v1: emit, count, dump |
| 1 | cu.memory | 1.1.0 | memory, log | `cu.memory` v1: alloc, free, statistics |
| 2 | cu.console | 1.1.0 | console, log | `cu.console` v1: write, put, columns, rows |
| 3 | cu.time | 1.1.0 | time, log | `cu.time` v1: ticks, frequency, milliseconds, delay |
| 4 | cu.thread | 1.1.0 | thread, time | `cu.thread` v1: create, spawn, yield, sleep, exit |
| 5 | cu.device | 1.1.0 | device, mmio, log | `cu.device` v1: count, info, register_device |
| 6 | cu.disk | 1.1.0 | disk, drive, log | `cu.disk` v1: count, info, read, write |
| 7 | cu.fs | 1.1.0 | fs, disk | `cu.fs` v1: read, write, open, close, list, mkdir, remove |
| 8 | cu.net | 1.1.0 | net, log | `cu.net` v1: send, receive, connections, ping, configure |
| 9 | cu.process | 1.1.0 | process, loader | `cu.process` v1: register, spawn, wait, exit_status |
| 10 | cu.loader | 1.1.0 | loader, memory | `cu.loader` v1: validate, inspect, run |
| 11 | cu.setting | 1.1.0 | setting, fs | `cu.setting` v1: get, set, flush |
| 12 | cu.power | 1.1.0 | power, log | `cu.power` v1: reboot, halt, shutdown |
| 13 | cu.monitor | 1.1.0 | monitor, log | `cu.monitor` v1: note_call, note_error, snapshot, uptime |
| 14 | cu.locker | 1.1.0 | locker, thread | `cu.locker` v1: init, lock, trylock, unlock |
| 15 | cu.snapshot | 1.1.0 | snapshot, memory | `cu.snapshot` v1: register_provider, unregister, enumerate |
| 16 | cu.bridge | 1.1.0 | bridge, process | `cu.bridge` v1: register_mapping, lookup, translate |
| 17 | cu.module | 1.1.0 | module, loader | `cu.module` v1: count, name, list, load, unload |
| 18 | cu.test | 1.1.0 | test, log | `cu.test` v1: register_test, count, run_all, test_name |
| 19 | cu.hello | 0.1.0 | log | `cu.hello` optional probe |
| 20 | cu.driver | 1.2.0 | driver, log | `cu.driver` v1: count, info, load, unload |
| 21 | CuInstaller | 1.2.0 | log, console, fs, drive | none (on-demand installer module) |
| 22..31 | reserved | — | — | — |

Full per-slot method signatures and data structures are in
[`SLOT_API_ABI.md`](SLOT_API_ABI.md); reserved and occupied symbol names per
slot are in [`SLOT_SYMBOLS.md`](SLOT_SYMBOLS.md).

## Capability rule

A module may only call API entries granted by its manifest mask.  Proxies
return `CU_ERR_DENIED` when the caller's mask lacks the corresponding
capability.  Service tables are append-only; consumers check `struct_size`
and `abi_minor` before reading a late field.  See `MODULE_ABI.md` for the
complete `CuKernelApi` layout and capability bit table.

## Build and bundle order

Dependency order: log, memory, console, time, thread, device, disk, fs, net,
process, loader, setting, power, monitor, locker, snapshot, bridge, module,
test, hello, driver.  A dependency must have a smaller slot number; duplicate
slots and forward dependencies are rejected by the module build tool.
`cu.memory` must start before any module that allocates; the core's boot heap
is only for module mapping.  The bundle is emitted as
`build/modules/bundle.json` and embedded by `cutool bundle`.
`CuInstaller` is emitted with `"bundle": false` and copied to
`dist/installer/` instead of the boot bundle.

## AArch64

The module ABI is architecture-neutral.  AArch64 module images use the same
CuKM header and descriptor; the AArch64 loader window and per-arch build
flags live in `CuKernel-Standard-Modules/tools/build.py`.  Cooper 2026Y12M
ships the full twenty-one-image bundle for both architectures, including
CuMemory, and the AArch64 loader binds the module heap exactly like AMD64.
Every module registers its self-test with the core registry, so the
release-wide `ModuleTests` run reports twenty passes (the nineteen release
services plus the optional `cu.driver`).
