@echo off
setlocal
where py >nul 2>nul
if errorlevel 1 (
    python "%~dp0..\tools\build-tests.py" c --bits 64 %*
) else (
    py -3 "%~dp0..\tools\build-tests.py" c --bits 64 %*
)
exit /b %errorlevel%
