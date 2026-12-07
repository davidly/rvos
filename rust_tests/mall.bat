@echo off
setlocal
if not "%~1"=="" (
    call "%~dp0m.bat" "%~1" "%~2"
    exit /b
)
for %%a in (e ttt fileops ato tap real tphi mysort tmm) do (
    for %%o in (0 1 2 3) do (
        call "%~dp0m.bat" %%a %%o
        if errorlevel 1 exit /b 1
    )
)
