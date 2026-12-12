# CuKernel source style

These rules apply to every source file in the tree. They are enforced by
review, not by a formatter; match the surrounding code and keep diffs small.

## Headers (`.hpp`)

Declarations omit parameter names. Types, qualifiers, default arguments, and
array extents stay.

```cpp
ReturnObject foo(Object1, Object2, ...);
bool lookup(const char*, Entry&, Location* = nullptr);
isize read(void*, usize);
```

The same rule applies to function-pointer types:

```cpp
using ListCallback = bool (*)(const Entry&, void*);
```

Struct and class **fields** keep their names; only function parameters are
anonymous.

## Implementations (`.cpp`)

Definitions always name every parameter. Opening braces go on their own
line, and the body is indented four spaces.

```cpp
ReturnObject foo(Object1 xxx1, Object2 xxx2, ...)
{
    ...
}
```

Keep the declaration in the header and the definition in the `.cpp` in the
same order, so a signature change is a two-line diff.

## Assembly (`.asm`)

Indentation follows the label hierarchy, like Python blocks:

```asm
main:
    cmp rax, -1
    je .e
    jne .ne
    .e:
        mov rax, 1
        ret
    .ne:
        xor rax, rax
        ret
```

- Top-level labels start at column 0; their instructions are indented four
  spaces.
- Local labels (`.name`) are indented four spaces under their parent label;
  their instructions are indented eight spaces.
- Directives (`BITS`, `ORG`, `section`, `global`, `extern`, `align`, `times`,
  `%macro`, `%endmacro`) and macro invocations stay at column 0.
- Comments inside a block indent with the block; file-level comments and
  section banners stay at column 0.
- Do not rely on indentation for scope. NASM local-label scope is still
  determined by the nearest preceding non-local label.

## Names

- Types, namespaces, and enumerators: `PascalCase` / `SCREAMING_SNAKE_CASE`
  for constants.
- Functions and variables: `snake_case`.
- Private members: `m_` prefix.
- File names: `snake_case.hpp`, `snake_case.cpp`, `snake_case.asm`.

## General

- Four-space indentation, no tabs.
- Braces on their own line for functions and control flow.
- Keep lines under 80 columns where practical; the existing tree rarely
  exceeds 79.
- Shared modules include the architecture-selected API as `"name.hpp"`; the
  build adds `include/AMD64` or `include/AArch64` to the include path. Code that is
  already AMD64-only keeps the historical `"AMD64/name.hpp"` form.
- No host headers, no C++ runtime, no exceptions, no RTTI in kernel code.
