# CuCm v1 — command module

A CuCm is a multi-architecture command packaged in an MXA container.  The
file extension is `.cucm`; the command name is the file stem.  In Cooper
2026Y12M the canonical command name starts with an uppercase letter (for
example `Help.cucm`, `Cudesktop.cucm`); CuShell resolves names
case-insensitively and selects the member from the actual file stem.

## Layout

```
<name>.cucm                  MXA archive (canonical, uncompressed)
  description                UTF-8 text, one line, required
  x86_64/<name>.bin          CuEx or PoEx payload, required
  aarch64/<name>.bin         CuEx or PoEx payload, required
  resource/<path>            optional resources (CuIc icons, data)
  meta                       optional key=value text
```

`cudesktop.cukm` uses `resource/<name>.cuic` members for the desktop icon
set.  The kernel compositor enumerates those members and draws the raw
`CUIR` pixels; the CuCm payload remains a valid launcher stub.

All architectures are mandatory: a CuCm that cannot run on the current
machine is rejected rather than silently ignored.  The payload member may
contain either:

- an MXA-wrapped CuEx (`CUEX\0\0\0\0` at byte 0), or
- a PoEx container (`PoEx` at byte 0).

A CuDL/PoDL-only command is invalid: commands must have an entry point.

## Validation

1. The container opens with the MXA reference reader.
2. `description` is present, NUL-free, 1..4096 bytes.
3. `x86_64/<name>.bin` and `aarch64/<name>.bin` are present and non-empty.
4. Each payload is a CuEx or PoEx image with a valid entry point.
5. No member path escapes the root, contains `..`, or uses a backslash.

## Discovery and execution

The shell searches, in order:

1. `$CWD/<name>.cucm`
2. `/system/commands/<name>.cucm`
3. `/software/application/*/prog/<name>.cucm`

The matching arch member is copied out and passed to the CuEx/PoEx loader.
The command receives the argument string and inherits the shell's environment
variables.  Exit status is the user program's exit code.

`Help.cucm` is installed by CooperOS as `/system/commands/Help.cucm`; it lists
installed CuCm commands and their `description`.
