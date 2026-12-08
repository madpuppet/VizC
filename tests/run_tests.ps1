# Usage: tests\run_tests.ps1 [-VizComp <path>]
# Compiles the .vc tests to LLVM IR, links them with main.c using clang and runs the result,
# then checks every tests\errors\*.vc file fails with the message on its "// expect:" line.
# Needs clang on PATH (Visual Studio Installer: "C++ Clang Compiler for Windows", or LLVM from llvm.org).
param([string]$VizComp = "$PSScriptRoot\..\bin\x64\Debug\vizcomp.exe")

$ErrorActionPreference = "Continue"
$out = Join-Path ([System.IO.Path]::GetTempPath()) ("vizc_tests_" + [guid]::NewGuid())
New-Item -ItemType Directory -Path $out | Out-Null
$fail = $false

foreach ($f in Get-ChildItem "$PSScriptRoot\*.vc") {
    & $VizComp $f.FullName -o "$out\$($f.BaseName).ll"
    if ($LASTEXITCODE -ne 0) { Write-Host "FAIL compile $($f.BaseName)"; $fail = $true }
}
$lls = Get-ChildItem "$out\*.ll" | ForEach-Object { $_.FullName }
& clang -Wno-override-module @lls "$PSScriptRoot\main.c" -o "$out\app.exe"
if ($LASTEXITCODE -ne 0) { Write-Host "FAIL link"; $fail = $true }
else {
    & "$out\app.exe"
    if ($LASTEXITCODE -ne 0) { $fail = $true }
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
