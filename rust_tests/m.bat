@echo off
setlocal
pushd "%~dp0" || exit /b 1
if "%~1"=="" (
    echo Usage: m.bat source-basename [0^|1^|2^|3] 1>&2
    exit /b 2
)
set "opt=%~2"
if not defined opt set "opt=2"
if not "%opt%"=="0" if not "%opt%"=="1" if not "%opt%"=="2" if not "%opt%"=="3" (
    echo Invalid optimization level: %opt% 1>&2
    exit /b 2
)
if not defined RUSTC (
    set "RUSTC=rustc"
    if exist "%USERPROFILE%\.cargo\bin\rustc.exe" set "RUSTC=%USERPROFILE%\.cargo\bin\rustc.exe"
)
set "toolchain=%~dp0..\toolchains\riscv64-buildroot-linux-gnu-windows-x64"
if defined RVOS_TOOLCHAIN set "toolchain=%RVOS_TOOLCHAIN%"
set "linker=%toolchain%\bin\riscv64-buildroot-linux-gnu-gcc.exe"
if not exist "%linker%" (
    echo Missing guest linker: "%linker%" 1>&2
    exit /b 1
)
if not exist "bin%opt%" mkdir "bin%opt%" || exit /b 1
"%RUSTC%" --edition 2021 -A linker_messages --target riscv64gc-unknown-linux-gnu --emit=asm,link --out-dir "bin%opt%" -C "linker=%linker%" -C target-feature=+crt-static -C relocation-model=static -C link-arg=-no-pie -C overflow-checks=off -C "opt-level=%opt%" "%~1.rs"
set "rc=%errorlevel%"
popd
exit /b %rc%
