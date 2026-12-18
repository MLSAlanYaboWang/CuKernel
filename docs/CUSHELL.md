# CuShell behavior (Cooper 2026Y12M)

CuShell is the ring-0 interactive shell and terminal scheduler.  This
document is normative for command naming, the ten-shell dispatch rule, meta
commands, and CuSh script execution.

## Command naming

- Every canonical command name starts with an uppercase ASCII letter.
- Lookup remains case-insensitive (`Help` and `help` resolve to the same
  entry) so existing scripts keep working; help output, external command
  listings and diagnostics use the canonical spelling.
- Aliases are canonical first-letter-uppercase spellings too
  (`Info`, `Mem`, `Vm`, `DiskTest`, `Format`, `Mkdir`, `MkFile`, `Cp`, `Cat`,
  `Ps`, `LoadDriver`, ...).
- CuSh keywords are canonical `Set`, `Unset`, `Echo`, `If`, `Call`, `Exit`,
  `Cd`, `Run`, `Not`, `Exist`, `Equal`, `NotEqual` (matching is
  case-insensitive).
- Subcommands follow the same rule: `Cup Install|List|Info|Remove`,
  `IP Set`.  External `.cuex` / `.poex` / `.cucm` commands are listed with an
  uppercase first letter and resolved case-insensitively.
- Built-in command table names and aliases are defined in
  `src/module/shell.cpp` (`COMMANDS`).

The built-in commands are:

```
Help                    CuSh                    CuPackage / Cup
AutoStartup             SystemInfo / Info       ListModules / Modules
MemoryInfo / Mem        VirtualMemory / Vm      HeapInfo / Heap
Uptime / Ticks          DiskInfo / Disks        Drivers
Sector                  DiskTest                FormatDisk / Format
FormatCuFS              ListDirectories         ListFiles
FileSystemTree          CreateDirectory / Mkdir DestroyDirectory / Rmdir
ChangeWorkDirectory / Cd LockWorkDirectory      UnlockWorkDirectory
CreateFile / MkFile     DestroyFile / RmFile    CopyFile / Cp
CutFile                 PasteFile               RenameFile / Mv
CopyDirectory / CpDir   CutDirectory            PasteDirectory
RenameDirectory / MvDir LoadFile                StoreFile / Write
AppendFile / Append     HexAppend / Hexa        ShowFile / Cat
Run                     RunImage / RunImg       Spawn
ProcessWait / PWait     ProcessList / Ps        ModuleTests / ModTest
LoadModule / LoadMod    UnloadModule / UnloadMod LoadDriver
UnloadDriver            AllocateMemory / Malloc FreeMemory / Free
WriteMemory             ReadMemory              DumpMemory
CreateTask              DestroyTask             StopTask
ContinueTask            ListTasks               CreateConnect
DestroyConnect          ListConnects            SendConnect
RecvConnect             Ping                    PingIPv6
IP                      Shutdown                Reboot
Halt                    ReloadKernel            Echo
```

`LegacyBuiltins=False` keeps only the language intrinsics `Help`, `CuSh`,
`AutoStartup`, `ChangeWorkDirectory` / `Cd`, and `Echo`; other built-ins are
then resolved as installed CuCm/CuPk commands.

## Shells and dispatch

CuShell owns exactly **10 shells** (indices 0..9), each with its own worker
thread, working directory, clipboard, history view and fixed-capacity job
queue (`JOB_CAPACITY = 8`, ring, maximum 7 queued jobs).  `depth` is the
number of queued jobs in a shell (`queue_size`).

Untargeted command lines are dispatched by the minimum-depth rule:

```cpp
shells[min(array<int, 10>{
    shells[0].depth, shells[1].depth, ...,
    shells[9].depth
})].push(commands);  // push does not expand; 9 -> 0
```

Concretely:

1. Compute `minimum = min(depth[0..9])`.
2. Scan candidates in round-robin order starting at the round-robin cursor
   (`0..9`, wrapping `9 -> 0`), and select the first shell whose `depth ==
   minimum`.
3. Push the command to that shell's queue and advance the cursor to
   `(selected + 1) % 10` (`9 -> 0`).
4. `push` never grows or reallocates the queue and never creates a shell.  If
   the selected queue is full (`depth == 7`), the shell reports
   `terminal <n> queue is full` and drops the input; no extra shell is
   spawned.
5. If a shell is running a job, that job has been dequeued and is no longer
   counted in `depth`; the worker completes it before the next queued job.

Explicit targeting bypasses the rule:

- A leading `#N` (0..9) sends the rest of the line to shell `N` and makes
  `N` the focused shell; out-of-range selectors report
  `invalid terminal selector (use #0-#9)`.
- `AutoStartup` is queued on shell 0 at boot.
- The status line shows `t<focus> q<depth>`; `Terminals` / `Ps` lists
  `id cwd queue run ok fail thread` for all ten shells; `Focus <0-9>`
  changes the focused shell and `History` shows the input history.

## Meta commands

Meta commands execute synchronously on the input shell and are not pushed to
a worker queue:

- `Wait` / `Sync` — drain all ten shell queues (30 s timeout) and print
  `[idle]`.
- `Clear` — clear the log view.
- `Terminals` / `Ps` — list the ten shells.
- `Focus <0-9>` — set the focused shell and work-directory display.
- `History` — print the last 16 input lines.
- `Gui` — enter the kernel desktop (`cudesktop.cukm` icon pack if present);
  `Esc` or the Start menu's Exit returns to CuShell.

## Command resolution

For a non-meta line, the worker resolves the first token in this order:

1. `COMMANDS` built-ins (when `LegacyBuiltins=True`, or for the intrinsic
   set above).
2. External CuCm: `<cwd>/<name>.cucm`, `/system/commands/<name>.cucm`
   (`/disk1` is volume 0), then
   `/disk1/software/application/*/prog/<name>.{cuex,poex,cucm}`.
   Matching is case-insensitive; the CuCm member is selected from the actual
   file stem (`x86_64/<stem>.bin` or `aarch64/<stem>.bin`).
3. A direct path command containing `/` or ending in `.cuex` / `.poex`.
4. Otherwise report `unknown command: <name>` (or `not installed` for a
   built-in alias with a known CuPk name).

CuSh scripts (`CuSh <path.cush>`) first process the intrinsics above and
then dispatch every other statement through the same resolver.  `If`
conditions are `If Exist`, `If Not Exist`, `If Equal`, `If NotEqual`, and
`Call` nests at most eight scripts deep.  Errors
raise the shell severity (`Info`, `Warning`, `Error`, `Crash`); `Wait`
returns the queue to idle and prints `[idle]`.

## Startup and exit

`AutoStartup` runs after `AutoRun=True` in `/system/settings.cfg`: it runs
`/disk1/AutoRun.cush` when present, otherwise any `AutoRun.cush` in the
current directory.  Keyboard/serial input reads lines with backspace and
Ctrl+L clearing; `Esc` exits the desktop only, not CuShell.
