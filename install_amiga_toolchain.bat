@echo off
rem Installs the m68k-amiga-elf tools and the Amiga's headers, what --target amiga needs, as tools\m68k-amiga-elf (needs git).
rem Add -Force to replace what's already there. tools\setup_toolchains.ps1 does the work.
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0tools\setup_toolchains.ps1" amiga %*
set result=%errorlevel%
rem Keep the window open when it was opened from Explorer.
echo %cmdcmdline% | find /i "%~nx0" >nul && pause
exit /b %result%
