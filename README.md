# VIZC

VIZC is a C-style language built around reflection and runtime visualisation.
This repository holds **vizcomp**, the compiler: it turns a `.vc` source file into
textual LLVM IR (`.ll`), which clang compiles and links with ordinary C code and C libraries.

There are no header files: every `.vc` file is self-contained, and declaration order
doesn't matter (a function can call one defined further down the file).

## Building

Open `vizcomp.slnx` in Visual Studio 2026 and build `x64 | Debug` or `Release`.
The compiler lands in `bin\x64\<Configuration>\vizcomp.exe`.
It has no dependencies beyond the C++20 standard library, and doesn't need the LLVM SDK.

To build programs vizcomp uses **clang**: install "C++ Clang Compiler for Windows" in the
Visual Studio Installer (vizcomp finds it automatically) or put LLVM's clang on your `PATH`.

## Usage

Build a program in one step. vizcomp compiles each `.vc` file to a `.ll` beside the exe,
then runs clang to compile and link them with the VIZC runtime (`runtime/vizrt.c`):

```
vizcomp hello.vc -o build\hello.exe                 # links with the C runtime
vizcomp hello.vc -o build\hello.exe --nocrt         # no C runtime: needs only kernel32.dll
vizcomp a.vc b.vc helpers.c mylib.lib -o build\app.exe
```

Or just produce LLVM IR from one file: `vizcomp source.vc [-o source.ll]`.

| Option | Meaning |
| --- | --- |
| `--nocrt` | Build without the C runtime (Windows only). The exe imports only kernel32. |
| `-O0`…`-O3` | Optimisation level passed to clang (default `-O2`). |
| `--target <triple>` | LLVM target triple (default on Windows `x86_64-pc-windows-msvc`). |
| `--clang <path>` | clang to use. Default: `VIZC_CLANG`, then `PATH`, then Visual Studio's clang (found with vswhere). |
| `--runtime <file>` | `vizrt.c` to use. Default: `VIZC_RUNTIME`, else `runtime\vizrt.c` next to or above `vizcomp.exe`. |
| `-l<lib>`, `-L<dir>` | Passed to the linker. |
| `-v` | Print the clang command line. |

Errors are printed as `file(line,col): error: message`, so Visual Studio's Error List can jump to them.

### Without the C runtime (`--nocrt`)

* vizcomp adds a `mainCRTStartup` entry point that calls `i32 main()` and passes its result to `ExitProcess`.
* clang links with `-nostdlib /NODEFAULTLIB` and only `kernel32.lib`.
* `runtime/vizrt.c` supplies output (via `WriteFile`) and the helpers LLVM-generated code expects:
  `memcpy`, `memmove`, `memset`, `memcmp`, `__chkstk` and `_fltused`.
* Calling C library functions with `extern` still works in normal builds; in a `--nocrt` build you must
  link whatever library provides them.

### Runtime functions

These are available in every VIZC program without an `extern` declaration:

| Function | Does |
| --- | --- |
| `printI32(i32)`, `printU8(u8)` | Print an integer in decimal |
| `printF64(f64)` | Print a float, up to 6 decimal places (`10239.0`, `0.333333`, `1.5e+20`) |
| `printChar(i32)` | Print one character code |
| `printNewline()` | Print `\n` |
| `exitProcess(i32)` | Exit immediately with a code |

## The language so far

```c
// Built-in types
u8  myByte  = 10;          // unsigned 8-bit
i32 myInt   = 2031;        // signed 32-bit
f64 myFloat = 10239.0;     // IEEE double

// Structs with fields and methods
struct MyStruct
{
    i32 myVar;
    i32 myFunc(i32 param1, i32 param2)
    {
        return param1 + param2;
    };
};

// Functions
i32 add(i32 a, i32 b) { return a + b; }

// C functions
extern f64 sqrt(f64 x);
```

* **Operators:** `+ - * / %` and, for integers, `|` `&` `^`. Precedence follows C (`|` lowest, then `^`, `&`, `+ -`, `* / %`).
* **Conversions:** widening is implicit (`u8 → i32 → f64`). Narrowing needs a cast: `(u8)x`.
  Integer literals adapt to the type they're used with and are range-checked, so `u8 b = 256;` is an error
  and `myByte + 1` stays `u8` (and wraps).
* **Variables:** globals must be initialised with constant expressions. Globals and locals without an
  initialiser start at zero.
* **Structs:** inside a method, a bare field or method name refers to the current object;
  `this.field` also works. Structs can nest, be copied (`MyStruct b = a;`) and be globals.
  The trailing `;` after a method body or struct is optional.
* **C interop:** globals and functions keep their names. A method `S.m(args)` is the C function
  `S_m(S* this, args)`, and struct layout matches the equivalent C struct.

Not there yet: control flow (`if`, loops, comparisons), pointers, arrays, strings, struct parameters and
return values, and the reflection and visualisation features themselves.

## Tests

```
tests\run_tests.ps1                       # Windows, uses bin\x64\Debug\vizcomp.exe
tests/run_tests.sh path/to/vizcomp         # Linux/macOS
```

`tests/*.vc` are compiled, linked with `tests/main.c` and run. Each `tests/run/*.vc` is built as its own
program, with and without the C runtime, and must print its `.expected` file and exit with code 7.
`tests/errors/*.vc` must each fail with the message on their first `// expect:` line.

## Layout

| File | Role |
| --- | --- |
| `src/Lexer.*`, `Token.h` | Source text → tokens |
| `src/Parser.*`, `Ast.h` | Tokens → syntax tree, with error recovery per declaration |
| `src/Sema.*` | Name and type resolution, implicit conversions, constant folding |
| `src/IrGen.*` | Syntax tree → LLVM IR text |
| `src/Types.*` | Built-in and struct types |
| `src/main.cpp` | Command line, and the clang driver for building exes |
| `runtime/vizrt.c` | The VIZC runtime: output, exit, and the no-CRT helpers |
