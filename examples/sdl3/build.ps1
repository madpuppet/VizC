# Builds an SDL3 example (with --heatmap and --profile, which bouncing_quad draws) and puts SDL3.dll and SDL3_ttf.dll beside it.
#   powershell -ExecutionPolicy Bypass -File examples\sdl3\build.ps1 [-Name bouncing_quad] [-Inspect] [-Force] [-Run] [-- args...]
# -Inspect adds --inspect, so the live inspector (examples\inspector) can attach while it runs. Arguments after the
# switches go to the program with -Run (bouncing_quad's first one is how many seconds it runs).
# SDL3.lib, SDL3.dll, SDL3_ttf.lib and SDL3_ttf.dll are looked for in third_party\SDL3\lib\x64 (not in git); set SDL3_DIR to use
# another folder holding them.
# It only compiles when something has changed since the last build (vizcomp's --dependancy); -Force always compiles.
[CmdletBinding(PositionalBinding = $false)]   # so a bare argument goes to the program, not to -Name
param([string]$Name = "bouncing_quad", [switch]$Inspect, [switch]$Force, [switch]$Run, [Parameter(ValueFromRemainingArguments = $true)][string[]]$ProgramArgs)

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
$exe = "$out\$Name.exe"
$flags = @("$PSScriptRoot\$Name.vc", "-lSDL3", "-lSDL3_ttf", "-L$sdl", "--heatmap", "--profile", "-o", $exe)
if ($Inspect) { $flags += "--inspect" }
if (-not $Force) { $flags += "--dependancy" }
if ($Run) { $flags += "--run"; if ($ProgramArgs) { $flags += "--"; $flags += $ProgramArgs } }   # runs it if it built
& $vizcomp @flags
$code = $LASTEXITCODE
if ($Run) { Write-Host "exit code $code" }
exit $code
