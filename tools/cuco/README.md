# cuco — CuKernel Beta 1.1.0 host toolkit

`cuco` is the dependency-free Python 3 package behind CuCm command modules,
CuSh scripts, CuPk software packages, CuIc icon archives, CuZipper, and the
`cup` package manager.  It uses the in-repository MXA reference reader/writer
at `tools/mxa` (never an installed distribution), writes raw MXA containers
with 64 KiB blocks, and is deterministic: identical inputs produce identical
archives.

Requirements: **Python 3.10+** and the repository's `tools/mxa` directory.
There are no third-party dependencies.

## Importing

The package lives at `tools/cuco`.  From the repository's `tools` directory:

```console
$ cd tools
$ python -m cuco --help
```

or run it as a directory:

```console
$ python tools/cuco --help
```

From Python, add `tools` to `sys.path`:

```python
import sys
sys.path.insert(0, "tools")
from cuco import build_cucm, parse_cucm
```

`cuco` locates `tools/mxa` relative to its own `__file__`, so it also works
when tests or a sibling repository import it by path.

## Public API

The complete stable surface is re-exported from `cuco`:

```python
from cuco import (
    CucoError,
    build_cucm, parse_cucm,
    build_cupk, parse_cupk, version_satisfies,
    resolve_dependencies, install_package, remove_package, scan_installed,
    build_cuic, parse_cuic, validate_png,
    run_script, check_script,
    zip_path, unzip_path, pack_directory, unpack_archive,
)
```

All validation failures raise `CucoError` with a message naming the offending
field or member.  Nothing is silently repaired.

### CuCm — `cucm.py`

```python
build_cucm(name: str, description: str,
           payloads: dict[str, bytes], meta: dict | None = None) -> bytes
```

`payloads` must contain exactly `x86_64` and `aarch64`.  Each payload may be:

* an MXA-wrapped CuEx whose `root/magic` starts with `CUEX\0\0\0\0`,
* a raw 256-byte CuEx header, or
* a PoEx container starting with `PoEx`.

Both architectures are mandatory, the description must be one NUL-free line
of 1..4096 UTF-8 bytes, and every payload must declare an entry point.

```python
parsed = parse_cucm(blob_or_path)
parsed["name"]          # command name (payload file stem)
parsed["description"]   # validated text
parsed["members"]       # {"x86_64": bytes, "aarch64": bytes}
parsed["meta"]          # dict or None
parsed["select"]("x86_64")  # raises CucoError for an unknown architecture
parsed.select("x86_64")     # equivalent convenience method
```

### CuSh — `cush.py`

```python
run_script(text: str, env: dict, dispatch, path="<string>") -> int
```

`env` is mutated by `set`, `unset`, and `cd`.  Missing built-ins are filled
with `CWD`, `ARCH`, `SYS`, `USER`, and `OS_VERSION` (`2026Y12M`).
`dispatch(command, argument, env)` is called for every non-intrinsic command
and must return an integer status.

Implemented syntax:

* `set NAME VALUE`, `unset NAME`, `echo TEXT`, `cd DIR`
* `$NAME`, `${NAME}`, `$$`, and the `\"` / `\\` escapes
* `if exist PATH CMD`, `if not exist PATH CMD`
* `if equal A B CMD`, `if notequal A B CMD`
* `call PATH [args]` with depth 8 and `ARGS` exposed to the child
* `exit [CODE]`

The 64 KiB script limit is enforced.  Syntax errors print
`path:line: message` to stderr and return status `2`.  `check_script(text,
path)` returns a list of syntax diagnostics without executing anything.

### CuPk — `cupk.py`

```python
build_cupk(belonging, arch, version, rely, prog, auto, icon,
           description="", meta=None) -> bytes
```

* `arch` is `x86_64`, `aarch64`, or `all`.
* `version` is exactly `MAJOR.MINOR.PATCH`.
* `rely` is a string or list of dependency lines; the default relation is
  `>=` (`name`, `name >= 1.2.0`, `name = 1.2.0`, `name > 1.0`, ...).
* `prog` must contain at least one file with an extension from
  `.cuex .cudl .cusl .poex .podl .posl .cudv .cuss .cucm`.
* `auto` keys must end with `.cush`.
* `icon` accepts `{32, 64, 128}` (int or digit-string keys).

```python
parsed = parse_cupk(blob_or_path)
parsed["name"]          # the belonging; also the install identity
parsed["belonging"], parsed["arch"], parsed["version"], parsed["rely"]
parsed["dependencies"]  # [{"name", "relation", "version"|None}, ...]
parsed["prog"], parsed["auto"], parsed["icon"]   # icon keys are ints
parsed["meta"], parsed["members"]                # members: path -> bytes
```

```python
version_satisfies("1.2.3", ">=", "1.2.0") -> bool
```

Versions accept one to three numeric components and are compared as
`x.y.z` (`1.2` == `1.2.0`).  Package `version` fields still require all three.

```python
resolve_dependencies(package, installed: dict, lookup) -> list[dict]
```

* `installed` maps package names to version strings or parsed packages.
* `lookup(name)` returns an MXA blob or path, or `None`.
* Already installed versions that satisfy the relation are skipped, so they
  are never reinstalled.
* Resolution is depth-first with cycle detection and a 16-level limit; the
  returned list is dependency-first and excludes the root package.

```python
install_package(package_blob, target_root, installed=None,
                lookup=None, force=False, *, name=None) -> dict
```

Install tree (the documented layout):

```text
<target_root>/software/application/<belonging>/
  prog/<file>          executables and libraries
  auto/<file>.cush     AutoRun scripts
  icon/32  icon/64  icon/128
  version  belonging  rely  arch
  installed.cupk       canonical full package copy
```

Dependencies are installed first.  An already installed package whose version
is greater than or equal to the requested version is left alone unless
`force=True`.  `installed.cupk` is a full canonical CuPk (the specification
permits writing an index without payloads; a full package keeps `cup info`
and reinstallation simple).

```python
remove_package(name, target_root, force=False) -> bool
```

Returns `False` when the package is absent, refuses to remove a package that
another installed package depends on unless `force=True`, and removes only
the application tree.  `scan_installed(target_root)` returns the registry
built from the installed directories.

### CuIc — `cuic.py`

```python
build_cuic(pngs, rgba=None) -> bytes
parse_cuic(blob_or_path) -> dict[int, bytes]
parse_cuic_rgba(blob_or_path) -> dict[int, bytes]
pack_rgba(size, pixels) -> bytes
```

All three icons (`32`, `64`, `128`) are required.  PNG validation checks the
signature, every chunk CRC, IHDR dimensions, 8-bit depth, RGB/RGBA colour
type, and non-interlaced/Adam7 mode.  An optional raw `CUIR` RGBA member per
size is validated and returned by `parse_cuic_rgba`; the kernel desktop reads
those members because it has no PNG decoder.

### CuDv — `cudv.py`

```python
build_cudv(name, description, payloads, driver=None,
           resources=None, meta=None) -> bytes
parse_cudv(blob_or_path) -> dict
```

`payloads` maps `x86_64` and `aarch64` to non-empty driver images.  Layout:
`description`, `driver.tab`, `<arch>/<name>.drv`, optional `resource/*` and
`meta`.

### CuZipper — `zipper.py`

```python
zip_path(src, dst)              # deterministic .zip (file or directory)
unzip_path(src, dst)            # traversal/symlink-safe extraction
pack_directory(dir, dst, format=None)  # zip, mxa, cucm, cupk, cuic, cudv
unpack_archive(src, dir)        # auto-detects zip vs MXA by magic
```

`pack_directory` understands the on-disk layouts of each format:

* `.mxa` — every regular file in the tree
* `.cucm` — `description`, `x86_64/<name>.bin`, `aarch64/<name>.bin`,
  optional `resource/`, `meta`
* `.cupk` — `belonging`, `arch`, `version`, `rely`, optional `description`,
  `prog/`, `auto/`, `icon/`, `meta`
* `.cuic` — `32x32.png`, `64x64.png`, `128x128.png`, optional raw `.rgba`
* `.cudv` — `description`, `driver.tab`, `<arch>/<name>.drv`, optional
  `resource/`, `meta`

Auto-detection checks the ZIP and MXA magics first, then the file suffix.

## CLI

Run from `tools/` (`python -m cuco`) or as `python tools/cuco`.

```console
cuco cucm build OUT --name NAME --description TEXT \
     --x86_64 FILE --aarch64 FILE [--meta FILE]
cuco cucm inspect FILE [--json]
cuco cucm extract FILE DIR [--arch x86_64|aarch64]

cuco cush check FILE
cuco cush run FILE [--dry-run] [--set NAME=VALUE]

cuco cupk build OUT --belonging NAME --arch ARCH --version V \
     --rely TEXT --prog NAME=FILE [--auto NAME=FILE] \
     [--icon 32=FILE] [--description TEXT] [--meta FILE]
cuco cupk inspect FILE [--json]
cuco cupk verify FILE

cuco cuic build OUT --32 FILE --64 FILE --128 FILE
cuco cuic inspect FILE [--json]

cuco zip SRC DST
cuco unzip SRC DIR
cuco pack DIR DST [--format zip|mxa|cucm|cupk|cuic]
cuco unpack SRC DIR

cuco cup install FILE --root ROOT [--repo DIR] [--force]
cuco cup remove NAME --root ROOT [--force]
cuco cup list --root ROOT
cuco cup info NAME --root ROOT [--json]
cuco help [TOPIC]
```

`cup` always requires an explicit host target root.  `--repo` may be repeated;
it is searched for `<dependency>.cupk` (then `<dependency>.mxa`) while
resolving dependencies.

`cuco cush run` uses a host stub dispatcher: it prints
`[run] command argument` (or `[dry-run] ...`) and returns status 0 for guest
commands.  Use `run_script` from Python to supply a real dispatcher.

## Reproducibility

Every MXA container uses `compression="none"`, 64 KiB blocks, forward-slash
member paths, and a creation time taken from `SOURCE_DATE_EPOCH` when set,
otherwise the fixed epoch `1980-01-01T00:00:00Z`.  Zip output uses fixed
1980-01-01 timestamps and sorted entries.

## Tests

```console
$ python -m unittest discover -s tools/cuco/tests -v
$ python tools/cuco/selftest.py
```

The suite covers round-trips, rejection cases (missing architecture, bad
versions, missing dependencies, bad PNG dimensions/CRC, script syntax),
dependency ordering and no-reinstall behaviour, the install/remove tree,
and zip/MXA round-trips.

## Specification ambiguities resolved

1. **CuCm payload magic.** `CUCM.md` says an MXA-wrapped CuEx has
   `CUEX\0\0\0\0` at byte 0.  A raw MXA container begins with `MXA...`, so
   `cuco` accepts an MXA container whose `root/magic` starts with `CUEX`, a
   bare CuEx header starting with `CUEX`, and a PoEx container.  This covers
   both readings and the PoEx writer in `tools/popack`.
2. **CuPk package identity.** The format has no `name` member.  `cuco` uses
   `belonging` as the package name, install directory, dependency key, and
   registry key.  `parse_cupk()["name"]` is therefore the belonging.
3. **Dependency versions such as `1.0`.** `CUPK.md` shows `name > 1.0` while
   also requiring semantic versions.  Dependency requirements accept one to
   three numeric components and are normalised to `x.y.z`; package
   `version` fields require exactly three components.  Leading zeros are
   rejected.
4. **AutoRun registration.** `auto/*.cush` members are installed under
   `<app>/auto/`.  `cuco` does not rewrite `/system/settings.cfg` or create
   extra `AutoRun.cush` copies because the documented settings format has no
   script registry.
5. **`installed.cupk`.** The specification allows an index without payloads;
   `cuco` writes a full canonical CuPk instead so the installed copy remains
   self-describing and parseable by `parse_cupk`.
6. **CuSh argument strings and `call` paths.** Quoted tokens are unquoted,
   expanded, and re-quoted when passed to `dispatch`, preserving spaces.
   A relative `call` target is resolved against the calling script's
   directory; a top-level `<string>` script resolves against `CWD`.
