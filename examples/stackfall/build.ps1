# Builds Stackfall (stackfall.vc, a falling-block game in VIZC + SDL3) into build\examples\stackfall.exe, with --heatmap
# and --profile, and puts SDL3.dll and SDL3_ttf.dll beside it.
#   powershell -ExecutionPolicy Bypass -File examples\stackfall\build.ps1 [-Inspect] [-Force] [-Run]
# -Inspect adds --inspect, so the live inspector (examples\inspector\build.ps1 -Run, in another console) can attach and
# show the game's state, heat map and profile while it plays. The command works from cmd and PowerShell alike.
# SDL3 and SDL3_ttf are found as for examples\sdl3: third_party\SDL3\lib\x64, or the folder in SDL3_DIR.
# It only compiles when something has changed since the last build (vizcomp's --dependancy); -Force always compiles.
[CmdletBinding(PositionalBinding = $false)]
param([switch]$Inspect, [switch]$Force, [switch]$Run, [Parameter(ValueFromRemainingArguments = $true)][string[]]$ProgramArgs)

$ErrorActionPreference = "Stop"
$repo = Resolve-Path "$PSScriptRoot\..\.."
$sdl = if ($env:SDL3_DIR) { $env:SDL3_DIR } else { "$repo\third_party\SDL3\lib\x64" }
if (-not (Test-Path "$sdl\SDL3.lib")) { throw "SDL3.lib not found in $sdl; set SDL3_DIR to the folder holding SDL3.lib, SDL3.dll, SDL3_ttf.lib and SDL3_ttf.dll" }

$out = "$repo\build\examples"
New-Item -ItemType Directory -Force $out | Out-Null
# The DLLs beside the exe (first, so --run finds them). Only when they changed: a running example or inspector in the
# same folder keeps them open, and they can't be overwritten then.
foreach ($dll in "SDL3.dll", "SDL3_ttf.dll") {
    $src = Get-Item "$sdl\$dll"
    $dst = Get-Item "$out\$dll" -ErrorAction SilentlyContinue
    if (-not $dst -or $dst.Length -ne $src.Length -or $dst.LastWriteTime -ne $src.LastWriteTime) { Copy-Item $src.FullName $out -Force }
}
$vizcomp = "$repo\bin\x64\Debug\vizcomp.exe"
$flags = @("$PSScriptRoot\stackfall.vc", "-lSDL3", "-lSDL3_ttf", "-L$sdl", "--heatmap", "--profile", "-o", "$out\stackfall.exe")
if ($Inspect) { $flags += "--inspect" }
if (-not $Force) { $flags += "--dependancy" }
if ($Run) { $flags += "--run"; if ($ProgramArgs) { $flags += "--"; $flags += $ProgramArgs } }   # runs it if it built
& $vizcomp @flags
$code = $LASTEXITCODE
if ($Run) { Write-Host "exit code $code" }
exit $code
