# Gets the tools that --target c64 and --target amiga need and unpacks them in this folder as llvm-mos and m68k-amiga-elf,
# where vizcomp looks. They come from the vizc zip of VizC's newest release, which has them in its tools folder (so the
# release itself needs nothing more): this is for the repository.
#
# usage: powershell -ExecutionPolicy Bypass -File tools\setup_toolchains.ps1 [c64] [amiga] [-Force] [-From <folder>]
#   c64, amiga   which ones (default: both)
#   -Force       replace what's already there
#   -From        a folder with the zips already, instead of downloading: a vizc-<version>-windows-x64.zip, or
#                tools\package_toolchains.ps1's vizc-tools-c64-windows-x64.zip and vizc-tools-amiga-windows-x64.zip
[CmdletBinding(PositionalBinding = $false)]
param([Parameter(Position = 0, ValueFromRemainingArguments)][ValidateSet('c64', 'amiga')][string[]]$Targets = @('c64', 'amiga'),
      [switch]$Force, [string]$From)

$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
[Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12

$work = Join-Path $PSScriptRoot 'download'
$tar = "$env:SystemRoot\System32\tar.exe"
$folders = @{ c64 = 'llvm-mos'; amiga = 'm68k-amiga-elf' }

$wanted = @()
foreach ($target in $Targets | Select-Object -Unique) {
    $dest = Join-Path $PSScriptRoot $folders[$target]
    if ((Test-Path $dest) -and -not $Force) { Write-Host "$dest is already there (-Force replaces it)" } else { $wanted += $target }
}
if (-not $wanted) { exit 0 }

if (Test-Path $work) { Remove-Item $work -Recurse -Force }
New-Item -ItemType Directory $work | Out-Null
try {
    # Where each folder is: a zip, and the folder's path in it.
    $sources = @{}
    $vizcZip = if ($From) { Get-ChildItem $From -Filter 'vizc-*-windows-x64.zip' | Where-Object Name -match '^vizc-[0-9.]+-windows-x64\.zip$' | Select-Object -First 1 }
    if ($From -and -not $vizcZip) {
        foreach ($target in $wanted) { $sources[$target] = @((Join-Path $From "vizc-tools-$target-windows-x64.zip"), $folders[$target]) }
    } else {
        if ($vizcZip) {
            $file = $vizcZip.FullName
        } else {
            $releases = Invoke-RestMethod 'https://api.github.com/repos/madpuppet/VizC/releases?per_page=100' -UseBasicParsing
            $asset = $releases | Where-Object { -not $_.draft } | ForEach-Object { $_.assets } |
                     Where-Object name -match '^vizc-[0-9.]+-windows-x64\.zip$' | Select-Object -First 1
            if (-not $asset) { throw 'no VizC release has a vizc zip yet. tools\package_toolchains.ps1 makes the tools zips: then use -From build\release' }
            $file = Join-Path $work $asset.name
            Write-Host "Downloading $($asset.name) ($([int]($asset.size / 1MB)) MB)..."
            Invoke-WebRequest $asset.browser_download_url -OutFile $file -UseBasicParsing
        }
        foreach ($target in $wanted) { $sources[$target] = @($file, "vizc/tools/$($folders[$target])") }
    }

    foreach ($target in $wanted) {
        $zip, $inside = $sources[$target]
        & $tar -x -f $zip -C $work $inside
        if ($LASTEXITCODE) { throw "cannot unpack $inside from $zip" }
        $dest = Join-Path $PSScriptRoot $folders[$target]
        if (Test-Path $dest) { Remove-Item $dest -Recurse -Force }
        Move-Item (Join-Path $work $inside) $dest
        Write-Host "Installed $dest"
    }
} finally {
    Remove-Item $work -Recurse -Force -ErrorAction SilentlyContinue
}
