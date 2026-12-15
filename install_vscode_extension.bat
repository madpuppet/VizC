@echo off
setlocal
rem Installs VizC's VS Code extension (syntax highlighting for .vc files) in Visual Studio Code.
rem In the release, the .vsix is in the editors folder; in the repository, editors\vscode\install.ps1 packs it first.

set "vsix="
for %%f in ("%~dp0editors\vizc-*.vsix") do set "vsix=%%~ff"
if defined vsix goto install
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0editors\vscode\install.ps1"
set result=%errorlevel%
goto done

:install

set "code=code"
where code >nul 2>nul
if errorlevel 1 set "code=%LOCALAPPDATA%\Programs\Microsoft VS Code\bin\code.cmd"
if not "%code%"=="code" if not exist "%code%" (
    echo Visual Studio Code isn't installed, or its 'code' command isn't on PATH.
    echo In VS Code, open the Extensions view, then its ... menu, choose Install from VSIX... and pick
    echo %vsix%
    set result=1
    goto done
)
call "%code%" --install-extension "%vsix%" --force
set result=%errorlevel%
if %result%==0 echo If VS Code was open, run "Developer: Reload Window" in it.

:done
rem Keep the window open when it was opened from Explorer.
echo %cmdcmdline% | find /i "%~nx0" >nul && pause
exit /b %result%
