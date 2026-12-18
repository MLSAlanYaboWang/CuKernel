@echo off
setlocal
set "HERE=%~dp0"
for %%I in ("%HERE%..\..\..") do set "ROOT=%%~fI"

if not defined CXX if exist "F:\LLVM\bin\clang++.exe" set "CXX=F:\LLVM\bin\clang++.exe"
if not defined CXX set "CXX=clang++"

if not exist "%HERE%build" mkdir "%HERE%build"

echo [tests\cuex] compiling main.cpp
"%CXX%" --target=x86_64-unknown-none-elf -std=c++20 -ffreestanding ^
    -fno-exceptions -fno-rtti -fno-pic -fno-pie -fno-stack-protector ^
    -fno-builtin -mcmodel=large -mgeneral-regs-only ^
    -mno-mmx -mno-sse -mno-sse2 -mno-avx -mno-avx2 -mno-80387 ^
    -O2 -Wall -Wextra -Wpedantic ^
    -c "%HERE%main.cpp" -o "%HERE%build\main.o"
if errorlevel 1 exit /b 1

echo [tests\cuex] linking main.cuex
call "%ROOT%\tools\linker\CuLinker.cmd" "%HERE%build\main.o" ^
    -o "%HERE%build\main.cuex" --entry _start --image-base 0x10000000000 ^
    --keep-tree "%HERE%build\tree"
if errorlevel 1 exit /b 1

echo [tests\cuex] wrote "%HERE%build\main.cuex"
