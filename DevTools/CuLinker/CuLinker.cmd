@echo off
setlocal
set "HERE=%~dp0"

where python >nul 2>nul
if not errorlevel 1 (
    python "%HERE%culinker.py" %*
    exit /b %errorlevel%
)

where py >nul 2>nul
if not errorlevel 1 (
    py -3 "%HERE%culinker.py" %*
    exit /b %errorlevel%
)

echo CuLinker: Python 3 was not found on PATH 1>&2
exit /b 9009
