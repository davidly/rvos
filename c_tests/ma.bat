@echo off
setlocal
if "%~1"=="" goto usage
if not "%~2"=="" goto usage

if not defined RVOS_TOOLCHAIN set "RVOS_TOOLCHAIN=%~dp0..\toolchains\riscv64-buildroot-linux-gnu-windows-x64"
set "toolchain=%RVOS_TOOLCHAIN%\bin\riscv64-buildroot-linux-gnu"

"%toolchain%-g++.exe" "%~1.s" -o "%~1" -mcmodel=medany -mabi=lp64d -march=rv64gc -latomic -static
if errorlevel 1 exit /b %errorlevel%

rem Assembly listings (.txt) are off by default; set BUILD_LISTINGS=1 to write them.
if not "%BUILD_LISTINGS%"=="1" exit /b 0
"%toolchain%-objdump.exe" -d "%~1" > "%~1.txt"
exit /b %errorlevel%

:usage
echo Usage: %~nx0 source-basename >&2
exit /b 2
