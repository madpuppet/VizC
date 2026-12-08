# Usage: tests\run_tests.ps1 [-VizComp <path>]
# 1. Builds tests\*.vc with tests\main.c into one program (vizcomp drives clang) and runs it.
# 2. Builds each tests\run\*.vc twice, with the C runtime and with --nocrt, and checks the
#    output and exit code of both.
# 3. Checks every tests\errors\*.vc fails with the message on its "// expect:" line.
# vizcomp finds Visual Studio's clang itself ("C++ Clang Compiler for Windows" component).
param([string]$VizComp = "$PSScriptRoot\..\bin\x64\Debug\vizcomp.exe")

$ErrorActionPreference = "Continue"
$out = Join-Path ([System.IO.Path]::GetTempPath()) ("vizc_tests_" + [guid]::NewGuid())
New-Item -ItemType Directory -Path $out | Out-Null
$fail = $false

$vcs = Get-ChildItem "$PSScriptRoot\*.vc" | ForEach-Object { $_.FullName }
& $VizComp @vcs "$PSScriptRoot\main.c" -o "$out\app.exe"
if ($LASTEXITCODE -ne 0) { Write-Host "FAIL build tests"; $fail = $true }
else {
    & "$out\app.exe"
    if ($LASTEXITCODE -ne 0) { $fail = $true }
}

foreach ($f in Get-ChildItem "$PSScriptRoot\run\*.vc") {
    $expected = (Get-Content "$PSScriptRoot\run\$($f.BaseName).expected" -Raw) -replace "`r`n", "`n"
    foreach ($mode in @("crt", "nocrt")) {
        $exe = "$out\$mode\$($f.BaseName).exe"
        $flags = @(); if ($mode -eq "nocrt") { $flags = @("--nocrt") }
        & $VizComp $f.FullName -o $exe @flags
        if ($LASTEXITCODE -ne 0) { Write-Host "FAIL build run\$($f.BaseName) ($mode)"; $fail = $true; continue }
        $actual = (& $exe | Out-String) -replace "`r`n", "`n"
        $code = $LASTEXITCODE
        $size = (Get-Item $exe).Length
        if ($actual -ne $expected) { Write-Host "FAIL run\$($f.BaseName) ($mode): output differs`n$actual"; $fail = $true }
        elseif ($code -ne 7) { Write-Host "FAIL run\$($f.BaseName) ($mode): exit code $code, expected 7"; $fail = $true }
        else { Write-Host "ok   run\$($f.BaseName) ($mode, $size bytes)" }
    }
}

foreach ($f in Get-ChildItem "$PSScriptRoot\errors\*.vc") {
    $expect = (Get-Content $f.FullName -TotalCount 1) -replace '^// expect: ', ''
    $msg = (& $VizComp $f.FullName -o "$out\err.ll" 2>&1 | Out-String)
    if ($LASTEXITCODE -eq 0) { Write-Host "FAIL $($f.BaseName): compiled but should have failed"; $fail = $true }
    elseif (-not $msg.Contains($expect)) { Write-Host "FAIL $($f.BaseName): expected '$expect', got:`n$msg"; $fail = $true }
    else { Write-Host "ok   errors\$($f.BaseName)" }
}

Remove-Item -Recurse -Force $out
if ($fail) { Write-Host "SOME TESTS FAILED"; exit 1 } else { Write-Host "ALL TESTS PASSED"; exit 0 }
