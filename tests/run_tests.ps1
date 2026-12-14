# Usage: tests\run_tests.ps1 [-VizComp <path>]
# 1. Builds each tests\run\*.vc into its own exe, runs it, and checks that it prints exactly its
#    .expected file and exits with the code on its "// exit: N" line (default 0). A "// flags: ..." line
#    adds vizcomp options, e.g. --debug, or {dir}\helper.c to compile and link a C file from the test's folder.
#    A "// args: ..." line is passed to the program as the rest of its command line.
# 2. Checks that --list keeps the .ll file next to the exe, --map writes the linker map, and unused
#    functions are stripped from the exe.
# 3. Builds tests\multi (two files importing one file) and checks it runs, and builds tests\lib\mathlib.vc into a
#    static library that tests\lib\app.vc links.
#    Runs the programs in examples\c64 on an emulated C64, if llvm-mos and Mad64U (https://github.com/madpuppet/Mad64U) are there.
#    Mad64U is found in a folder next to VizC's, or where the environment variable VIZC_MAD64U says (the path of Mad64U.exe).
#    Also runs examples\vulkan\gpu_info.vc on the GPU, if the Vulkan SDK and a Vulkan device are there.
#    Checks that a build is skipped only when nothing it depends on has changed, and that --force builds anyway, and builds .vzp project files.
# 4. Checks that every tests\errors\*.vc fails with the message on its "// expect:" line (and exit code 1).
# vizcomp finds Visual Studio's clang itself ("C++ Clang Compiler for Windows" component).
param([string]$VizComp = "$PSScriptRoot\..\bin\x64\Debug\vizcomp.exe")

$ErrorActionPreference = "Continue"

# Runs a program and returns its exit code and its stdout and stderr as plain text. Each argument is quoted,
# unless $raw is given: then it's the rest of the command line exactly as written.
# (Sending a native command's stderr through 2>&1 makes Windows PowerShell wrap each line in an
# error record and re-wrap the text to the console width, which breaks message matching.)
function Invoke-Captured([string]$exe, [string[]]$arguments, [string]$raw = $null) {
    $psi = New-Object System.Diagnostics.ProcessStartInfo
    $psi.FileName = $exe
    $psi.Arguments = if ($raw) { $raw } else { ($arguments | ForEach-Object { '"' + $_ + '"' }) -join ' ' }
    $psi.UseShellExecute = $false
    $psi.RedirectStandardOutput = $true
    $psi.RedirectStandardError = $true
    $p = [System.Diagnostics.Process]::Start($psi)
    $stderr = $p.StandardError.ReadToEndAsync()
    $stdout = $p.StandardOutput.ReadToEnd()
    $p.WaitForExit()
    [pscustomobject]@{ ExitCode = $p.ExitCode; Out = $stdout; Err = $stderr.Result }
}

$out = Join-Path ([System.IO.Path]::GetTempPath()) ("vizc_tests_" + [guid]::NewGuid())
New-Item -ItemType Directory -Path $out | Out-Null
$fail = $false

foreach ($f in Get-ChildItem "$PSScriptRoot\run\*.vc") {
    $name = $f.BaseName
    $exe = "$out\$name.exe"
    $flagsLine = Select-String -Path $f.FullName -Pattern '^// flags: (.*)' | Select-Object -First 1
    $flags = if ($flagsLine) { @($flagsLine.Matches[0].Groups[1].Value.Trim() -split '\s+') } else { @() }
    $flags = @($flags | ForEach-Object { $_.Replace('{dir}', $f.DirectoryName) }) # {dir}: this test's folder
    $build = Invoke-Captured $VizComp (@($f.FullName, "-o", $exe) + $flags)
    if ($build.ExitCode -ne 0) { Write-Host "FAIL run\$name (build):`n$($build.Out)$($build.Err)"; $fail = $true; continue }

    $expected = (Get-Content "$PSScriptRoot\run\$name.expected" -Raw) -replace "`r`n", "`n"
    $exitLine = Select-String -Path $f.FullName -Pattern '^// exit: (\d+)' | Select-Object -First 1
    $expectedCode = if ($exitLine) { [int]$exitLine.Matches[0].Groups[1].Value } else { 0 }

    # A "// args: ..." line is the rest of the program's command line, as written (\u00e9 stands for U+00E9, e acute).
    $argsLine = Select-String -Path $f.FullName -Pattern '^// args: (.*)' | Select-Object -First 1
    $rawArgs = if ($argsLine) { $argsLine.Matches[0].Groups[1].Value.Replace('\u00e9', [string][char]0xE9) } else { $null }

    $run = Invoke-Captured $exe @() $rawArgs
    $size = (Get-Item $exe).Length
    if (($run.Out -replace "`r`n", "`n") -ne $expected) { Write-Host "FAIL run\$name : output differs (exit code $($run.ExitCode)), got:`n$($run.Out)$($run.Err)"; $fail = $true }
    elseif ($run.ExitCode -ne $expectedCode) { Write-Host "FAIL run\$name : exit code $($run.ExitCode), expected $expectedCode"; $fail = $true }
    else { Write-Host "ok   run\$name ($size bytes)" }
}

# --list keeps the LLVM IR next to the exe; without it no .ll file is left behind.
$list = Invoke-Captured $VizComp @("$PSScriptRoot\run\hello.vc", "-o", "$out\list\hello.exe", "--list")
if ($list.ExitCode -ne 0) { Write-Host "FAIL list (build):`n$($list.Err)"; $fail = $true }
elseif (-not (Test-Path "$out\list\hello.ll")) { Write-Host "FAIL list: hello.ll was not written"; $fail = $true }
elseif (-not (Select-String -Path "$out\list\hello.ll" -Pattern '^define dso_local i32 @main\(' -Quiet)) { Write-Host "FAIL list: hello.ll has no main"; $fail = $true }
elseif (Test-Path "$out\hello.ll") { Write-Host "FAIL list: hello.ll was left next to hello.exe without --list"; $fail = $true }
else { Write-Host "ok   list (hello.ll kept only with --list)" }

# --run runs the program once it's built: its output comes through, and vizcomp exits with its exit code
# (hello exits with 7). Arguments after -- go to the program. A failed compile runs nothing.
$hello = (Get-Content "$PSScriptRoot\run\hello.expected" -Raw) -replace "`r`n", "`n"
$runOpt = Invoke-Captured $VizComp @("$PSScriptRoot\run\hello.vc", "-o", "$out\runopt\hello.exe", "--run", "--", "a", "b c")
$runBad = Invoke-Captured $VizComp @("$PSScriptRoot\errors\typedef_duplicate.vc", "-o", "$out\runopt\bad.exe", "--run")
if (($runOpt.Out -replace "`r`n", "`n") -ne $hello) { Write-Host "FAIL run option: output differs, got:`n$($runOpt.Out)$($runOpt.Err)"; $fail = $true }
elseif ($runOpt.ExitCode -ne 7) { Write-Host "FAIL run option: exit code $($runOpt.ExitCode), expected 7"; $fail = $true }
elseif ($runBad.ExitCode -eq 0 -or (Test-Path "$out\runopt\bad.exe")) { Write-Host "FAIL run option: a failed compile still ran or built"; $fail = $true }
else { Write-Host "ok   run option (output and exit code passed through)" }

# The arguments after -- reach main(array<string> args), quoted so each arrives as one string.
$runArgs = Invoke-Captured $VizComp @("$PSScriptRoot\run\main_args_ref.vc", "-o", "$out\runargs\main_args_ref.exe", "--run", "--", "a", "b c")
if (($runArgs.Out -replace "`r`n", "`n") -ne "3 args`n1: a`n2: b c`n") { Write-Host "FAIL run option args: got:`n$($runArgs.Out)$($runArgs.Err)"; $fail = $true }
else { Write-Host "ok   run option args (passed on to main)" }

# --map writes the linker's map file next to the exe, listing VIZC and runtime symbols.
$map = Invoke-Captured $VizComp @("$PSScriptRoot\run\hello.vc", "-o", "$out\map\hello.exe", "--map")
$mapText = if (Test-Path "$out\map\hello.map") { Get-Content "$out\map\hello.map" -Raw } else { "" }
if ($map.ExitCode -ne 0) { Write-Host "FAIL map (build):`n$($map.Err)"; $fail = $true }
elseif (-not $mapText) { Write-Host "FAIL map: hello.map was not written"; $fail = $true }
elseif ($mapText -notmatch '\bmain\b.*hello\.obj' -or $mapText -notmatch '\bvizc_fmt_int\b.*vizc_runtime\.obj') {
    Write-Host "FAIL map: hello.map doesn't list main (hello.obj) and vizc_fmt_int (vizc_runtime.obj)"; $fail = $true }
elseif (Test-Path "$out\hello.map") { Write-Host "FAIL map: hello.map was written without --map"; $fail = $true }
else { Write-Host "ok   map (hello.map lists VIZC and runtime symbols)" }

# --target amiga: programs build into AmigaDOS executables, which start with 0x3F3, if GCC for the Amiga is there. (Nothing here runs them.)
$amigaTools = if ($env:VIZC_AMIGA) { $env:VIZC_AMIGA } else { "$PSScriptRoot\..\tools\m68k-amiga-elf" }
if (-not (Test-Path "$amigaTools\opt\bin\m68k-amiga-elf-gcc.exe")) { Write-Host "skip amiga (no GCC in tools\m68k-amiga-elf)" }
else {
    $amigaBad = @()
    foreach ($source in "run\hello.vc", "run\reflect.vc", "run\filesystem.vc", "run\std_lib.vc", "run\lambdas.vc", "run\threads_sync.vc", "run\jobs.vc", "run\pipes.vc", "..\examples\amiga\bars.vc", "..\examples\amiga\balls.vc") {
        $program = "$out\amiga\" + [System.IO.Path]::GetFileNameWithoutExtension($source)
        $build = Invoke-Captured $VizComp @("$PSScriptRoot\$source", "-o", $program, "--target", "amiga")
        if ($build.ExitCode -ne 0) { $amigaBad += "${source}:`n$($build.Err)"; continue }
        $bytes = [System.IO.File]::ReadAllBytes($program)
        if ($bytes[0] -ne 0 -or $bytes[1] -ne 0 -or $bytes[2] -ne 3 -or $bytes[3] -ne 0xF3) { $amigaBad += "${source}: not an AmigaDOS executable" }
    }
    # -o x.adf: a floppy disk of 1760 blocks, whose first two add up to 0xFFFFFFFF (with the carries), or Kickstart won't boot it.
    $disk = Invoke-Captured $VizComp @("$PSScriptRoot\run\hello.vc", "-o", "$out\amiga\hello.adf", "--target", "amiga")
    if ($disk.ExitCode -ne 0) { $amigaBad += "hello.adf:`n$($disk.Err)" }
    else {
        $bytes = [System.IO.File]::ReadAllBytes("$out\amiga\hello.adf")
        [uint64]$sum = 0
        for ($i = 0; $i -lt 1024; $i += 4) {
            $sum += [uint64]$bytes[$i] * 16777216 + [uint64]$bytes[$i + 1] * 65536 + [uint64]$bytes[$i + 2] * 256 + $bytes[$i + 3]
            if ($sum -gt 4294967295) { $sum -= 4294967295 }
        }
        $text = [System.Text.Encoding]::ASCII.GetString($bytes)
        if ($bytes.Length -ne 901120 -or $sum -ne 4294967295 -or -not $text.StartsWith("DOS`0") -or -not $text.Contains("`"hello`"`n")) { $amigaBad += "hello.adf: not a bootable disk" }
    }
    $disk = Invoke-Captured $VizComp @("$PSScriptRoot\run\hello.vc", "-o", "$out\amiga\windows.adf")
    if ($disk.ExitCode -ne 2 -or $disk.Err -notmatch "needs --target amiga") { $amigaBad += "an .adf without --target amiga: got:`n$($disk.Err)" }
    if ($amigaBad) { Write-Host "FAIL amiga: $($amigaBad -join "`n")"; $fail = $true }
    else { Write-Host "ok   amiga (programs build into AmigaDOS executables)" }
}

# --target c64: programs run on an emulated C64, without a window. Mad64U stops when a program gets back to BASIC's READY (exit
# code 0) or after --frames (2), and writes what's on the screen as text and a picture.
$mosTools = if ($env:VIZC_MOS) { $env:VIZC_MOS } else { "$PSScriptRoot\..\tools\llvm-mos" }
$mad64u = if ($env:VIZC_MAD64U) { $env:VIZC_MAD64U } else { "$PSScriptRoot\..\..\Mad64U\release\Mad64U.exe" }
if (-not (Test-Path "$mosTools\bin\mos-c64.cfg")) { Write-Host "skip c64 (no llvm-mos in tools\llvm-mos)" }
elseif (-not (Test-Path $mad64u)) { Write-Host "skip c64 (no Mad64U next to VizC's folder, or in VIZC_MAD64U)" }
else {
    # The exit code, what the program printed (between RUN and READY, if it ended) and the picture's path.
    function Invoke-C64([string]$source, [int]$frames) {
        $base = "$out\c64\" + [System.IO.Path]::GetFileNameWithoutExtension($source)
        $build = Invoke-Captured $VizComp @("$PSScriptRoot\$source", "-o", "$base.prg", "--target", "c64")
        if ($build.ExitCode -ne 0) { return [pscustomobject]@{ ExitCode = -1; Text = $build.Err; Picture = $null } }
        $emulator = Start-Process $mad64u -PassThru -ArgumentList "`"$base.prg`" --headless --frames $frames --text `"$base.txt`" --screenshot `"$base.png`""
        $null = $emulator.Handle # without this, ExitCode is empty
        if (-not $emulator.WaitForExit(60000)) {
            $emulator.Kill()
            return [pscustomobject]@{ ExitCode = -1; Text = "Mad64U didn't stop: is it older than its --headless option?"; Picture = $null }
        }
        $text = if (Test-Path "$base.txt") { Get-Content "$base.txt" -Raw } else { "" }
        if ($text -match '(?s)\nrun\n(.*?)\n*ready\.') { $text = $Matches[1] }
        [pscustomobject]@{ ExitCode = $emulator.ExitCode; Text = $text; Picture = "$base.png" }
    }
    $c64Bad = @()
    foreach ($test in @(
        @("..\examples\c64\empty.vc", ""),
        @("..\examples\c64\hello.vc", "Hello, C64!"),
        @("..\examples\c64\numbers.vc", "1 squared is 1`n2 squared is 4`n3 squared is 9`n4 squared is 16`n5 squared is 25"))) {
        $run = Invoke-C64 $test[0] 600
        if ($run.ExitCode -ne 0 -or $run.Text -cne $test[1]) { $c64Bad += "$($test[0]): exit code $($run.ExitCode), got:`n$($run.Text)" }
    }
    $run = Invoke-C64 "..\examples\c64\balls.vc" 600 # it clears the screen, RUN included
    if ($run.ExitCode -ne 0 -or $run.Text -notmatch '(?m)^bounces 40$') { $c64Bad += "balls.vc: exit code $($run.ExitCode), got:`n$($run.Text)" }

    # sprites.vc goes on for ever. Its picture has a ball in each of 8 colours.
    $run = Invoke-C64 "..\examples\c64\sprites.vc" 300
    if ($run.ExitCode -ne 2 -or $run.Text -notmatch 'vizc on the 64') { $c64Bad += "sprites.vc: exit code $($run.ExitCode), got:`n$($run.Text)" }
    else {
        Add-Type -AssemblyName System.Drawing
        $picture = New-Object System.Drawing.Bitmap $run.Picture
        $seen = @{}
        for ($y = 0; $y -lt $picture.Height; $y += 2) { for ($x = 0; $x -lt $picture.Width; $x += 2) { $seen[$picture.GetPixel($x, $y).ToArgb()] = $true } }
        $picture.Dispose()
        if ($seen.Count -ne 10) { $c64Bad += "sprites.vc: $($seen.Count) colours in the picture, expected 10 (black, the title's and the 8 balls')" }
    }
    if ($c64Bad) { Write-Host "FAIL c64: $($c64Bad -join "`n")"; $fail = $true }
    else { Write-Host "ok   c64 (programs run on an emulated C64)" }
}

# Unused functions are stripped: an empty main links none of the runtime's functions and stays tiny.
$strip = Invoke-Captured $VizComp @("$PSScriptRoot\run\empty.vc", "-o", "$out\strip\empty.exe", "--map")
$stripMap = if (Test-Path "$out\strip\empty.map") { Get-Content "$out\strip\empty.map" -Raw } else { "" }
$unused = @("vizc_fmt_int", "vizc_fmt_float", "memcpy", "vizc_fn_copy", "HeapAlloc") | Where-Object { $stripMap -match "\b$_\b" }
$size = if (Test-Path "$out\strip\empty.exe") { (Get-Item "$out\strip\empty.exe").Length } else { 0 }
if ($strip.ExitCode -ne 0) { Write-Host "FAIL strip (build):`n$($strip.Err)"; $fail = $true }
elseif ($unused) { Write-Host "FAIL strip: empty.map still contains $($unused -join ', ')"; $fail = $true }
elseif ($size -gt 4096) { Write-Host "FAIL strip: empty.exe is $size bytes, expected at most 4096"; $fail = $true }
else { Write-Host "ok   strip (empty.exe is $size bytes with no unused runtime functions)" }

# The C library's maths comes from its DLL: an exe names the functions it calls and no others, has none of their code,
# and a program that calls none doesn't use the DLL.
$mathsCalls = @{ none = "x"; one = "sinf(x)"; all = "sinf(x) + cosf(x) + tanf(x) + powf(x, x) + logf(x) + atan2f(x, x) + sqrtf(x) + floorf(x)" }
$mathsNames = @{ none = ""; one = "sinf"; all = "atan2f cosf floorf logf powf sinf sqrtf tanf" }
$mathsSize = @{}
New-Item -ItemType Directory -Force "$out\maths" | Out-Null
foreach ($n in "none", "one", "all") {
    Set-Content "$out\maths\$n.vc" ('import "std/math.vc"; i32 main(array<string> args) { f32 x = cast<f32>(args.size()) + 0.5; print("{}\n", ' + $mathsCalls[$n] + '); return 0; };')
    $build = Invoke-Captured $VizComp @("$out\maths\$n.vc", "-o", "$out\maths\$n.exe")
    if ($build.ExitCode -ne 0) { Write-Host "FAIL maths $n (build):`n$($build.Out)$($build.Err)"; $fail = $true; continue }
    $text = [System.Text.Encoding]::ASCII.GetString([System.IO.File]::ReadAllBytes("$out\maths\$n.exe"))
    $names = ([regex]::Matches($text, '\b(a?(sin|cos|tan)f|atan2f|sqrtf|powf|expf|log(2|10)?f|floorf|ceilf|fmodf)\b') | ForEach-Object Value | Sort-Object -Unique) -join " "
    $mathsSize[$n] = (Get-Item "$out\maths\$n.exe").Length
    if ($names -ne $mathsNames[$n]) { Write-Host "FAIL maths ${n}: the exe names '$names', expected '$($mathsNames[$n])'"; $fail = $true }
    elseif ($n -eq "none" -and $text -match 'api-ms-win-crt|ucrtbase') { Write-Host "FAIL maths none: the exe uses the C library's DLL"; $fail = $true }
    elseif ($mathsSize[$n] -gt $mathsSize["none"] + 2048) { Write-Host "FAIL maths ${n}: the exe is $($mathsSize[$n]) bytes, and $($mathsSize['none']) without maths"; $fail = $true }
    else { Write-Host "ok   maths $n ($($mathsSize[$n]) bytes)" }
}

# Two program files that import the same file link into one exe, sharing the imported global.
$multi = Invoke-Captured $VizComp @("$PSScriptRoot\multi\main.vc", "$PSScriptRoot\multi\second.vc", "-o", "$out\multi\main.exe")
if ($multi.ExitCode -ne 0) { Write-Host "FAIL multi (build):`n$($multi.Out)$($multi.Err)"; $fail = $true }
else {
    $run = Invoke-Captured "$out\multi\main.exe" @()
    if (($run.Out -replace "`r`n", "`n") -ne "11`n102`n2`n") { Write-Host "FAIL multi: got:`n$($run.Out)"; $fail = $true }
    else { Write-Host "ok   multi (two files importing one file link and share it)" }
}

# --profile across two files: a function both import has one id, shared by both files' writes.
$heat = Invoke-Captured $VizComp @("$PSScriptRoot\multi\heat_main.vc", "$PSScriptRoot\multi\second.vc", "-o", "$out\multi\heat.exe", "--profile")
$profLib = Invoke-Captured $VizComp @("$PSScriptRoot\lib\mathlib.vc", "-o", "$out\lib\prof.lib", "--profile")
if ($heat.ExitCode -ne 0) { Write-Host "FAIL multi heatmap (build):`n$($heat.Out)$($heat.Err)"; $fail = $true }
elseif ($profLib.ExitCode -eq 0) { Write-Host "FAIL multi heatmap: -o prof.lib --profile was accepted"; $fail = $true }
else {
    $run = Invoke-Captured "$out\multi\heat.exe" @()
    if (($run.Out -replace "`r`n", "`n") -ne "4 true 255`n") { Write-Host "FAIL multi heatmap: got:`n$($run.Out)"; $fail = $true }
    else { Write-Host "ok   multi heatmap (one id per function across files)" }
}

# -o name.lib builds a static library; an exe links it and calls its functions through extern declarations.
# (The library carries the runtime too; the exe uses its own copy, so nothing is defined twice.)
$lib = Invoke-Captured $VizComp @("$PSScriptRoot\lib\mathlib.vc", "-o", "$out\lib\mathlib.lib")
$libRun = Invoke-Captured $VizComp @("$PSScriptRoot\lib\mathlib.vc", "-o", "$out\lib\bad.lib", "--run")
if ($lib.ExitCode -ne 0) { Write-Host "FAIL lib (build):`n$($lib.Out)$($lib.Err)"; $fail = $true }
elseif (-not (Test-Path "$out\lib\mathlib.lib")) { Write-Host "FAIL lib: mathlib.lib was not written"; $fail = $true }
elseif ($libRun.ExitCode -eq 0) { Write-Host "FAIL lib: -o bad.lib --run was accepted"; $fail = $true }
else {
    $app = Invoke-Captured $VizComp @("$PSScriptRoot\lib\app.vc", "$out\lib\mathlib.lib", "-o", "$out\lib\app.exe")
    if ($app.ExitCode -ne 0) { Write-Host "FAIL lib (linking app.exe):`n$($app.Out)$($app.Err)"; $fail = $true }
    else {
        $run = Invoke-Captured "$out\lib\app.exe" @()
        if (($run.Out -replace "`r`n", "`n") -ne "5`nhello from the library: 42`n") { Write-Host "FAIL lib: got:`n$($run.Out)"; $fail = $true }
        elseif ($run.ExitCode -ne 2) { Write-Host "FAIL lib: exit code $($run.ExitCode), expected 2"; $fail = $true }
        else { Write-Host "ok   lib (mathlib.lib built and linked into app.exe)" }
    }
}

# vizcomp builds only when something the program is built from has changed: a source, an import, a C file or its
# header, the runtime, vizcomp itself, the options or the output. It uses copies of vizcomp and the runtime (which it finds above its folder), to change them.
$dep = "$out\dep"
New-Item -ItemType Directory -Force "$dep\bin", "$dep\inc", "$dep\near" | Out-Null
Copy-Item $VizComp "$dep\bin\vizcomp.exe"
Copy-Item "$PSScriptRoot\..\runtime" "$dep\runtime" -Recurse
Set-Content "$dep\near\app.vc" "import `"part.vc`";`nextern i32 c_value();`ni32 main() { print(`"{} {}\n`", part_value(), c_value()); return 5; };"
Set-Content "$dep\inc\part.vc" "i32 part_value() { return 1; };"
Set-Content "$dep\near\c.c" "#include `"c.h`"`nint c_value(void) { return C_VALUE; }"
Set-Content "$dep\near\c.h" "#define C_VALUE 1"
$depExe = "$dep\app.exe"
$depFlags = @("$dep\near\app.vc", "$dep\near\c.c", "-I$dep\inc", "-o", $depExe, "--run")
function Set-Newer([string]$path) { (Get-Item $path).LastWriteTime = (Get-Item $path).LastWriteTime.AddSeconds(1) }
$depSteps = @(     # what changed, whether that should build, what the program prints, how to change it, more options
    @("a first build", "built", "1 1", { }, @()),
    @("nothing changed", "kept", "1 1", { }, @()),
    @("--force", "built", "1 1", { }, @("--force")),
    @("nothing changed since", "kept", "1 1", { }, @()),
    @("an import edited", "built", "2 1", { Set-Content "$dep\inc\part.vc" "i32 part_value() { return 2; };" }, @()),
    @("a source touched", "built", "2 1", { Set-Newer "$dep\near\app.vc" }, @()),
    @("an import replaced by an older file", "built", "3 1", { Set-Content "$dep\inc\part.vc" "i32 part_value() { return 3; };"; (Get-Item "$dep\inc\part.vc").LastWriteTime = "2001-01-01" }, @()),
    @("a C header edited", "built", "3 2", { Set-Content "$dep\near\c.h" "#define C_VALUE 2" }, @()),
    @("a nearer import added", "built", "4 2", { Set-Content "$dep\near\part.vc" "i32 part_value() { return 4; };" }, @()),
    @("the runtime changed", "built", "4 2", { Set-Newer "$dep\runtime\vizrt_inspect.c" }, @()),
    @("vizcomp changed", "built", "4 2", { Set-Newer "$dep\bin\vizcomp.exe" }, @()),
    @("--profile added", "built", "4 2", { }, @("--profile")),
    @("--profile again", "kept", "4 2", { }, @("--profile")),
    @("--profile removed", "built", "4 2", { }, @()),
    @("--debug and --map", "built", "4 2", { }, @("--debug", "--map")),
    @("the map deleted", "built", "4 2", { Remove-Item "$dep\app.map" }, @("--debug", "--map")),
    @("the exe deleted", "built", "4 2", { Remove-Item $depExe }, @()),
    @("the .dep file cut short", "built", "4 2", { $lines = Get-Content "$depExe.dep" -TotalCount 5; Set-Content "$depExe.dep" $lines }, @()),
    @("nothing changed again", "kept", "4 2", { }, @()))
$depFail = $null
foreach ($step in $depSteps) {
    & $step[3]
    $r = Invoke-Captured "$dep\bin\vizcomp.exe" ($depFlags + $step[4])
    $did = if ($r.Err.Contains("is up to date")) { "kept" } else { "built" }
    if ($did -ne $step[1] -or $r.Out.Trim() -ne $step[2] -or $r.ExitCode -ne 5) {
        $depFail = "$($step[0]): $did, expected $($step[1]) and '$($step[2])'; exit code $($r.ExitCode), got:`n$($r.Out)$($r.Err)"; break }
}
if (-not $depFail) {      # a failed build is tried again
    Set-Content "$dep\near\part.vc" "i32 part_value() { return nothing; };"
    $codes = 1..2 | ForEach-Object { (Invoke-Captured "$dep\bin\vizcomp.exe" $depFlags).ExitCode }
    if ("$codes" -ne "1 1") { $depFail = "a source with an error: exit codes $codes, expected 1 1" }
}
foreach ($name in "ir.ll", "math.lib") {      # the other kinds of output
    if ($depFail) { break }
    $r = 1..2 | ForEach-Object { Invoke-Captured $VizComp @("$PSScriptRoot\lib\mathlib.vc", "-o", "$dep\$name") }
    if ($r[0].ExitCode -ne 0 -or $r[0].Err.Contains("is up to date") -or $r[1].ExitCode -ne 0 -or -not $r[1].Err.Contains("is up to date")) { $depFail = "${name}:`n$($r[0].Err)$($r[1].Err)" }
}
if ($depFail) { Write-Host "FAIL dependencies: $depFail"; $fail = $true }
else { Write-Host "ok   dependencies (builds only when something the output is made from has changed)" }

# .vzp project files: a program that depends on a VIZC library, a C library and a file that a command makes.
$vzp = "$out\vzp"
New-Item -ItemType Directory -Force "$vzp\src", "$vzp\data" | Out-Null
Set-Content "$vzp\src\app.vc" "extern i32 half(i32 x);`nextern i32 c_value();`ni32 main(array<string> args) { print(`"{} {}`", half(8), c_value()); iterate<i, a> args { if (i > 0) { print(`" {}`", a); }; }; bool there; i64 size; dir_entry_type type; file_exists(`"two.copy`", there, size, type); print(`" {}\n`", there); return 5; };"
Set-Content "$vzp\src\half.vc" "i32 half(i32 x) { return x / 2; };"
Set-Content "$vzp\src\c.c" "int c_value(void) { return C_VALUE; }"
Set-Content "$vzp\data\one.txt" "1"
Set-Content "$vzp\data\two.txt" "2"
Set-Content "$vzp\app.vzp" @'
// a comment
VALUE ?= 3;   OUT = "out dir";
default = run;
target half_lib { sources = src/half.vc; output = "$(OUT)/half.lib"; };
target c_lib    { sources = "src\*.c"; flags = -DC_VALUE=$(VALUE); output = "$(OUT)/c.lib"; copy = data/one.txt; };
target copies   { sources = data/*.txt; command = cmd.exe /c "copy /b $(source) $(output) >nul"; output = "made/$(stem).copy"; };
target app      { sources = "src/app.vc"; depends = half_lib, c_lib, copies; output = "$(OUT)/app.exe"; run_in = made; };
target run : app { flags = "--release --Run"; args = "a b" c; };
target group    { depends = run; };
target ring     { depends = ring2; };
target ring2    { depends = ring; };
target no_lib : app { libs = "nowhere/x.lib"; };
target unset : app { flags = $(VIZC_NOT_SET); };
target base     { flags = --debug; };
'@
Set-Content "$vzp\bad.vzp" "target a`n{`n    sources = a.vc`n    output = a.exe;`n};"
$vzpSteps = @(     # what, the arguments, the exit code, what the program prints, what vizcomp says
    @("the default target", @(), 5, "4 3 a b c true", "building .*half\.lib(?s).*building .*c\.lib(?s).*making .*one\.copy(?s).*making .*two\.copy(?s).*building .*app\.exe"),
    @("nothing changed", @("run"), 5, "4 3 a b c true", "app\.exe is up to date"),
    @("program arguments", @("run", "--", "x"), 5, "4 3 x true", "app\.exe is up to date"),
    @("no --run", @("app"), 0, "", "app\.exe is up to date"),
    @("--run added", @("app", "--run"), 5, "4 3 true", "app\.exe is up to date"),
    @("a dependency isn't run", @("group"), 0, "", "app\.exe is up to date"),
    @("another option", @("app", "--DEBUG"), 0, "", "half\.lib is up to date(?s).*building .*app\.exe"),
    @("--force", @("app", "--force"), 0, "", "building .*half\.lib(?s).*making .*one\.copy(?s).*building .*app\.exe|making .*one\.copy"),
    @("--targets", @("--targets"), 0, "half_lib(?s).*run +--release --Run \(default\)", ""),
    @("a ring", @("ring"), 1, "", "app\.vzp\(10,1\): error: targets depend on each other: ring -> ring2 -> ring"),
    @("a missing library", @("no_lib"), 1, "", "app\.vzp\(12,30\): error: can't find the library '.*nowhere.x\.lib'"),
    @("an unset variable", @("unset"), 1, "", "error: \$\(VIZC_NOT_SET\) isn't set"),
    @("nothing to build", @("base"), 1, "", "error: target 'base' has nothing to build"),
    @("an unknown target", @("nope"), 2, "", "has no target 'nope'"))
$vzpFail = $null
foreach ($step in $vzpSteps) {
    $r = Invoke-Captured $VizComp (@("$vzp\app.vzp") + $step[1])
    if ($r.ExitCode -ne $step[2] -or $r.Err -notmatch $step[4] -or -not ($r.Out.Trim() -ceq $step[3] -or ($step[3] -and $r.Out -match $step[3]))) {
        $vzpFail = "$($step[0]): exit code $($r.ExitCode), got:`n$($r.Out)$($r.Err)"; break }
}
if (-not $vzpFail -and -not (Test-Path "$vzp\out dir\one.txt")) { $vzpFail = "a library's file wasn't copied beside the program" }
if (-not $vzpFail) {      # a command runs again for the source that changed, and only that one
    Set-Content "$vzp\data\two.txt" "22"
    $r = Invoke-Captured $VizComp @("$vzp\app.vzp", "copies")
    if ($r.ExitCode -ne 0 -or $r.Err -notmatch "making .*two\.copy" -or $r.Err -match "one\.copy" -or (Get-Content "$vzp\made\two.copy") -ne "22") { $vzpFail = "a command's source edited: exit code $($r.ExitCode), got:`n$($r.Err)" }
}
if (-not $vzpFail) {      # NAME ?= value gives way to the environment
    $env:VALUE = "7"
    $r = Invoke-Captured $VizComp @("$vzp\app.vzp")
    Remove-Item Env:\VALUE
    if ($r.Out.Trim() -ne "4 7 a b c true") { $vzpFail = "an environment variable: got:`n$($r.Out)$($r.Err)" }
}
if (-not $vzpFail) {
    $r = Invoke-Captured $VizComp @("$vzp\bad.vzp")
    if ($r.ExitCode -ne 1 -or $r.Err -notmatch "bad\.vzp\(4,12\): error: unexpected '='") { $vzpFail = "a missing ';': exit code $($r.ExitCode), got:`n$($r.Err)" }
}
if ($vzpFail) { Write-Host "FAIL project files: $vzpFail"; $fail = $true }
else { Write-Host "ok   project files (targets, what they depend on, commands and errors)" }

# The Vulkan bindings: examples\vulkan\gpu_info.vc has the GPU fill a buffer and checks it, with the validation layer if
# it's installed. Skipped without the Vulkan SDK (VULKAN_SDK) or a Vulkan device (exit code 2).
$vkLib = "$env:VULKAN_SDK\Lib"
if (-not $env:VULKAN_SDK -or -not (Test-Path "$vkLib\vulkan-1.lib")) { Write-Host "skip vulkan (the Vulkan SDK isn't installed)" }
else {
    $vk = Invoke-Captured $VizComp @("$PSScriptRoot\..\examples\vulkan\gpu_info.vc", "$PSScriptRoot\..\lib\vulkan_ext.c", "-lvulkan-1", "-L$vkLib", "-o", "$out\vulkan\gpu_info.exe", "--debug")
    if ($vk.ExitCode -ne 0) { Write-Host "FAIL vulkan (build):`n$($vk.Out)$($vk.Err)"; $fail = $true }
    else {
        $run = Invoke-Captured "$out\vulkan\gpu_info.exe" @()
        if ($run.ExitCode -eq 2) { Write-Host "skip vulkan (no Vulkan device here)" }
        elseif ($run.ExitCode -ne 0 -or -not $run.Out.Contains("debug messages work")) { Write-Host "FAIL vulkan: exit code $($run.ExitCode), got:`n$($run.Out)"; $fail = $true }
        else { Write-Host "ok   vulkan (the GPU filled a buffer, and a debug message came through)" }
    }
}

# Debug information: each tests\debugger\X.vc is built with its "// flags:" and run under cdb (from the Windows SDK's
# Debugging Tools) with the commands on its "// cdb:" line; {name} there is the line marked "// @name" in the source.
# Every line of X.expected must appear in cdb's output. Skipped when cdb isn't installed.
$cdb = "${env:ProgramFiles(x86)}\Windows Kits\10\Debuggers\x64\cdb.exe"
foreach ($f in Get-ChildItem "$PSScriptRoot\debugger\*.vc") {
    $name = $f.BaseName
    if (-not (Test-Path $cdb)) { Write-Host "skip debugger\$name (cdb isn't installed)"; continue }
    $exe = "$out\debugger\$name.exe"
    $flagsLine = Select-String -Path $f.FullName -Pattern '^// flags: (.*)' | Select-Object -First 1
    $flags = if ($flagsLine) { @($flagsLine.Matches[0].Groups[1].Value.Trim() -split '\s+') } else { @() }
    $build = Invoke-Captured $VizComp (@($f.FullName, "-o", $exe) + $flags)
    if ($build.ExitCode -ne 0) { Write-Host "FAIL debugger\$name (build):`n$($build.Out)$($build.Err)"; $fail = $true; continue }
    $commands = (Select-String -Path $f.FullName -Pattern '^// cdb: (.*)' | Select-Object -First 1).Matches[0].Groups[1].Value
    foreach ($m in Select-String -Path $f.FullName -Pattern '// @(\w+)') { $commands = $commands.Replace("{$($m.Matches[0].Groups[1].Value)}", "$($m.LineNumber)") }
    $r = Invoke-Captured $cdb @("-lines", "-c", $commands, $exe)
    $missing = @(Get-Content "$PSScriptRoot\debugger\$name.expected" | Where-Object { $_.Trim() -and -not $r.Out.Contains($_.Trim()) })
    if ($missing) { Write-Host "FAIL debugger\$name : cdb's output lacks:`n$($missing -join "`n")`n--- cdb said:`n$($r.Out)"; $fail = $true }
    else { Write-Host "ok   debugger\$name (breakpoints on .vc lines, locals and natvis views in cdb)" }
}

# A release build gets a PDB only with -g.
$rel = Invoke-Captured $VizComp @("$PSScriptRoot\run\hello.vc", "-o", "$out\pdb\hello.exe")
$relG = Invoke-Captured $VizComp @("$PSScriptRoot\run\hello.vc", "-o", "$out\pdbg\hello.exe", "-g")
if ($rel.ExitCode -ne 0 -or $relG.ExitCode -ne 0) { Write-Host "FAIL pdb (build):`n$($rel.Err)$($relG.Err)"; $fail = $true }
elseif (Test-Path "$out\pdb\hello.pdb") { Write-Host "FAIL pdb: a release build without -g wrote hello.pdb"; $fail = $true }
elseif (-not (Test-Path "$out\pdbg\hello.pdb")) { Write-Host "FAIL pdb: -g wrote no hello.pdb"; $fail = $true }
else { Write-Host "ok   pdb (written only with -g or --debug)" }
foreach ($f in Get-ChildItem "$PSScriptRoot\errors\*.vc") {
    $expect = ((Get-Content $f.FullName -TotalCount 1) -replace '^// expect: ', '') -replace '\s+', ' '
    $r = Invoke-Captured $VizComp @($f.FullName, "-o", "$out\err.ll")
    $msg = ($r.Out + $r.Err) -replace '\s+', ' '
    if ($r.ExitCode -eq 0) { Write-Host "FAIL errors\$($f.BaseName): compiled but should have failed"; $fail = $true }
    elseif ($r.ExitCode -ne 1) { Write-Host "FAIL errors\$($f.BaseName): vizcomp crashed (exit code $($r.ExitCode))"; $fail = $true }
    elseif (-not $msg.Contains($expect)) { Write-Host "FAIL errors\$($f.BaseName): expected '$expect', got:`n$($r.Err)"; $fail = $true }
    else { Write-Host "ok   errors\$($f.BaseName)" }
}

Remove-Item -Recurse -Force $out
if ($fail) { Write-Host "SOME TESTS FAILED"; exit 1 } else { Write-Host "ALL TESTS PASSED"; exit 0 }
