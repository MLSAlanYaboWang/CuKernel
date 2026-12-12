# CuPk v1 — software package

A CuPk is an MXA container with the extension `.cupk`.  It installs under
`\software\application\<belonging>\`.

## Layout

```
<name>.cupk
  belonging            text, required: application/package group
  arch                 text, required: x86_64 | aarch64 | all
  version              text, required: semantic version MAJOR.MINOR.PATCH
  rely                 text, required (may be empty): dependencies
  description          text, optional
  prog/<file>          executables and libraries
  auto/<file>.cush     AutoRun scripts (installed under <app>/auto/)
  icon/32              optional PNG 32x32
  icon/64              optional PNG 64x64
  icon/128             optional PNG 128x128
  meta                 optional key=value text
```

`prog/` accepts `.cuex` `.cudl` `.cusl` `.poex` `.podl` `.posl` `.cudv`
`.cuss` `.cucm`.  A package must contain at least one `prog/` member.

`rely` has one dependency per line:

```
name
name >= 1.2.0
name = 1.2.0
name > 1.0
name <= 2.0
```

The default relation is `>=`.  Versions are `MAJOR.MINOR.PATCH` with numeric
components.  A dependency is satisfied if an installed package with the same
name satisfies the relation; a newer compatible version is not reinstalled.
Resolution is depth-first with a 16-level limit and cycle rejection.

## Install

```
cup install <file.cupk>
cup install_binary <file> -belonging="<app>" [-version=V] [-rely=...]
cup remove <name>
cup list
cup info <name>
```

Install order: validate; resolve `rely`; install dependencies; create
`<app>/{prog,auto,icon}`; copy members preserving paths; write `version`,
`belonging`, `rely`, `arch`, and `installed.cupk` (the package's MXA index
without payloads may be used instead); register `auto/*.cush` for AutoRun.

Removal deletes the application tree only when no installed package depends
on it, unless `--force` is given.  `cup` never modifies files outside
`\software\application`, `/system/commands`, and `/system/settings.cfg`.
