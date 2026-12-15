@echo off
rem Installs llvm-mos, what --target c64 needs, as tools\llvm-mos.
rem Add -Force to replace what's already there. tools\setup_toolchains.ps1 does the work.
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0tools\setup_toolchains.ps1" c64 %*
set result=%errorlevel%
rem Keep the window open when it was opened from Explorer.
echo %cmdcmdline% | find /i "%~nx0" >nul && pause
exit /b %result%
