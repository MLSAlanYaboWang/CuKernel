# Standard module set 1.1.0

Nineteen runtime CuKM modules form the Beta 1.1.0 bundle.  Each module has a
fixed slot, a `module.json`, a service header under `include/cu/services/`,
and at least one self-test published through `cu.test`.

| Slot | Module | Capabilities | Service |
|------|--------|--------------|---------|
| 0 | cu.log | log | `cu.log` v1: emit, level, ring dump |
| 1 | cu.memory | memory, log | `cu.memory` v1: kernel heap |
| 2 | cu.console | console, log | `cu.console` v1: write, put, columns, rows |
| 3 | cu.time | time, log | `cu.time` v1: ticks, frequency, delay |
| 4 | cu.thread | thread, time | `cu.thread` v1: create, exit, yield, sleep |
| 5 | cu.device | device, mmio, log | `cu.device` v1: enumerate, info |
| 6 | cu.disk | disk, drive, log | `cu.disk` v1: count, info, read, write |
| 7 | cu.fs | fs, disk | `cu.fs` v1: open, read, write, list, mkdir, remove |
| 8 | cu.net | net, log | `cu.net` v1: send, receive, address |
| 9 | cu.process | process, loader | `cu.process` v1: spawn, wait, exit code |
| 10 | cu.loader | loader, memory | `cu.loader` v1: load, run, inspect |
| 11 | cu.setting | setting, fs | `cu.setting` v1: get, set, flush |
| 12 | cu.power | power, log | `cu.power` v1: reboot, halt, shutdown |
| 13 | cu.monitor | monitor, log | `cu.monitor` v1: counters, snapshot |
| 14 | cu.locker | locker, thread | `cu.locker` v1: lock, unlock, trylock |
| 15 | cu.snapshot | snapshot, memory | `cu.snapshot` v1: register, save, restore |
| 16 | cu.bridge | bridge, process | `cu.bridge` v1: posix/nt syscall translation |
| 17 | cu.module | module, loader | `cu.module` v1: list, load, unload, query |
| 18 | cu.test | test, log | `cu.test` v1: register, run, report |

`cu.hello` (slot 19) remains an optional probe and is not counted among the
nineteen release services.

## Capability rule

A module may only call API entries granted by its manifest mask.  Proxies
return `CU_ERR_DENIED` when the caller's mask lacks the corresponding
capability.  Service tables are append-only; consumers check `struct_size`
and `abi_minor` before reading a late field.

## Build and bundle order

Dependency order: log, memory, console, time, thread, device, disk, fs, net,
process, loader, setting, power, monitor, locker, snapshot, bridge, module,
test.  `cu.memory` must start before any module that allocates; the core's
boot heap is only for module mapping.  The bundle is emitted as
`build/modules/bundle.json` and embedded by `cutool bundle`.

## AArch64

The module ABI is architecture-neutral.  AArch64 module images use the same
CuKM header and descriptor; the AArch64 loader window and per-arch build
flags live in `CuKernel-Standard-Modules/tools/build.py`.  Beta 1.1.0 ships
the full twenty-image set for both architectures, including CuMemory, and the
AArch64 loader binds the module heap exactly like AMD64.  Every module
registers its self-test with the core registry, so the release-wide
`ModuleTests` run reports nineteen passes before the optional `cu.hello`.
