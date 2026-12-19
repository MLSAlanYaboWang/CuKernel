# CuDesktop package builder

`build.py` creates `dist/desktop/cudesktop.cukm`:

- seven deterministic `resource/<name>.cuic` archives (System, Files,
  Network, Controls, Devices, Threads, Processes), each with 32/64/128 PNG
  and raw `CUIR` RGBA members;
- an x86_64 CuEx launcher linked by `CuLinker`;
- an aarch64 CuEx launcher linked by `ld.lld` and converted by `binarycast`;
- the CuCm container, packed by `cuco.cucm.build_cucm`.

The kernel GUI is the compositor.  `CuShell` recognizes `cudesktop` and enters
the kernel desktop; the launcher payload is a valid stub for both
architectures.

```sh
python tools/cudesktop/build.py
python tools/images/fat32_put.py --format build/data.img \
  dist/desktop/cudesktop.cukm
# at the shell: Gui
```

The normal `python build.py` runs this builder after the ISO images.
