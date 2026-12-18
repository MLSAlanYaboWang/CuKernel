@echo off
setlocal
set "HERE=%~dp0"
for %%I in ("%HERE%..\..") do set "ROOT=%%~fI"

if not defined CXX if exist "F:\LLVM\bin\clang++.exe" set "CXX=F:\LLVM\bin\clang++.exe"
if not defined CXX set "CXX=clang++"

if not exist "%HERE%build" mkdir "%HERE%build"

echo [tests\dynamic] compiling lib.cpp
"%CXX%" --target=x86_64-unknown-none-elf -std=c++20 -ffreestanding ^
    -fno-exceptions -fno-rtti -fPIC -fno-stack-protector -fno-builtin ^
    -mcmodel=large -mgeneral-regs-only ^
    -mno-mmx -mno-sse -mno-sse2 -mno-avx -mno-avx2 -mno-80387 ^
    -O2 -Wall -Wextra -Wpedantic ^
    -c "%HERE%lib.cpp" -o "%HERE%build\lib.o"
if errorlevel 1 exit /b 1

echo [tests\dynamic] linking libtest.cudl
call "%ROOT%\tools\linker\CuLinker.cmd" "%HERE%build\lib.o" ^
    -o "%HERE%build\libtest.cudl" --dynamic --soname libtest.cudl ^
    --keep-tree "%HERE%build\lib.tree"
if errorlevel 1 exit /b 1

echo [tests\dynamic] compiling main.cpp
"%CXX%" --target=x86_64-unknown-none-elf -std=c++20 -ffreestanding ^
    -fno-exceptions -fno-rtti -fno-pic -fno-pie -fno-stack-protector -fno-builtin ^
    -mcmodel=large -mgeneral-regs-only ^
    -mno-mmx -mno-sse -mno-sse2 -mno-avx -mno-avx2 -mno-80387 ^
    -O2 -Wall -Wextra -Wpedantic ^
    -c "%HERE%main.cpp" -o "%HERE%build\main.o"
if errorlevel 1 exit /b 1

echo [tests\dynamic] linking app.cuex
call "%ROOT%\tools\linker\CuLinker.cmd" "%HERE%build\main.o" ^
    -o "%HERE%build\app.cuex" --pie --needed libtest.cudl ^
    --keep-tree "%HERE%build\app.tree"
if errorlevel 1 exit /b 1

echo [tests\dynamic] wrote "%HERE%build\app.cuex" and libtest.cudl
