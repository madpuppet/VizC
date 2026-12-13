# Builds gpu_info.vc, which uses the Vulkan bindings (lib\vulkan.vc), into build\examples.
#   powershell -ExecutionPolicy Bypass -File examples\vulkan\build.ps1 [-DebugBuild] [-Force] [-Run]
# The Vulkan loader's library, vulkan-1.lib, comes from the Vulkan SDK (the installer sets VULKAN_SDK).
# It only compiles when something has changed since the last build (vizcomp's --dependancy); -Force always compiles.
[CmdletBinding()]
param([switch]$DebugBuild, [switch]$Force, [switch]$Run)

$ErrorActionPreference = "Stop"
$repo = Resolve-Path "$PSScriptRoot\..\.."
if (-not $env:VULKAN_SDK -or -not (Test-Path "$env:VULKAN_SDK\Lib\vulkan-1.lib")) { throw "vulkan-1.lib not found: install the Vulkan SDK, or set VULKAN_SDK to its folder" }

$out = "$repo\build\examples"
New-Item -ItemType Directory -Force $out | Out-Null
$flags = @("$PSScriptRoot\gpu_info.vc", "$repo\lib\vulkan_ext.c", "-lvulkan-1", "-L$env:VULKAN_SDK\Lib", "-o", "$out\gpu_info.exe")
if ($DebugBuild) { $flags += "--debug" }
if (-not $Force) { $flags += "--dependancy" }
if ($Run) { $flags += "--run" }
& "$repo\bin\x64\Debug\vizcomp.exe" @flags
$code = $LASTEXITCODE
if ($Run) { Write-Host "exit code $code" }
exit $code
