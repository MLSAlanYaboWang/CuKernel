# CuDv v1 — driver package (`.cudv`)

A CuDv is an MXA container that ships one driver image per architecture.  It
mirrors the CuCm shape, but the payloads are driver binaries rather than user
commands, and the package describes itself through `driver.tab`.

## Layout

```
<name>.cudv                  MXA, canonical, uncompressed
  description                one line, required
  driver.tab                 key=value text, required
  x86_64/<name>.drv          required, non-empty
  aarch64/<name>.drv         required, non-empty
  resource/<path>            optional
  meta                       optional key=value text
```

`driver.tab` keys:

| Key | Meaning |
|-----|---------|
| `name` | stable driver name (defaults to the file stem) |
| `version` | driver version, for example `0.1` |
| `kind` | optional type string, default `driver` |
| `load` | optional load entry symbol for a CuKM image |

A `.drv` payload is either a CuKM (`CUKM\0\0\0\0`) or a raw platform driver
image.  The kernel validates the container, records the descriptor, and
checks that the payload for the running architecture is present.  Activation
is a platform milestone: `cu.driver` v1 reports `CU_ERR_UNSUPPORTED` from
`load()` after the package is validated.

## Validation

1. The container opens with the MXA reader and every block verifies.
2. `description` is present, one line, 1..4096 bytes.
3. Exactly one `.drv` exists under each of `x86_64/` and `aarch64/`; the stems
   agree.
4. Every payload is non-empty.
5. Resource paths stay under `resource/` and contain no `..` or backslashes.

## Discovery

The kernel `driver` registry (`drivers` shell command) scans:

1. `/system/drivers`
2. `/disk1/system/drivers`
3. `/disk1/drivers`
4. `/disk1`
5. `/software/drivers`

`cu.driver` exposes the same records through its service table.  The
driver.cukm command module is optional and occupies slot 20.

Shell commands (case-insensitive, so `loadDriver` and `LoadDriver` both work):

```text
drivers                 list packages, including [loaded]
LoadDriver <name>       validate and mark a package loaded
UnloadDriver <name>     release a loaded package
```

## Host tool

```sh
python -m cuco cudv build demo.cudv --name demo \
  --description "Demo driver" \
  --x86 demo.x86.drv --arm demo.aarch64.drv \
  --driver version=0.1
python -m cuco cudv inspect demo.cudv
python -m cuco pack demo-dir/ -o demo.cudv   # infers .cudv
```
