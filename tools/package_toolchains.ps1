# Packs the tools that --target c64 and --target amiga need into zips, for a VizC release:
#   vizc-tools-c64-windows-x64.zip     tools\llvm-mos: clang, lld and the C64's libraries, from llvm-mos-sdk
#   vizc-tools-amiga-windows-x64.zip   tools\m68k-amiga-elf: GCC, binutils, vasm and elf2hunk, from vscode-amiga-debug
# setup_toolchains.ps1 unpacks them. Only what vizcomp runs goes in: llvm-mos comes with libraries for 40 other machines.
#
# Each comes from the folder in tools\ if it's there, or else is downloaded (the versions are below).
#
# usage: powershell -File tools\package_toolchains.ps1 [c64] [amiga] [-Output build\release]
[CmdletBinding(PositionalBinding = $false)]
param([Parameter(Position = 0, ValueFromRemainingArguments)][ValidateSet('c64', 'amiga')][string[]]$Targets = @('c64', 'amiga'),
      [string]$Output)

if (-not $Output) { $Output = "$PSScriptRoot\..\build\release" } # Windows PowerShell has no $PSScriptRoot in param()

$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue' # Invoke-WebRequest's progress bar makes it many times slower
[Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12

$mosVersion = 'v23.4.0'
$mosSha256 = '1ccfee003fd0cbbe9311b285ebb8c46548f036d3a32ac9cf2881fe46e9cb0a52' # llvm-mos-windows.7z
$amigaCommit = '055097bba74dd1b2f764dcb90781d2017bd1d499' # setup_toolchains.ps1 has it too, for the headers

$tar = "$env:SystemRoot\System32\tar.exe" # bsdtar, which reads .7z and writes .zip; Git's GNU tar does neither
New-Item -ItemType Directory -Force $Output | Out-Null
$Output = (Resolve-Path $Output).Path
$work = Join-Path $Output 'work'
if (Test-Path $work) { Remove-Item $work -Recurse -Force }
New-Item -ItemType Directory $work | Out-Null

# Downloads fail now and then.
function Invoke-Retry([scriptblock]$download) {
    for ($try = 1; ; ++$try) {
        try { & $download; return }
        catch {
            if ($try -eq 3) { throw }
            Write-Host "$_ Trying again..."
            Start-Sleep 5
        }
    }
}

# Copies the files and folders named (relative to $from) into $to.
function Copy-Parts([string]$from, [string]$to, [string[]]$parts) {
    foreach ($part in $parts) {
        $dest = Join-Path $to $part
        New-Item -ItemType Directory -Force (Split-Path $dest) | Out-Null
        Copy-Item (Join-Path $from $part) $dest -Recurse
    }
}

function Write-Zip([string]$folder, [string]$zip) {
    $zip = Join-Path $Output $zip
    if (Test-Path $zip) { Remove-Item $zip }
    & $tar -a -c -f $zip -C (Split-Path $folder) (Split-Path $folder -Leaf)
    if ($LASTEXITCODE) { throw "tar failed" }
    '{0}: {1:N1} MB' -f $zip, ((Get-Item $zip).Length / 1MB)
}

if ($Targets -contains 'c64') {
    $from = "$PSScriptRoot\llvm-mos"
    if (-not (Test-Path "$from\bin\mos-c64.cfg")) {
        Write-Host "Downloading llvm-mos $mosVersion..."
        $archive = "$work\llvm-mos-windows.7z"
        Invoke-Retry { Invoke-WebRequest "https://github.com/llvm-mos/llvm-mos-sdk/releases/download/$mosVersion/llvm-mos-windows.7z" -OutFile $archive -UseBasicParsing }
        if ((Get-FileHash $archive -Algorithm SHA256).Hash -ne $mosSha256) { throw "llvm-mos-windows.7z isn't the file that was expected" }
        New-Item -ItemType Directory "$work\download" | Out-Null
        & $tar -x -f $archive -C "$work\download"
        if ($LASTEXITCODE) { throw "tar failed" }
        $from = "$work\download\llvm-mos"
    }
    $to = "$work\llvm-mos"
    $clang = 'lib\clang\' + (Get-ChildItem "$from\lib\clang" -Directory | Select-Object -First 1).Name
    Copy-Parts $from $to @('bin\clang.exe', 'bin\ld.lld.exe', 'bin\mos-c64.cfg', 'bin\mos-commodore.cfg', 'bin\mos-common.cfg',
                           'mos-platform\c64', 'mos-platform\commodore', 'mos-platform\common', "$clang\lib")
    # clang's own headers, without the ones for other processors
    $headers = Get-ChildItem "$from\$clang\include" -File |
        Where-Object Name -Match '^(__float|__std|std|float|limits|inttypes|iso646|tgmath|varargs|unwind|builtins|endian|module\.modulemap)'
    Copy-Parts $from $to ($headers | ForEach-Object { "$clang\include\$($_.Name)" })

    Invoke-Retry { Invoke-WebRequest "https://raw.githubusercontent.com/llvm-mos/llvm-mos-sdk/$mosVersion/LICENSE" -OutFile "$to\LICENSE.txt" -UseBasicParsing }
    Set-Content "$to\README.txt" @"
What VizC's --target c64 needs from the llvm-mos SDK $mosVersion (https://github.com/llvm-mos/llvm-mos-sdk): clang, lld and the
Commodore 64's headers and libraries. It belongs in VizC's tools folder, as tools\llvm-mos. The whole SDK, which has the tools
and libraries for many other 6502 machines, is at the address above.

LLVM, llvm-mos and its SDK are under the Apache License 2.0 with LLVM Exceptions (LICENSE.txt). Some of the SDK's headers have
their own notices, at the top of each file.
"@
    Write-Zip $to 'vizc-tools-c64-windows-x64.zip'
}

if ($Targets -contains 'amiga') {
    $from = "$PSScriptRoot\m68k-amiga-elf"
    if (-not (Test-Path "$from\opt\bin\m68k-amiga-elf-gcc.exe")) {
        Write-Host 'Downloading the Amiga tools...'
        $repo = "$work\amiga"
        git init -q $repo
        git -C $repo remote add origin https://github.com/BartmanAbyss/vscode-amiga-debug.git
        git -C $repo sparse-checkout set --no-cone '/bin/win32/' '!/bin/win32/winuae-gdb.exe' '/bin/vasm-LICENSE'
        Invoke-Retry {
            git -C $repo fetch -q --depth 1 --filter=blob:none origin $amigaCommit
            if ($LASTEXITCODE) { throw 'git fetch failed' }
            git -C $repo checkout -q FETCH_HEAD # this downloads too
            if ($LASTEXITCODE) { throw 'git checkout failed' }
        }
        $from = "$repo\bin\win32"
        if (-not (Test-Path "$from\vasm-LICENSE")) { Copy-Item "$repo\bin\vasm-LICENSE" $from }
    }
    $to = "$work\m68k-amiga-elf"
    $gcc = 'opt\libexec\gcc\m68k-amiga-elf\' + (Get-ChildItem "$from\opt\libexec\gcc\m68k-amiga-elf" -Directory | Select-Object -First 1).Name
    Copy-Parts $from $to @('vasmm68k_mot.exe', 'vasm-LICENSE', 'elf2hunk.exe', 'opt\bin\m68k-amiga-elf-gcc.exe',
                           'opt\bin\m68k-amiga-elf-objdump.exe', 'opt\lib', $gcc, 'opt\m68k-amiga-elf\bin\as.exe',
                           'opt\m68k-amiga-elf\bin\ld.exe', 'opt\m68k-amiga-elf\include', 'opt\m68k-amiga-elf\lib')
    Remove-Item "$to\$gcc\lto1.exe" # for -flto, which vizcomp doesn't use

    Invoke-Retry { Invoke-WebRequest "https://raw.githubusercontent.com/BartmanAbyss/vscode-amiga-debug/$amigaCommit/LICENSE" -OutFile "$to\COPYING.txt" -UseBasicParsing }
    Set-Content "$to\README.txt" @"
What VizC's --target amiga needs: GCC 15.2 and binutils for the Amiga, vasm and elf2hunk. It belongs in VizC's tools folder, as
tools\m68k-amiga-elf. The programs are unchanged from bin/win32 of Bartman/Abyss's vscode-amiga-debug,
https://github.com/BartmanAbyss/vscode-amiga-debug, at commit $amigaCommit.

The AmigaOS headers (NDK 3.9) aren't in this zip, as they're copyright Amiga, Inc. and don't say they can be passed on. vizcomp
needs them in opt\m68k-amiga-elf\sys-include; VizC's tools\setup_toolchains.ps1 gets them from that repository.

GCC and binutils are free software under the GNU General Public License, version 3 or later (COPYING.txt). Their source:
  GCC 15.2.0: https://ftp.gnu.org/gnu/gcc/gcc-15.2.0/gcc-15.2.0.tar.xz, with the changes in
    https://github.com/BartmanAbyss/vscode-amiga-debug/blob/$amigaCommit/gcc-barto.patch
  binutils 2.44.50: https://github.com/BartmanAbyss/binutils-gdb
  how they're built: https://github.com/BartmanAbyss/vscode-amiga-debug/blob/$amigaCommit/README.md
elf2hunk is copyright The AROS Development Team and Bartman/Abyss. Its source: https://github.com/BartmanAbyss/elf2hunk
vasm is copyright Volker Barthelmann: free for non-commercial use, and for commercial programs for the Amiga (vasm-LICENSE).
"@
    Write-Zip $to 'vizc-tools-amiga-windows-x64.zip'
}
Remove-Item $work -Recurse -Force
