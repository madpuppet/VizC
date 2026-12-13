# Builds the live inspector (inspector.vc, a VIZC + SDL3 program) into build\examples\inspector.exe, with SDL3.dll and
# SDL3_ttf.dll beside it.
#   powershell -ExecutionPolicy Bypass -File examples\inspector\build.ps1 [-Force] [-Run] [-- args...]
# Then run a program built with --inspect (for example examples\sdl3\build.ps1 -Inspect -Run) and the inspector
# attaches to it. Arguments after the switches go to the inspector with -Run: a pid, or --dump for a text snapshot.
# SDL3 and SDL3_ttf are found as for examples\sdl3: third_party\SDL3\lib\x64, or the folder in SDL3_DIR.
# It only compiles when something has changed since the last build (vizcomp's --dependancy); -Force always compiles.
[CmdletBinding(PositionalBinding = $false)]   # so a bare argument goes to the program, not to -Name
param([switch]$Force, [switch]$Run, [Parameter(ValueFromRemainingArguments = $true)][string[]]$ProgramArgs)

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
$flags = @("$PSScriptRoot\inspector.vc", "-lSDL3", "-lSDL3_ttf", "-L$sdl", "-o", "$out\inspector.exe")
if (-not $Force) { $flags += "--dependancy" }
if ($Run) { $flags += "--run"; if ($ProgramArgs) { $flags += "--"; $flags += $ProgramArgs } }
& $vizcomp @flags
exit $LASTEXITCODE
