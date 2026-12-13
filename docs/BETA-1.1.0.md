# CuKernel Beta 1.1.0 — CooperOS MVP

Status: implementation baseline, 2026-12-12.

Beta 1.1.0 turns the modular Beta 1 kernel into the first CooperOS release
baseline.  The kernel repository stays the platform; the distribution, the
package source and the developer tooling live in sibling repositories.

## Repositories

| Repository | Role |
|------------|------|
| `CuKernel` | kernel, boot, SDK, module ABI, CuEx/PoEx loaders, shell |
| `CuKernel-Standard-Modules` | runtime CuKM modules and build driver |
| `CuKernel-Standard-Modules-Attack-Test` | rejection/fuzz corpus |
| `CooperOS` | distribution: composes kernel + modules + packages into ISOs and disk images |
| `Cooper-Software` | `CuPk` package sources (the main software source) |
| `CuCo-Develop-Kits` | VS Code / JetBrains plugins, virtual environment, compiler wrappers |

`CooperOS` depends on the other repositories by path or by pinned
`external.lock` entries; it never copies kernel sources.

## Standard kernel root

```
CuKernel/
  README.md  LICENSE  STYLE.md  Makefile  build.py  external.lock
  docs/            specifications, screenshots, release notes
    formats/       CuPack, CuEx, CuCm, CuSh, CuPk, CuIc, CuFS
  include/         kernel and platform headers (was `include/`)
  src/             freestanding kernel sources (was `source/`)
    boot/  module/
  sdk/             module SDK: headers, linker script, cu_lib
  tests/           host and guest test programs and harnesses
  tools/
    cutool/        CuKM/CuMB reference writer
    popack/        PoEx/PoDL reference writer
    cuco/          CuCm/CuSh/CuPk/CuIc/CuZipper/CuPackage toolchain
    binarycast/    .exe/.dll/.lib/.elf/.so/.a/... converter
    cufs/          CuFS formatter and image tool
    linker/        CuLinker (CuEx linker)
    images/        FAT32/CuFS/VMware image helpers
    mxa/           MXA reference Python package
    vendor/        untracked NASM and QEMU binaries
  dist/            build products (ignored)
  build/           intermediate products (ignored)
```

Anything that produces build output goes to `build/` or `dist/`.  Only source,
specifications and reproducible tooling are tracked at the root.

## Execution model

```
 firmware -> CuKernel core -> CuKM bundle (kernel services)
                              -> CuShell (ring 0)
                                   -> CuSh script
                                        -> CuCm command (ring 3 CuEx/PoEx)
                                             -> int 0x80 syscalls
```

CuShell keeps only language intrinsics (`cd`, `set`, `if`, `call`, `exit`)
and the `Help` entry point.  Everything else is a CuCm installed by a CuPk.
The kernel keeps its diagnostic commands (`info`, `mem`, `heap`, `disks`, …)
behind `LegacyBuiltins=True` for bootstrap and recovery; CooperOS ships
`/system/settings.cfg` with `LegacyBuiltins=False`.

## Formats

| Extension | Container | Spec |
|-----------|-----------|------|
| `.cuex` `.cudl` `.cusl` | MXA-wrapped CuEx/CuPack | `docs/formats/SPEC.md`, `MXA-DRAFT.md` |
| `.poex` `.podl` `.posl` | PoEx/PoDL containers | `docs/formats/PO.md` |
| `.cucm` | MXA | `docs/formats/CUCM.md` |
| `.cush` | UTF-8 text | `docs/formats/CUSH.md` |
| `.cupk` | MXA | `docs/formats/CUPK.md` |
| `.cuic` | MXA | `docs/formats/CUIC.md` |
| CuFS volume | block image | `docs/formats/CUFS.md` |

CuEx gains `arch` (x86_64/aarch64) and `sys` (cu/posix/nt) fields in the
CuMagic header.  A loader rejects an image whose arch or sys it cannot run.
Legacy images with zeroed fields are accepted as native/current-arch.

## Standard modules

`CuKernel-Standard-Modules` implements the 19 runtime services listed in
`docs/MODULE_SET.md`.  `cu.memory` owns the kernel heap on both architectures.  All nineteen release
services are live in Beta 1.1.0: log, memory, console, time, thread, device,
disk, filesystem, network, process, loader, setting, power, monitor, locker,
snapshot, bridge, module and test.  `cu.thread` and `cu.process` run real
kernel threads and user processes, `cu.disk`/`cu.fs` reach the block layer and
the FAT32/CuFS front end, `cu.net` drives the kernel UDP/ICMP stack, and
`cu.loader` executes CuEx/PoEx images through the process service.

## New platform modules

| Module | Form | Beta 1.1.0 state |
|--------|------|------------------|
| `CuInstaller` | CooperOS CuEx application | installs a checked module manifest, creates Administrator/User/Guest accounts, writes CooperOS to a CuFS disk |
| `CuFS` | kernel filesystem + host tool | v1 spec, formatter, checker, host reader/writer; kernel driver mounts CuFS as `/disk1..4`, and CooperOS boots from a CuFS data volume |
| `CuZipper` | `cuco` tool + CuEx front-end | zip/mxa/cupk/cucm/cuic pack, unpack, inspect |
| `CuPackage` (`cup`) | `cuco` tool + CuEx front-end | install/remove/list/info, dependency resolution |
| `CuDesktop` | planned 1.2 | — |
| `CuPicture` | planned 1.2 | PNG/JPEG decoder baseline |
| `CuIcon` | `cuic` tool | 32/64/128 icon archive |
| `CuWindow` | planned 1.2 | — |
| `CuGL` | planned 1.3 | OpenGL ES 2 subset |
| `CuWebsite` | planned 1.3 | HTTP/HTTPS/DNS/WebSocket |

## Accounts and settings

`/system/settings.cfg` is a line-oriented `KEY=VALUE` file:

```
AutoRun=True
LegacyBuiltins=False
Arch=x86_64
Sys=cu
Administrator=admin
Users=alice,bob
Guest=guest
```

`/system/users.tab` stores `name:role:password-hash` (SHA-256 with a random
salt, hex).  `Guest` is read-only and has no password.  The installer writes
both files.  The shell consults `AutoRun` before running `AutoRun.cush` in a
directory.

## Delivery gates

1. `python build.py --modules ../CuKernel-Standard-Modules --test` passes.
2. `python -m unittest discover -s tools/cuco/tests` passes.
3. `python tools/binarycast/selftest.py` passes.
4. `python tools/cufs/selftest.py` passes.
5. CooperOS `build.py --test` produces BIOS and UEFI ISOs and a CuFS disk.
6. Every commit message is hand-checked: no generated attribution lines.
