# CuSh v1 — shell script

CuSh is UTF-8 text.  The extension is `.cush`.  It is interpreted by CuShell
and by the host-side `cuco` tool.  The kernel limit is 64 KiB per script and
eight levels of `call` nesting.

## Line syntax

One statement per line.  Blank lines and lines whose first non-space
character is `#` are ignored.  `;` is not a separator.  Double quotes group a
token containing spaces; `\"` and `\\` are the only escapes.

## Variables

```
Set NAME VALUE          assign; VALUE may be quoted and may use $NAME
Unset NAME
Echo TEXT               expand variables and print
```

Command names and keywords are canonical with an uppercase first letter;
matching is case-insensitive for legacy scripts.

Expansion recognises `$NAME`, `${NAME}`, and `$$` (a literal `$`).  Unknown
variables expand to the empty string.  Built-ins:

| Name | Value |
|------|-------|
| `CWD` | current working directory |
| `ARCH` | `x86_64` or `aarch64` |
| `SYS` | `cu` (native), `posix`, or `nt` |
| `USER` | current account name |
| `OS_VERSION` | `2026Y12M` |

## Control

```
If Exist PATH COMMAND...
If Not Exist PATH COMMAND...
If Equal A B COMMAND...
If NotEqual A B COMMAND...
Call PATH [args]        run a nested .cush (depth <= 8)
Exit [CODE]             stop the script
```

`COMMAND` is the rest of the line after the condition.  A false condition
skips the line.  A missing `call` target is an error.

## Commands

Any other line is a command invocation: the first token is resolved by the
shell and the remainder is passed as the argument string.  Resolution is
described in `CUCM.md`.  Shell intrinsics (`Set`, `Unset`, `Echo`, `Cd`,
`If`, `Call`, `Exit`) are always available and are not listed in `Help`.
Canonical names start with an uppercase letter; matching is
case-insensitive.

## AutoRun

When `AutoRun=True` in `/system/settings.cfg`, entering a directory runs
`<directory>/AutoRun.cush` if it exists.  `/AutoRun.cush` runs at shell start.
A script that changes directory triggers the destination's AutoRun; the
interpreter keeps a depth-8 guard so AutoRun loops terminate.  Guest accounts
run AutoRun scripts read-only: any command that would modify storage fails.

## Exit status

`0` on success, the last command's status otherwise, or the argument of
`exit`.  A syntax error aborts the rest of the script with status `2`.
