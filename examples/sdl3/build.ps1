# Builds an SDL3 example and puts SDL3.dll and SDL3_ttf.dll beside it.
#   powershell -ExecutionPolicy Bypass -File examples\sdl3\build.ps1 [-Name bouncing_quad] [-Run]
# SDL3.lib, SDL3.dll, SDL3_ttf.lib and SDL3_ttf.dll are looked for in third_party\SDL3\lib\x64 (not in git); set SDL3_DIR to use
# another folder holding them.
param([string]$Name = "bouncing_quad", [switch]$Run)

$ErrorActionPreference = "Stop"
$repo = Resolve-Path "$PSScriptRoot\..\.."
$sdl = if ($env:SDL3_DIR) { $env:SDL3_DIR } else { "$repo\third_party\SDL3\lib\x64" }
if (-not (Test-Path "$sdl\SDL3.lib")) { throw "SDL3.lib not found in $sdl; set SDL3_DIR to the folder holding SDL3.lib, SDL3.dll, SDL3_ttf.lib and SDL3_ttf.dll" }

$out = "$repo\build\examples"
New-Item -ItemType Directory -Force $out | Out-Null
& "$repo\bin\x64\Debug\vizcomp.exe" "$PSScriptRoot\$Name.vc" -lSDL3 -lSDL3_ttf "-L$sdl" -o "$out\$Name.exe"
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
Copy-Item "$sdl\SDL3.dll", "$sdl\SDL3_ttf.dll" $out -Force

if ($Run) {
    & "$out\$Name.exe"
    Write-Host "exit code $LASTEXITCODE"
    exit $LASTEXITCODE
}
