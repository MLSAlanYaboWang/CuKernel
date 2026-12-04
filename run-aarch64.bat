@echo off
setlocal EnableExtensions
title CuKernel AArch64

set "ROOT=%~dp0"
cd /d "%ROOT%"

set "IMAGE=%ROOT%binary\AArch64\CuKernel.img"
if not exist "%IMAGE%" (
    echo [aarch64] kernel image not found, running:
    echo   python build.py --arch aarch64
    python "%ROOT%build.py" --arch aarch64
    if errorlevel 1 (
        echo [aarch64] build failed
        exit /b 1
    )
)

set "DATA=%ROOT%build\data.img"
set "FORMAT=raw"
if not "%~1"=="" (
    set "DATA=%~f1"
    if /I "%~x1"==".vmdk" set "FORMAT=vmdk"
    if not exist "%DATA%" (
        echo [aarch64] data image not found: %DATA%
        exit /b 1
    )
) else if not exist "%DATA%" (
    echo [aarch64] creating blank data image: %DATA%
    if not exist "%ROOT%build" mkdir "%ROOT%build"
    powershell -NoProfile -ExecutionPolicy Bypass -Command "$f=[System.IO.File]::Open('%DATA%','Create','ReadWrite'); $f.SetLength(67108864); $f.Close()"
    if errorlevel 1 exit /b 1
)

set "QEMU=%QEMU_AARCH64%"
if not defined QEMU set "QEMU=%ROOT%DevTools\QEMU\qemu-aarch64\qemu-system-aarch64.exe"
if not exist "%QEMU%" if exist "C:\Program Files\qemu\qemu-system-aarch64.exe" set "QEMU=C:\Program Files\qemu\qemu-system-aarch64.exe"
if not exist "%QEMU%" (
    for /f "delims=" %%Q in ('where qemu-system-aarch64 2^>nul') do (
        set "QEMU=%%Q"
        goto :found_qemu
    )
)
:found_qemu
if not exist "%QEMU%" (
    echo [aarch64] qemu-system-aarch64 not found.
    echo   Set QEMU_AARCH64 to the executable, install QEMU, or keep the
    echo   bundled runtime under DevTools\QEMU\qemu-aarch64.
    exit /b 1
)

echo [aarch64] qemu   : %QEMU%
echo [aarch64] kernel : %IMAGE%
echo [aarch64] data   : %DATA% (%FORMAT%)
echo.

"%QEMU%" ^
    -machine virt,gic-version=2 ^
    -cpu cortex-a57 ^
    -accel tcg,thread=single ^
    -m 256M ^
    -kernel "%IMAGE%" ^
    -drive if=none,id=data0,file="%DATA%",format=%FORMAT% ^
    -device virtio-blk-device,drive=data0 ^
    -net none ^
    -serial stdio ^
    -monitor none ^
    -display none ^
    -no-reboot

set "STATUS=%errorlevel%"
echo.
if not "%STATUS%"=="0" echo [aarch64] QEMU exited with status %STATUS%
exit /b %STATUS%
