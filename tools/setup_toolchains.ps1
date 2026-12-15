# Gets the tools that --target c64 and --target amiga need, from VizC's releases, and unpacks them in this folder as llvm-mos
# and m68k-amiga-elf, where vizcomp looks. The release's vizc zip has both already.
#
# usage: powershell -ExecutionPolicy Bypass -File tools\setup_toolchains.ps1 [c64] [amiga] [-Force] [-From <folder>]
#   c64, amiga   which ones (default: both)
#   -Force       replace what's already there
#   -From        a folder that has the zips already, instead of downloading them
[CmdletBinding(PositionalBinding = $false)]
param([Parameter(Position = 0, ValueFromRemainingArguments)][ValidateSet('c64', 'amiga')][string[]]$Targets = @('c64', 'amiga'),
      [switch]$Force, [string]$From)

$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
[Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12

$amigaCommit = '055097bba74dd1b2f764dcb90781d2017bd1d499' # package_toolchains.ps1 has it too
$work = Join-Path $PSScriptRoot 'download'

# The newest release with the file: the VS Code extension's releases don't have it.
function Get-Asset([string]$name) {
    $releases = Invoke-RestMethod 'https://api.github.com/repos/madpuppet/VizC/releases?per_page=100' -UseBasicParsing
    foreach ($release in $releases) {
        foreach ($asset in $release.assets) { if ($asset.name -eq $name) { return $asset.browser_download_url } }
    }
    throw "no VizC release has $name yet. tools\package_toolchains.ps1 makes it: then use -From build\release"
}

function Install-Tools([string]$zip, [string]$folder, [scriptblock]$finish) {
    $dest = Join-Path $PSScriptRoot $folder
    if ((Test-Path $dest) -and -not $Force) {
        Write-Host "$dest is already there (-Force replaces it)"
        return
    }
    if (Test-Path $work) { Remove-Item $work -Recurse -Force }
    New-Item -ItemType Directory $work | Out-Null
    if ($From) {
        $file = Join-Path $From $zip
    } else {
        $file = Join-Path $work $zip
        Write-Host "Downloading $zip..."
        Invoke-WebRequest (Get-Asset $zip) -OutFile $file -UseBasicParsing
    }
    & "$env:SystemRoot\System32\tar.exe" -x -f $file -C $work
    if ($LASTEXITCODE) { throw "cannot unpack $file" }
    if ($finish) { & $finish (Join-Path $work $folder) }
    if (Test-Path $dest) { Remove-Item $dest -Recurse -Force }
    Move-Item (Join-Path $work $folder) $dest
    Remove-Item $work -Recurse -Force
    Write-Host "Installed $dest"
}

if ($Targets -contains 'c64') { Install-Tools 'vizc-tools-c64-windows-x64.zip' 'llvm-mos' }
# For tools zips without the AmigaOS headers: gets them from vscode-amiga-debug, with git, into the tools' folder.
function Install-AmigaHeaders([string]$folder) {
    if (-not (Get-Command git -ErrorAction SilentlyContinue)) { throw "the Amiga's headers are downloaded with git, which isn't on PATH" }
    Write-Host "Downloading the Amiga's headers..."
    $repo = Join-Path $work 'headers'
    if (Test-Path $repo) { Remove-Item $repo -Recurse -Force }
    $headers = 'bin/win32/opt/m68k-amiga-elf/sys-include'
    git init -q $repo
    git -C $repo remote add origin https://github.com/BartmanAbyss/vscode-amiga-debug.git
    git -C $repo sparse-checkout set --no-cone "/$headers/"
    git -C $repo fetch -q --depth 1 --filter=blob:none origin $amigaCommit
    if ($LASTEXITCODE) { throw 'git fetch failed' }
    git -C $repo checkout -q FETCH_HEAD
    if ($LASTEXITCODE) { throw 'git checkout failed' }
    Move-Item (Join-Path $repo $headers) (Join-Path $folder 'opt\m68k-amiga-elf\sys-include')
    Remove-Item $repo -Recurse -Force
}

if ($Targets -contains 'amiga') {
    # Tools from a zip without the headers (before VizC 1.0.0's): then only the headers are needed.
    $dest = Join-Path $PSScriptRoot 'm68k-amiga-elf'
    if ((Test-Path $dest) -and -not (Test-Path "$dest\opt\m68k-amiga-elf\sys-include") -and -not $Force) {
        New-Item -ItemType Directory -Force $work | Out-Null
        Install-AmigaHeaders $dest
        Remove-Item $work -Recurse -Force
        Write-Host "Installed the Amiga's headers in $dest"
    } else {
        Install-Tools 'vizc-tools-amiga-windows-x64.zip' 'm68k-amiga-elf' {
            param($folder) # zips from before VizC 1.0.0's had no headers
            if (-not (Test-Path "$folder\opt\m68k-amiga-elf\sys-include")) { Install-AmigaHeaders $folder }
        }
    }
}
