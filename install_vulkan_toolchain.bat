@echo off
setlocal
rem Installs LunarG's Vulkan SDK, which Vulkan programs need to build: vulkan-1.lib to link with (-lvulkan-1
rem -L%VULKAN_SDK%\Lib), glslc.exe to compile shaders, and the validation layer that --debug builds use.
rem It goes in C:\VulkanSDK and sets VULKAN_SDK. Windows asks to let the installer make changes.
rem Running Vulkan programs needs only a graphics driver with Vulkan, which has vulkan-1.dll.

set "sdk=%VULKAN_SDK%"
if not defined sdk for /f "tokens=2,*" %%a in ('reg query "HKLM\SYSTEM\CurrentControlSet\Control\Session Manager\Environment" /v VULKAN_SDK 2^>nul ^| find "VULKAN_SDK"') do set "sdk=%%b"
if defined sdk if exist "%sdk%\Lib\vulkan-1.lib" (
    echo The Vulkan SDK is already installed, in %sdk%
    set result=0
    goto done
)

where winget >nul 2>nul
if not errorlevel 1 (
    winget install --id KhronosGroup.VulkanSDK --exact --accept-package-agreements --accept-source-agreements
    if errorlevel 1 goto failed
    goto installed
)

rem No winget: LunarG's own installer, without its questions.
set "exe=%TEMP%\vulkan-sdk.exe"
echo Downloading the Vulkan SDK...
curl.exe -fL -o "%exe%" https://sdk.lunarg.com/sdk/download/latest/windows/vulkan-sdk.exe
if errorlevel 1 goto failed
"%exe%" --accept-licenses --default-answer --confirm-command install
if errorlevel 1 goto failed
del "%exe%"

:installed
echo.
echo Installed the Vulkan SDK. Open a new terminal (or restart Visual Studio or VS Code) so that VULKAN_SDK is set.
set result=0
goto done

:failed
echo.
echo The Vulkan SDK didn't install. It can be downloaded from https://vulkan.lunarg.com/sdk/home
set result=1

:done
rem Keep the window open when it was opened from Explorer.
echo %cmdcmdline% | find /i "%~nx0" >nul && pause
exit /b %result%
