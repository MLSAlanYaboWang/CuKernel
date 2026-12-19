# CuKernel Beta 1.2.0 — desktop, dynamic images, and drivers

Status: implementation baseline, 2026-12-14.

Beta 1.2.0 builds on the CooperOS 1.1.0 MVP.  It completes the user-mode
dynamic linker, passes a real `argc`/`argv` vector to CuEx images, adds the
first CuFont face and the desktop icon widget, and introduces the CuDv
driver package and the optional `cu.driver` standard module.

## Highlights

### Arguments

CuEx images now start with the native process stack:

```
rsp / sp -> argc
            argv[0] .. argv[argc-1]
            NULL
            NULL            (empty envp)
            argument strings
```

AMD64 uses the System V layout, AArch64 the AAPCS64 layout; both stacks are
16-byte aligned at entry.  `Run`, `Spawn`, and CuCm dispatch pass the path as
`argv[0]` and one token per argument.  `CU_SYS_ARGS` remains for compatibility
and returns the flattened command line.

### PIE, relocations, imports, exports, dependencies, CuDL

The kernel reader (`cuformat`) now parses `reloc.tab`, `import.tab`,
`export.tab`, `depend.tab`, and the full symbol table, and exposes
`apply_relocations()`.

- PIE CuEx/CuDL images are based at 1 TiB; CuDL libraries take 64 MiB slots at
  1 TiB + 4 GiB.
- `RELATIVE64`, `ABS64`, `ABS32`, `PC32`, and `PLT32` are applied after every
  dependency is mapped.  Unresolved required symbols fail the load; weak
  symbols resolve to zero.
- `depend.tab` sonames are loaded from `/disk1/lib`, `/system/lib`, `/disk1`,
  and `/system`, recursively, with cycle detection and an eight-level limit.
- Imports resolve against every loaded image's export/symbol tables.
- CuDL members inside PoEx/PoDL packages are loaded as libraries instead of
  being rejected.
- `CuLinker --dynamic --soname NAME` writes CuDL images; `--pie --needed
  NAME` links a dynamic CuEx.  `binarycast` emits `ABS64` relocations for PE
  IAT slots so converted PE imports can bind.

`tests/dynamic/` contains the end-to-end fixture:

```sh
cmd /c tests\dynamic\build.cmd
python tools/images/fat32_put.py --format build/dyn.img \
  tests/dynamic/build/app.cuex tests/dynamic/build/libtest.cudl
# at the shell: Run /disk1/app.cuex alpha beta
```

The fixture prints `argc=3`, each `argv` entry, and `lib value=47`, proving
the stack, the dependency loader, and import binding in one run.

### CuFont, Courier.CuFt, and TrueType

`docs/formats/CUFO.md` defines CuFont v1 (`.cufo`), and
`docs/formats/CUFT.md` defines **CuFt**: a raw 8x16 binary ASCII font with
16 bytes per character for codes `0x00..0xFF` (4096 bytes, MSB = leftmost
pixel), the same layout as a classic `static font[256][16]`.
`tools/cufont/fonts/Courier.CuFt` is the first CuFt face, extracted from the
Windows bitmap face named "Courier" (not Courier New).  A corrected Courier
9x16 `.cufo` (both FNT bit planes merged) remains the interchange copy.

CuFont now loads all three encodings through `cufont::load()` /
`cufont::load_file()`:

- CuFont v1 (`CUF1` bitmap);
- CuFt (raw 4096-byte 8x16);
- TrueType (`.ttf`/`.ttc` with `glyf` outlines, cmap 4/12, simple and
  composite glyphs, rasterized on load for ASCII 32..126 at 6..16 px with
  per-glyph advances from `hmtx` and 2x2 supersampled nonzero fill).

The desktop loads `/disk1/system/fonts/Courier.CuFt` (or `desktop.ttf` /
other font paths, including the volume root) if present, falling back to the
embedded `Courier.CuFt`.  The shell console keeps its 10x16 face.

### Desktop

The shared compositor in `src/module/gui.cpp` renders the same desktop on
AMD64 and AArch64 (arch hooks live in `gui_platform.cpp`):

- `Gui` reads `cudesktop.cukm` (from `/system/commands` or `/disk1`),
  enumerates `resource/*.cuic` members (using raw `CUIR` RGBA), and sorts the
  icons System/Files/Network/Controls; without a pack it uses built-in tiles.
  Cooper 2026Y12M extends the window set with Devices, Threads, and
  Processes and turns Files into a navigable file manager.
- Top bar shows the desktop title, active theme, and resolution; the taskbar
  has a **Start** button with a popup menu (apps + Exit to CuShell), task
  buttons for each app, and a live uptime clock.
- Windows can be dragged by the title bar, raised, minimized, maximized /
  restored, and closed; the active window is highlighted.
- The System window shows real video/pointer/font/kernel data, Files lists
  the mounted `/disk1` volume and its root entries through `fs::list`,
  Network reports device/IP/link/frame counters, and Controls switches
  between three clickable themes (Midnight, Dawn, Forest).
- On AArch64 QEMU virt the desktop is view-only and serial `Esc` exits.

`tools/cudesktop/build.py` generates the desktop icon set (System, Files,
Network, Controls, Devices, Threads, Processes), packs one `.cuic` archive
per icon, compiles both launcher stubs, and writes
`dist/desktop/cudesktop.cukm`.  `build.py` runs it after the firmware images.

### CuDv and CuDriver

`docs/formats/CUDV.md` defines the dual-architecture driver package.  The
kernel `driver` registry scans `/system/drivers`, `/disk1/system/drivers`,
`/disk1/drivers`, `/disk1`, and `/software/drivers`, validates each package,
and records its name, version, description, preferred architecture, and
payload size.  The `drivers` shell command lists them.

`cu.driver` (optional, slot 20) mirrors the registry through a `cu.driver`
service vtable: `count`, `info`, `load`, and `unload`.  Shell commands are
`LoadDriver <name>` and `UnloadDriver <name>` (case-insensitive, so
`loadDriver` and `unloadDriver` work too).  Loading validates the package and
marks it `[loaded]`; platform-specific binding is deliberately deferred.
`LoadModule`, `UnloadModule`, `loadModule`, and `unloadModule` are the
existing CuKM lifecycle commands; command lookup is case-insensitive.

### CuInstaller

`CuInstaller` is a CuKM module (slot 21) that is **not** part of the boot
bundle.  It is built for both architectures and shipped as:

```text
dist/installer/CuInstaller.cukm          AMD64
dist/installer/CuInstaller-aarch64.cukm  AArch64
```

Load it by name from the shell:

```text
LoadModule CuInstaller
loadModule CuInstaller      (case-insensitive)
```

`LoadModule` resolves a bare name through `\modules` on every mounted
volume, starting with the current volume (for example
`/disk1/modules/CuInstaller.cukm`).  On AArch64 it also accepts the shipped
`<name>-aarch64.cukm` spelling before the plain name, so `LoadModule
CuInstaller` finds `CuInstaller-aarch64.cukm` without renaming.  It then
falls back to the legacy `/disk1/system/modules/<name>.cukm` and
`/disk1/<name>.cukm` locations.  A bare name that is not found reports
`module not found` instead of trying an extensionless path.
When `CuInstaller` starts it takes over the
console, lists the block devices, asks for a target data disk, formats it as
CuFS, recursively copies `/disk1` to the target, and writes
`system/install.log`.  The module returns to the shell after completion or
cancellation.

The module uses three Beta 1.2 kernel API extensions:

- `console_read_line(buffer, capacity)` — serial/keyboard line input
- `fs_format(device_index, format)` — 1 = FAT32, 2 = CuFS
- `fs_mount(device_index, format)` — mount with the known format

## AArch64 UEFI and framebuffer

AArch64 now has a UEFI boot path in addition to the direct `-kernel` path.
`BOOTAA64.EFI` is a PE/COFF EFI application linked with
`lld-link -machine:arm64`; it embeds the flat kernel, queries GOP, converts
the UEFI memory map to the same E820-shaped records, calls
`ExitBootServices`, installs a 4 KiB-granule identity table in `TTBR0`, and
enters `0x40100000` with `x0 = BootInfo`.

The kernel entry accepts either a device tree or a BootInfo pointer (detected
by the `CuK1` magic), so no kernel source is UEFI-specific.  `vmm::initialize`
maps the GOP framebuffer explicitly as device memory, and the AArch64 GUI
draws the same desktop/icons/Courier text as AMD64.  QEMU virt has no pointer
device, so the AArch64 desktop is view-only and serial `Esc` returns to the
shell.

Verified with the bundled `edk2-aarch64-code.fd` and `-device ramfb`:

```text
CuKernel AArch64 UEFI loader
  framebuffer: 0x4c7a0000 800x600 BGRX
  boot services released
  memory map entries: 15
  entering kernel at 0x40100000
CuKernel 1.2.0B (Copper)
...
[ok] modules: 21
```

A QEMU screendump confirmed the 800x600 desktop, CuIc icons, and Courier
9x16 text.  The test target is:

```sh
python build.py --arch aarch64 --modules ../CuKernel-Standard-Modules \
  --test-uefi-aarch64
```

## Delivery gates

1. `python build.py --modules ../CuKernel-Standard-Modules --test` passes.
2. `python build.py --test-uefi` passes.
3. `python build.py --arch aarch64 --test` passes with the 21-image bundle.
4. `python build.py --arch aarch64 --test-uefi-aarch64` passes and reports a
   GOP framebuffer.
5. `python -m unittest discover -s tools/cuco/tests` passes.
6. `python tools/binarycast/selftest.py` and `python tools/linker/selftest.py`
   pass.
7. `python tools/cufont/selftest.py` and
   `python tools/cufont/cufont.py verify tools/cufont/fonts/Courier.CuFt`
   pass, and `verify tools/cufont/fonts/courier.cufo` passes.
8. `tests/dynamic/build.cmd` produces `app.cuex` and `libtest.cudl`.
9. `python tests/dynamic/run_test.py` boots the PIE + CuDL fixture and checks
   `argc`/`argv`, dependency loading, import binding, and exit code 47.
10. `python tests/drivers/run_test.py` checks the CuDv scan plus
    `LoadDriver`/`UnloadDriver` and the case-insensitive module command errors.
11. `LoadModule CuInstaller` formats a target CuFS disk, copies `/disk1`,
    and reports `Install complete`.
