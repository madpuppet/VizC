# VIZC developer guide

The full reference for VIZC and its compiler, **vizcomp**: building it, its command-line options, project files, the targets,
debugging and the live inspector, the standard library and the language itself. For a short overview, see [README.md](README.md).

vizcomp turns `.vc` source files into small Windows executables that never link the C runtime: the only DLL they depend on is
`kernel32.dll` (and Windows' own C maths DLL, if they call its functions, such as `sinf`).

There are no header files. A `.vc` file can `import "other.vc";` to use another file's declarations (see
*Imports* below), and declaration order doesn't matter (a function can call one defined further down the file).

## Building vizcomp

Open `vizcomp.slnx` in Visual Studio 2026 and build `x64 | Debug` or `Release`.
The compiler lands in `bin\x64\<Configuration>\vizcomp.exe`.
It has no dependencies beyond the C++20 standard library, and doesn't need the LLVM SDK.

vizcomp uses **clang** to turn its LLVM IR into machine code. Install "C++ Clang Compiler for
Windows" in the Visual Studio Installer; vizcomp finds it automatically.

## Usage

```
vizcomp hello.vc                          # builds hello.exe
vizcomp a.vc b.vc -o build\app.exe        # several source files, one program
vizcomp app.vc -luser32 -o app.exe        # link another system library
vizcomp hello.vc --list                   # builds hello.exe and keeps hello.ll beside it
vizcomp hello.vc --map                    # builds hello.exe and writes the linker map, hello.map
vizcomp hello.vc --run                    # builds hello.exe and runs it if it built; exits with its exit code
vizcomp game.vc --run -- level1 fast      # the same, passing the program everything after --
vizcomp hello.vc -o hello.ll              # only write LLVM IR
vizcomp a.vc b.vc -o build\mylib.lib      # build a static library instead of an exe
vizcomp game.vc --force                   # builds game.exe even if nothing has changed since the last build
vizcomp game.vc --profile --run           # a program that the live inspector can attach to
vizcomp game.vzp run_release              # build a target of a project file, and what it depends on
```

vizcomp compiles each `.vc` file to LLVM IR (in a temporary folder, or next to the exe with `--list`), then runs clang to compile those
with the VIZC runtime (`runtime\vizrt.c`) and link them against `kernel32.lib`, and `ucrt.lib` for maths functions.

| Option | Meaning |
| --- | --- |
| `-o <file>` | `.exe` to build (default: first source name), `.lib` for a static library (see [Static libraries](#static-libraries)), or `.ll` for IR only. |
| `--list` | Keep the LLVM IR: writes `<source>.ll` next to the exe for each `.vc` file. |
| `--run [-- args...]` | If the program compiled and linked, run it (by its full path, so DLLs beside it are found) in the current folder and console, with any arguments after `--`. vizcomp prints its timings first, then exits with the program's exit code. A failed build runs nothing. Not with `-o file.ll`. |
| `--run-in <folder>` | The folder `--run` starts the program in, instead of the current one. |
| `--map` | Write the linker's map file, `<exe>.map`: every section in the exe with its size, and every function and data symbol with its address. The object column shows where each came from: `<source>.obj` for VIZC code, `vizc_runtime.obj` for the runtime, `kernel32` for imports. |
| `--debug` | Debug build: checks every use of a reference and reports an empty one by name and line (exit code 3). Optimises with `-O0` unless an `-O` option is given. |
| `--release` | Release build, the default: no checks, `-O2`. |
| `--profile` | A build to look inside while it runs, with the [live inspector](#live-inspector) or from its own code. Every function and method has an id (`reflect_method.id`), sets `heat_map[id]` to 255 when it's called, and adds its ticks (from entry to exit) and its calls to the frame's totals; `vizc_frame()` publishes those in `profile_map` and `call_map`, and keeps each function's longest frame in `spike_map` (see *Heat map* and *Profiling* under Reflection). A thread started before `main` answers the inspector on the named pipe `\\.\pipe\vizc-<pid>-<program>`. Works in debug and release builds. Not with `-o file.lib`. |
| `-g` | Debug information: a PDB next to the exe, for source-level debugging (see [Debugging](#debugging)). Always on in `--debug` builds. |
| `-O0`…`-O3`, `-Os`, `-Oz` | Optimisation level clang uses to compile your code and the runtime (default `-O2`). `-Os` and `-Oz` optimise for size. |
| `-l<lib>`, `-L<dir>` | Extra libraries to link; `.lib` and `.obj` files work too. |
| `-D<name>[=<value>]` | A macro for the C files on the command line. |
| `-I<dir>` | Another folder where `import "file.vc";` looks, after the importing file's own folder and before VizC's `lib` folder. |
| `--force` | Build even if nothing has changed since the last build (see [Dependency files](#dependency-files)). |
| `-v` | Print the clang command line. |

Two environment variables say which tools to use:

| Variable | Meaning |
| --- | --- |
| `VIZC_CLANG` | clang to use. Default: the one on `PATH`, then Visual Studio's (found with vswhere). |
| `VIZC_RUNTIME` | `vizrt.c` to use. Default: `runtime\vizrt.c` next to or above `vizcomp.exe`. |

When it finishes, vizcomp prints how long each phase took (to stderr), summed over all source files:

```
vizcomp timings:
  read source         0.71 ms
  lex                 0.04 ms
  parse               0.05 ms
  type check          0.04 ms
  generate IR         0.06 ms
  write IR            0.04 ms
  clang compile     500.94 ms  (-O2, 2 files)
  link               49.01 ms
  total             554.51 ms
```

Errors are printed as `file(line,col): error: message`, so Visual Studio's Error List can jump to them.

### Dependency files

Every build writes `<output>.dep` beside its output (`game.exe.dep`): a text file listing the options, every file the
build read and every file it wrote, each file with its time and size. vizcomp reads it first and, if
nothing has changed, says `game.exe is up to date` and compiles nothing (`--run` still runs the program). Otherwise
it says what changed and builds as usual. These count as a change:

* a `.vc` file on the command line, anything it imports, directly or not, or a new file that an import would now find first
* a C file on the command line, or a file it includes with `#include "..."` (`<...>` headers aren't tracked)
* a library, found in the `-L` folders, or an object file; system libraries such as `kernel32` aren't tracked
* the runtime, clang, or `vizcomp.exe` itself
* an option that affects the output (so not `-v` or `--run`)
* the output: an exe, PDB, map or `.ll` file that's missing or isn't the one the build wrote

Any difference in a file's time counts, not just a newer one, so an older file copied over a source is noticed.
`--force` builds without checking.

### Project files

A `.vzp` file names the things a project can build, its *targets*, so that one short command builds any of them:

```
vizcomp examples\examples.vzp run_stackfall              # builds it if something has changed, and runs it
vizcomp examples\examples.vzp                            # the default target
vizcomp examples\examples.vzp run_stackfall --debug      # options are added to the target's own
vizcomp examples\examples.vzp run_emberdeep -- --demo    # arguments after -- go to the program, instead of the target's args
vizcomp examples\examples.vzp --targets                  # lists the targets
vizcomp examples\examples.vzp all --force                # builds even what's up to date
```

```c
// game.vzp
default = run_release;                                   // when the command line names no target; otherwise the file's first

SDL3 ?= "C:\SDL3\lib\x64";                               // ?= gives way to an environment variable with that name

target engine                                            // a static library, because its output is a .lib
{
    sources = "engine\engine.vc", "engine\native\*.c";
    libs = "$(SDL3)\SDL3.lib", "$(VULKAN_SDK)\Lib\vulkan-1.lib";   // passed on to the programs that use it
    copy = "$(SDL3)\SDL3.dll";
    output = "build\engine.lib";
};

target release
{
    depends = engine;                                    // built first, and linked because it's a library
    sources = "game\main.vc";
    output = "build\game.exe";
};

target debug       : release { flags = --debug; output = "build\game_debug.exe"; };    // release, with changes
target run_release : release { flags = --run; };
target run_inspect : release { flags = --profile, --run; args = level1; };
```

| Field | |
| --- | --- |
| `sources` | The `.vc`, `.c` and `.obj` files to build. `*` and `?` match any text or character in a file or folder name. |
| `output` | What to make: an `.exe`, a `.lib` for a static library, or a `.ll`. The default is the first source's name with `.exe`. |
| `depends` | Targets to build first. Libraries among them are linked, directly or through other libraries, with their own `libs` and `copy`. A target with `--run` isn't run when it's only a dependency. |
| `libs` | Libraries to link: a path, or just a name (`user32`) for one that the linker finds. A library target passes them on to the programs that use it. |
| `imports` | More folders where `import "file.vc";` looks (`-I`). |
| `flags` | Any other vizcomp options: `--debug`, `--profile`, `-O3`, `-DNAME=1`, `--run`, ... |
| `copy` | Files to put beside the program, such as DLLs. They're only copied when they differ. |
| `args`, `run_in` | With `--run`: the program's arguments, and the folder it starts in (default: the current folder). |
| `command`, `inputs` | For anything that vizcomp doesn't compile: see below. |

* Values are separated by commas or spaces. Text in `"quotes"` can have spaces, and has no escapes, so Windows paths are
  written as they are. Every list ends with `;`. Comments are VIZC's.
* Paths are relative to the `.vzp` file's folder, wherever vizcomp is run from.
* `target name : base, base` starts with what its bases have. Lists are added to theirs, and `output`, `run_in` and `command`
  replace theirs. A target can be there only as a base, with no sources.
* `$(NAME)` is a variable set in the file (`NAME = value, ...;`), or an environment variable. `$(VIZC)` is the folder of the VizC
  that vizcomp belongs to, for `$(VIZC)\lib`. A variable that isn't set is only an error for a target that uses it.
* A target with `depends` and no sources builds a group of others.
* Each target is built by its own vizcomp command, so only what has changed is built. `-v` shows those commands.
  The exit code is the first one that isn't 0, or the program's with `--run`.

A target with a `command` runs it for each of its `sources`, or once if it has none, when its output is missing or the source, the
command or one of the files in `inputs` has changed. It runs in the `.vzp` file's folder:

```c
target shaders
{
    sources = "shaders\*.vert", "shaders\*.frag";
    inputs = "shaders\include\*";
    command = "$(VULKAN_SDK)\Bin\glslc.exe" "$(source)" -o "$(output)";
    output = "build\shaders\$(name).spv";               // $(name) is sky.vert, and $(stem) is sky
};
```

### No C runtime

* The module that defines `i32 main()` also gets the exe's entry point, `mainCRTStartup`, which calls
  `main` and passes its result to `ExitProcess`. For `i32 main(array<string> args)` it first builds the
  arguments from `GetCommandLineW` (see *Command-line arguments* below) and frees them after `main` returns.
* clang links with `-nostdlib /NODEFAULTLIB`, then `kernel32.lib` and `ucrt.lib`. `ucrt.lib` is there for the C maths functions
  that `std/math.vc` declares. It only refers to a DLL that's part of Windows 10 and 11, so an exe holds the names of the
  functions it calls and none of their code, and an exe that calls none doesn't use the DLL.
* Unused code is stripped. Every function and global is compiled into its own section
  (`-ffunction-sections -fdata-sections`) and the linker drops whatever nothing refers to (`/OPT:REF`)
  and folds identical functions (`/OPT:ICF`). That applies to the runtime and to your own functions, so an
  empty `main` links none of the runtime and is about 2 KB.
* `runtime\vizrt.c` provides output through `WriteFile` and the helpers LLVM-generated code expects:
  `memcpy`, `memmove`, `memset`, `memcmp`, `__chkstk` and `_fltused`. It also manages function values:
  `vizc_fn_alloc`, `vizc_fn_release`, `vizc_fn_copy`, `vizc_fn_assign` (heap blocks come from
  `HeapAlloc`/`HeapFree` on the process heap), and `vizc_fn_empty`.
* `extern` can call any Windows API function or other library that doesn't need the C runtime
  (see `tests\run\win32.vc`). Libraries that depend on the C runtime won't link.

### Static libraries

`-o <name>.lib` builds a static library instead of an exe: vizcomp compiles each `.vc` file and the runtime to
object files as it would for an exe, then archives them with `llvm-lib` (found next to clang, which is where Visual
Studio installs it, else on `PATH`) instead of linking. The members are `<source>.obj` and `vizc_runtime.obj`.
Other `.obj` files on the command line go into the library too, and `.c` files are compiled into it. With only `.c` and `.obj` files,
the library doesn't have the runtime.

```
vizcomp mathlib.vc -o build\mathlib.lib
vizcomp app.vc build\mathlib.lib -o build\app.exe
```

* Every function and global keeps its plain name (`lib_add`); a method is `<Struct>_<method>`, with the object
  as its first argument. They use the Windows x64 C calling convention, so a VIZC program calls them through
  `extern` declarations and C or C++ through `extern "C"` ones. Imported files' code is in the library too.
* A file in a library doesn't need a `main`. One that has it also puts the exe entry point, `mainCRTStartup`, in
  the library.
* A VIZC exe that links the library uses its own copy of the runtime; the library's `vizc_runtime.obj` is only
  pulled in when nothing else defines what the library needs, so nothing is defined twice.
* A C or C++ program that links the C runtime can clash with `vizc_runtime.obj`, which defines `memcpy`, `memset`,
  `memmove`, `memcmp`, `__chkstk` and `_fltused` too (LNK2005).
* A library that uses threads or synchronisation needs `vizc_threads_init()` called once before it starts, which a
  VIZC exe's entry point does. Plain numbers, structs and pointers are the easiest types for functions other
  languages call; `string`, `array` and function values are the runtime's own types.
* `-l` and `-L` can't be used (a library isn't linked; give them when linking the exe), nor `--run` or `--map`.
  `-g` and `--debug` put CodeView debug information in the objects, and the exe's PDB picks it up when it links.

### The C64 and Amiga tools

The release's zip has the tools already, in its `tools` folder, so it needs nothing more. In the repository, run

```
powershell -ExecutionPolicy Bypass -File tools\setup_toolchains.ps1 c64 amiga
```

(name just one if that's all you want, and add `-Force` to replace what's there). It downloads the newest release's zip and
unpacks the tools from it as `tools\llvm-mos` (about 100 MB) and `tools\m68k-amiga-elf` (70 MB, with the AmigaOS headers), which
git ignores. The environment variables `VIZC_MOS` and `VIZC_AMIGA` name the folders if they're somewhere
else.

`tools\package_toolchains.ps1` packs the tools into two zips, from the original downloads if the folders aren't there
(`setup_toolchains.ps1 -From build\release` installs from those). Pushing a tag such as `v0.1.0`, or publishing a release with a
new tag on GitHub (**Draft a new release**), builds vizcomp and attaches one zip to the release, with vizcomp, README.md, DEVELOPER.md, the tools and the VS
Code extension's `.vsix` in it, with the release's version ([release.yml](.github/workflows/release.yml)). A release made on
GitHub keeps its notes, with the install notes added after them. If a release's run failed, run the workflow by hand
(**Actions**, **VizC release**, **Run workflow**) with its tag to fill it in.

### Commodore 64 (experimental)

`vizcomp game.vc --target c64` builds a `.prg`. It needs [llvm-mos](https://github.com/llvm-mos/llvm-mos-sdk), which `tools\setup_toolchains.ps1`
installs (see [The C64 and Amiga tools](#the-c64-and-amiga-tools)). There's no heap, so strings (other than literals), `array<T>`, hashtables, function values, `new`, pointers and
interfaces, threads, files and reflection are compile errors. `rawptr`s are 16 bits and convert to and from `u16` too.
`print` takes plain `{}`s. Use `u8` and `u16` where they'll do, loops included (`countup<u8 i> 0..7`), as the 6502 works on 8 bits.

`import "c64.vc";` ([lib/c64.vc](lib/c64.vc)) has the hardware: `vic`, `sid`, `cia1` and `cia2` registers as structs, `screen` and
`colour_ram`, and functions for sprites, joysticks and notes. [examples/c64/sprites.vc](examples/c64/sprites.vc) uses most of it.

[examples/c64/wizard](examples/c64/wizard/wizard.vc) is a whole game, Pots of Magic: a flip-screen platformer in ten rooms, where a
wizard finds four pots of magic (fireballs, higher leaps, mending broken ladders and smashing cracked walls) to reach the maiden's
cell, past goblins that shoot arrows and dragons. It moves the VIC to bank 3 for a character set of its own (the ROM's letters
copied, and its tiles), multicolour sprites and SID sound effects. Its rooms, tiles and sprites are drawn as text in
[make_data.py](examples/c64/wizard/make_data.py), which writes `wizard_data.vc`.

### Amiga (experimental)

`vizcomp game.vc --target amiga -o game` builds a program for any Amiga with Kickstart 1.3 or later: a 68000, AmigaDOS's executable
format, run from a Shell or an icon. (Without `-o` it's called `game` too: Amiga programs have no extension.) vizcomp turns its LLVM IR into C, and GCC for the Amiga compiles that with the runtime. The
tools come from [vscode-amiga-debug](https://github.com/BartmanAbyss/vscode-amiga-debug), and `tools\setup_toolchains.ps1` installs
them too.

With an output that ends in `.adf`, it makes a bootable floppy disk that runs the program. That's the quick way to try one in an emulator: insert
the disk in DF0 and reset (in [MadUAE](https://github.com/madpuppet/MadUAE): Amiga > DF0, then Amiga > Hard Reset, with a Kickstart ROM).

```powershell
vizcomp examples\amiga\balls.vc --target amiga -o balls.adf
```

The disk holds the program, up to about 840 KB, and an `s/startup-sequence` that runs it. It has room for files the program writes. A folder can be
the Amiga's hard drive instead (Amiga > DH0 > Folder): put the program in it, and a text file `s\startup-sequence`, with Unix line endings,
that has the program's name in it.

The whole language works, reflection, files, threads, named pipes and `lib/std` included, except for:

* `--profile`, `--run` and building a `.lib`, which are errors.
* Stack traces, which are empty.
* Structs passed to or returned from C functions by value: pass references. C files can go on the command line.

Other differences:

* It's big endian, pointers are 4 bytes and nothing is aligned to more than 2, so structs, `string`s and `array`s are smaller than on
  Windows. Files that hold numbers need their bytes put in order. A `rawptr` converts to and from `u32` too.
* Floats and 64-bit integers are done in software, which is slow on a 68000, and bounds checks aren't free either. Use `i32`, `i16` and `u8`.
* A program gets a 64 KB stack of its own. `-DVIZC_STACK=200000` on the command line changes it.
* A thread is an AmigaOS process at the program's priority. They share one CPU, so they're for doing things side by side (loading while
  something moves), not for going faster: `cpu_count()` is 1. Each has a 16 KB stack, which `-DVIZC_THREAD_STACK=40000` changes.
* While the program has the hardware (`system_take`) its other threads stop, and waits with a time limit give up at once.
* Named pipes are between VizC programs. They're public message ports called `VizC pipe <name>`.
* Paths are AmigaDOS's, and `.` and `..` work in them too. AmigaDOS can't seek past the end of a file.
* Memory, open files and the hardware go back to AmigaOS when the program ends, even by `exitProcess` or a bad index.

`-g` (or `--debug`) writes `game.elf` beside the program, with debug information for `.vc` lines. `--list` keeps the C as well as the IR.

`import "amiga.vc";` ([lib/amiga.vc](lib/amiga.vc)) has the hardware: `system_take` and `system_give`, the `custom` registers as a
struct, and chip memory, bitmaps, copper lists, the blitter, sprites, joysticks, the mouse and sound.
[examples/amiga/balls.vc](examples/amiga/balls.vc) uses most of it, and [examples/amiga/bars.vc](examples/amiga/bars.vc) is a small start.

### Debugging

A `--debug` build (or any build with `-g`) has debug information: vizcomp writes `<exe>.pdb` beside the exe, so
Visual Studio, VS Code (the C++ extension's `cppvsdbg` debugger) and WinDbg/cdb debug the `.vc` source directly:
breakpoints on `.vc` lines, stepping, call stacks (`Account.deposit`, `main.lambda.1`), and every thread.

* Locals, parameters and globals show with their VIZC types; `this` in methods; `captures` in a lambda (its copies
  of what it captured). Structs, unions, enums (by name), static arrays and references (`Node &`) are shown as C
  debuggers show them.
* `runtime\vizc.natvis`, embedded in the PDB, shows the built-in types by content: a `string` as its text, an
  `array<T>` and a `hashtable<T>` as their items (a hashtable's named by hash), a `pointer` as its object's type
  name and address, a function value as the function or lambda it calls, a `mutex` as unlocked or held (by which
  thread index, how many times), a `semaphore` as its count, and a `thread` as its name, index and whether it's
  finished.
* In VS Code, open the exe's folder and use a `cppvsdbg` launch configuration whose `program` is the exe.
  In Visual Studio, open the exe as a project (File > Open > Project/Solution) and press F5. With WinDbg or cdb:
  ``cdb -lines app.exe``, then ``bp `app.vc:12` `` and ``g``; ``dv`` lists locals and ``dx x`` shows one with the
  natvis views.
* `-g` with an optimised build works, but as in C, optimised code inlines functions and keeps locals in registers,
  so some lines and variables aren't there.

#### In the program

```c
breakpoint();                       // stops here if a debugger is attached; otherwise does nothing
assert(n > 0);                      // debug builds: stops the program if false
assert(n <= max, string.format("{} is over {}", n, max));
dump(acct);                         // prints any value, as below
string s = stacktrace();            // the calling thread's stack, one line per function
```

* `breakpoint()` checks `IsDebuggerPresent` and executes a breakpoint instruction in the function that called it,
  so the debugger stops on that line. Without a debugger it does nothing, in any build.
* `assert(cond)` and `assert(cond, msg)` (any string expression): in a debug build, if `cond` is false it prints
  `vizc: assert failed at file.vc(line,col): msg` and the stack, stops in the debugger if one is attached, and
  otherwise exits with code 3. A release build doesn't evaluate the condition or the message at all.
* `stacktrace()` returns a string with one line per VIZC function on the stack, innermost first:
  `  at Account.withdraw (bank.vc:11)`. Runtime functions and the entry point are left out. It reads the PDB
  (through Windows' dbghelp.dll), so it needs debug information: a `--debug` or `-g` build. Without it, it says so.
* `dump(x)` prints `x = ` and its value, through reflection, as one piece of output: structs and unions with
  their field names, one per line and indented; arrays as `[1, 2, 3]` (or one item per line for structs), at
  most 100 items; strings quoted and escaped; enums by name; hashtables by hash; mutexes, semaphores and threads
  by state; function values as the function or lambda they call (in builds with debug information).
  References and pointers are followed: each object reached that way is numbered the first time
  (`next: &#1 Node { ... }`) and shown as `<see #1>` after that, so cycles end; an empty one is `null`. Nesting
  stops at 8 levels. `x` can be a variable, field, element or any number, string or enum value.

```
a = Node {
  value: 1
  next: &#1 Node {
    value: 2
    next: &<see a>
  }
}
```

`tests\debugger` has programs that the test runner debugs with cdb (when it's installed), checking that
breakpoints on `.vc` lines are hit and what the locals look like.

### Live inspector

`examples\inspector\inspector.vc` is a live inspector written in VIZC (with SDL3): it attaches to a running program
built with `--profile` and shows, while it runs:

* **Threads**: every thread with its index and name, and what it's doing: `running`, `sleep`, `mutex held by
  thread 2`, `semaphore`, `join thread 3`, `paused` or `finished`.
* **Values**: a tree of every global, every value the program passed to `inspect(x)`, and its `new` objects grouped
  by type (the first 32 of each), read through reflection. Click `+` to open a struct, array, hashtable, reference
  or pointer; right-click a value to pin it in **Watches**, which show the pinned values updating.
* **Heap**: the live `new` objects counted by type, with their bytes.
* **Heat map**: the **Heat map** button (or h) gives the whole window to a quad for each struct, with
  a quad for each of its methods inside, from green (not run in the last 255 frames) to red (ran this frame). Functions
  outside structs share the quad called `(functions)`. Pointing at a struct lists its methods on the right, and pointing at a method also picks it out of the list. The list stays when the mouse leaves the quads, and the
  wheel scrolls it. A left click locks what's under the mouse, so it stays while the mouse moves (its outline turns blue);
  another left click locks onto something else, and Escape or a middle click unlocks it. **Overview** (or h) goes back.
* **Graph** (G) combines compile-time dependencies and observed calls. Callers appear on the left and callees on
  the right. Click a neighbour to follow an arrow, or press G from the heat map to focus the selected struct.
  **Show files** groups by full source path and includes free functions. **Show structs** returns to the struct
  view. Each view hides calls within a single node. Only calls create links. Imports, field types and field reads
  alone do not. Right-click a node to open its declaration or file in VS Code. Double-click a struct with
  methods to open its heat map. The lower panel lists function pairs. Double-click a method to open its source
  or right-click to toggle a breakpoint.
  * **STATIC** (grey) means the compiler resolved a direct call before LLVM optimisation, and the profiler has
    not seen it yet. **LIVE** means observed only, including dynamic dispatch. **BOTH** means both sources agree.
  * Each observed pair stays in the graph for the session. Its colour fades from red to green over 255 calls to
    `vizc_frame()` since that particular pair last ran. An arrow shows the hottest pair in that direction.
    The bar on a node shows the hottest function in it.
  * The compiler embeds the function catalogue, struct declaration locations and direct calls across all inputs
    in `--profile` builds. Interface and function-value calls acquire concrete targets when executed. The profiler
    uses the nearest named profiled caller, with up to 128 stored stack entries per thread. Rebuild vizcomp,
    the inspector and the profiled target together. A target with the earlier graph protocol shows observed links only.
* **Functions**: each function's heat bar (as `heat_map`), its time per frame in
  microseconds and its calls per frame (from `call_map`), averaged over half a second, slowest first, and its longest
  frame so far in microseconds (from `spike_map`). **Clear spikes** starts the longest frames again, for every function.
  Clicking a heading, here or in the heat map's list, sorts by time, spike (the longest frame), count or name.
* **Breakpoints**: right-click a method (a quad in the heat map, or a row in a list of functions) to
  set a breakpoint, shown by a magenta square, and right-click it again to clear it. The next thread to call it stops
  there, before the method runs, and the header says where. A **Call stack** panel lists each stopped thread with the
  VIZC functions it's in, innermost first (click one to find it in the heat map). An **Auto** panel shows, for each
  stopped thread, the method's `this` and its parameters as a value tree (a thread stops once its parameters are set,
  before the method's own code runs, so its other locals don't exist yet). Double-clicking a method, there or in
  the heat map or a list, opens it in Visual Studio Code at its line (through a `vscode://file/path:line` link). **Continue** (or c) lets every
  stopped thread go on; with the breakpoint still set, the next call stops again. Other threads keep running, and the
  values, heap and heat map can be looked at while it's stopped. Closing the inspector clears its breakpoints. The call
  stack is kept by `--profile`'s hooks, so it has VIZC's names on any platform, and C code (or the first 128 calls
  down, in very deep recursion) isn't in it. Time a thread spends stopped counts in its callers' times and spikes.
* A list with more rows than fit has a **scrollbar** on its right, to drag, and the wheel scrolls the list under the mouse.
* **Pause**, **Step** and **Resume**: a pause holds the thread that calls `vizc_frame()` in its next call, so a
  frame-based program stops between frames, where its values are steady; Step lets one frame run. Other threads
  keep running. Closing the inspector resumes the program. (Keys: space, s, c continues from a breakpoint; h shows the heat map, n switches program, Escape unlocks the
  heat map.)

```
vizcomp examples\examples.vzp run_bouncing_quad -- 600   # bouncing_quad for 10 minutes
vizcomp examples\examples.vzp run_inspector              # in another console
build\examples\inspector.exe 1234          # attach to process 1234 (default: the first one found)
build\examples\inspector.exe --files       # start with the file call graph
build\examples\inspector.exe --graph       # start with the struct call graph
build\examples\inspector.exe --heatmap     # start with the heat map
build\examples\inspector.exe --dump        # one snapshot of every view, as text, and exit
```

A program serves up to four inspectors at once, and stays paused or stopped at a breakpoint until the last one goes.

#### Profiling from the command line, or by an AI assistant

`examples\inspector\inspector_mcp.vc` looks into a running `--profile` program without a window. It's an
[MCP](https://modelcontextprotocol.io) server, so an assistant such as Claude can use it, and each of its tools also works
from the command line:

```
vizcomp examples\examples.vzp inspector_mcp
claude mcp add --scope user vizc-inspector -- C:\Projects\VizC\build\examples\inspector_mcp.exe    # for Claude Code
build\examples\inspector_mcp.exe tools                                    # what each does, and its arguments
build\examples\inspector_mcp.exe profile seconds=5 save=before.rec        # name=value for each argument
build\examples\inspector_mcp.exe callers function=World.Update recording=before.rec
build\examples\inspector_mcp.exe compare before=before.rec after=after.rec
```

| Tool | What it gives |
| --- | --- |
| `programs`, `status` | What's running; one program's frame count, threads and heap objects |
| `profile` | Records every frame for a few seconds: frame times (average, median, 95%, 99%, longest), GPU passes, each function's own time and total time, calls, heap blocks and bytes per frame, and what the five slowest frames did more of than usual |
| `callers` | Who calls a function and what it calls, with the time and calls of each |
| `call_tree` | The recording from each thread's first function down |
| `compare` | What changed between two saved recordings, which can be of different builds |
| `read_value`, `set_value` | One value by its path (`globals/gGame/party/[0]/name`); a number, bool or enum can be changed, to try a setting without a build |
| `control` | `pause`, `step` or `resume` |

* A recording is added up inside the program by `vizc_frame()`, so no frame is missed. A function's own time leaves out the
  functions it called. C functions, and lambdas, count in the function that called them, so waiting for the display or the
  GPU shows as the own time of whichever function waits.
* `profile` first records 30 frames, to find the functions called at least 100 times a frame that take less than five times
  what timing a call costs. They aren't timed in the real recording, so their time is in their callers' own. Without
  that, a game that calls thousands of small functions spends most of its frame being measured. `all=true` times them too. A
  `--profile` build is still slower than a release build, as a function with the profiler's hooks can't be inlined.
* Heap blocks are those of strings, arrays, hashtables, lambdas and `new`, counted for the function running at the time.
* GPU times are read from an array of structs with `name`, `depth` and `ms` in the program: `globals/gGpuTimers/times`, where the
  Voyager engine has them, or the `gpu=` path given. They're looked at about 25 times a second, not every frame.
* The call tree is made from pairs of caller and callee, so a function with several callers has its time split between them by
  how long each one's calls took.

The inspector finds programs by listing the machine's pipes (`\\.\pipe\vizc-*`), attaches to the first one (or
the pid given), and moves on to the next when that one ends or when you press Next program.

```c
inspect(quad);                       // watch a variable, field or element: it appears under "watched" by its name
inspect(scene.stats, "stats");       // ... or under a name of your own
uninspect(quad);                     // stop watching it (do this before a watched local goes out of scope)
```

* `inspect(x)` records `x`'s address and `reflect_type`; the inspector reads it each time it refreshes. `x` must be
  a variable, field or element (or a reference, which watches its object), not a temporary. Inspecting the same
  `x` again only renames it. Up to 256 values are watched. In a build without `--profile` the list is kept but
  nothing reads it.
* Values are read while the program runs, so one that's changing can be read half-updated; pause for a steady view.
  Everything is copied before it's used, with a read that can't crash the program, so a watched local that has gone out of scope shows as `<unreadable>` (or
  whatever is there now) rather than crashing the program.
* With `--profile`, each `new` object gets the 48-byte header a `--debug` build uses (without the debug checks),
  holding its `reflect_type`, so the inspector can find and show every live one.
* The inspector thread isn't a VIZC thread: it has no `thread_context`, isn't in `heapAllocations()`, and
  doesn't keep the program from exiting.

The pipe protocol is plain text, one request per line, so other tools can use it too. Each reply is lines of
tab-separated fields ended by a line holding only `.`. `lib\inspect_client.vc` is a VIZC client for it (finding
programs, sending requests, parsing each reply), which the inspector and `tests\run\inspect.vc` use.

| Request | Reply |
| --- | --- |
| `status` | `key value` lines: `program`, `pid`, `frame` (calls to `vizc_frame()` so far), `paused` (0 or 1), `threads`, `heap` (live `new` objects), `heat`, `profile` and `calls` (their sizes), `tps` (`timer_ticks_per_second()`), `probe` (what timing one call costs, in ns, or a little more) |
| `threads` | `index`, `os id`, `state`, `name` per thread |
| `funcs` | `id`, `name`, `file`, `line` for every function and method with a `heat_map`/`profile_map` id (`Struct.method` for methods; `file` and `line` say where it's declared) |
| `heat` | One line: `heat_map`, two hex digits per function, by id |
| `profile` | One line: `profile_map` (ticks in the last frame), by id, separated by spaces |
| `calls` | One line: `call_map` (calls in the last frame), by id, separated by spaces |
| `spikes` | One line: `spike_map` (ticks in the longest frame so far), by id, separated by spaces |
| `clear_spikes` | `ok`, after starting `spike_map` again at 0 |
| `break id`, `unbreak id` | `ok`, after setting or clearing a breakpoint on that function |
| `halted` | Per thread stopped at a breakpoint: `index`, the function's `id`, the ids of the functions it's in (outermost first, separated by spaces, then `...` if there were more than 128), `name` |
| `continue` | `ok`, after letting every thread stopped at a breakpoint go on |
| `locals [depth]` | Per thread stopped at a breakpoint, a depth-0 section named `#index name` whose value is the function, then its `this` (for a method) and parameters as `values` nodes, at most `depth` levels (default 8) |
| `heap` | `count`, `bytes`, `type` per type of live `new` object |
| `values [depth]` | The value tree, depth first, at most `depth` levels (default 8): `depth`, `kind` (`c` if its children follow, `-` for a leaf), `name`, `type` (`&T` for a reference), `value`. Sections `globals`, `watched` and `heap` are at depth 0. Strings are quoted and escaped, at most 200 bytes; arrays and hashtables show at most 64 items |
| `value depth path` | One value and what's in it, as `values` nodes from depth 0. The path is the names that `values` shows, with `/` between: `globals/name`, `watched/name` or `heap/type/#0`, then fields, `[i]` (any index), a hashtable item's `0x` hash, or `*` for what a `pointer` or interface refers to |
| `set path<tab>value` | The value's new line, after changing it. Numbers, bools, enums (by entry name) and atomics of them |
| `pause`, `resume`, `step` | `ok` |
| `record frames` | `ok`, after starting a recording of that many whole frames (at most 36000) from the next one, in place of any other |
| `record_stop` | `ok`, after ending it with the frames it has |
| `record_status` | `none`, `armed` (waiting for a frame to start), `on` or `done`; the frames so far; the frames wanted |
| `record_frames` | One line: the ticks of each frame, separated by spaces. This and the next three need a finished recording |
| `record_funcs` | `id`, `ticks`, `self` (ticks, without what it called), `calls`, `allocations`, `bytes`, `longest` (ticks in its longest frame) per function that ran: totals of the whole recording |
| `record_edges` | `caller id` (-1: none, as where a thread starts), `callee id`, `calls`, `ticks` per pair |
| `mute times` | `id`, `calls` (per frame) for each function that isn't timed from now on: those that the finished recording has at least 100 calls a frame of, and less than `times` times what timing a call costs in each. `mute 0` times everything again, as does the last inspector going |
| `record_worst` | The five slowest frames, slowest first: a line `frame`, `number`, `ticks`, then its functions as in `record_funcs`, without `longest` |

A line starting with `error` is why a request couldn't be done.

### Imports

```c
// sdl3.vc: a wrapper with extern declarations, structs, enums, constants and helper functions
extern rawptr SDL_CreateWindow(rawptr title, i32 w, i32 h, u64 flags);
...

// game.vc
import "sdl3.vc";
i32 main() { string title = "Game"; rawptr window = SDL_CreateWindow(title.cstr(), 800, 600, 0); ... };
```

* `import "file.vc";` goes at the top level of a file and makes everything declared in that file available:
  structs (with their methods), interfaces, enums, function types, globals, functions and `extern` declarations.
* The path is looked up relative to the importing file's folder, then in each `-I<dir>` folder, in order, then in VizC's own
  `lib` folder, so `import "std/math.vc";` works anywhere (see [Standard library](#standard-library)).
  An absolute path is used as it is.
* Imports are followed: an imported file can import others. Each file is read once per program file,
  however many times or in whatever circle it's imported.
* Only the files on the command line are compiled as program files; don't list an imported file there too.
  Each program file that imports a file carries its own copy of the imported functions and globals, emitted
  `linkonce_odr` in a COMDAT, so the linker keeps one copy and two files that import the same file share its
  globals (`vizcomp game.vc menu.vc` where both import `sdl3.vc` works).
* An imported file can't define `main`. Declaring the same name in two files that end up in one program is a
  duplicate, as it would be in one file. Errors in an imported file are reported with that file's name and
  line.

### Standard library

`lib/std` is VIZC source that any program can `import`, with no options. A program only gets what it uses: the rest is stripped.

| File | What's in it |
| --- | --- |
| `std/math.vc` | The C maths functions (`sinf`, `atan2f`, `sqrtf`, ..., and `sin`, `atan2`, `sqrt` for `f64`), `PI`, and `min_f32`, `clamp_i32`, `round_to_i32`, `lerp_f32`, `remap_range`, `deg_to_rad`, `angle_delta`, ... |
| `std/vector.vc` | `vec2`, `vec3`, `vec4`, `ivec2`, `ivec3`, `ivec4` with operators, and `rect`, `volume` and `plane` |
| `std/matrix.vc` | `mat4x4`: `mat_translate`, `mat_rotate`, `mat_inverse`, `mat_look_at`, `mat_perspective` and `mat_ortho` (for Vulkan's clip space), ..., and `quat`, which is only storage |
| `std/random.vc` | `Rng`, a seeded generator: `next`, `below`, `range`, `unit`, `range_f32`, `chance` |
| `std/json.vc` | Reading JSON into a tree of values, and writing it |
| `std/text.vc` | Words, hex, UTF-8 to code points and back, C strings to strings, and splitting and joining paths |

```c
import "std/matrix.vc";                  // imports std/vector.vc and std/math.vc too
import "std/random.vc";

i32 main()
{
    Rng rng;
    rng.seed(42);
    vec3 at = { rng.range_f32(-1.0, 1.0), 0.0, 2.0 };
    mat4x4 turn = mat_rotate({ 0.0, 1.0, 0.0 }, deg_to_rad(90.0));
    vec4 p = { at.x, at.y, at.z, 1.0 };
    print("{:.3f}\n", (p * turn).x);
    return 0;
};
```

VIZC has no overloads or namespaces, so the names end in their type where there's more than one (`min_f32`, `min_i32`), and a program
that imports a file can't declare any of its names itself. Common string functions are methods of `string` instead (see *Strings* below).

### SDL3 example

`examples\sdl3\sdl3.vc` is a small SDL3 wrapper: `extern` declarations, `enum : u32`/`u64` flags, `SDL_FRect`,
`SDL_Event` as a 128-byte union, and a typedef for every SDL handle (`SDL_Window`, `SDL_Renderer`, `SDL_Texture`,
`SDL_Surface`, `TTF_Font`, ...) and ID (`SDL_WindowID`), so passing a window where a renderer is expected won't
compile. `examples\sdl3\bouncing_quad.vc` imports it, opens a borderless
800x600 window, bounces a quad off its edges for about a minute (or as many seconds as its first argument says;
Escape quits early) and closes. It also draws text
with `examples\sdl3\sdl3_ttf.vc`, an SDL3_ttf wrapper: a title, a live frames/fps/bounces line (rebuilt only when it
changes) and a label riding on the quad, in Windows' Segoe UI font. The title is rendered once with
`TTF_RenderText_Blended` (its `SDL_Color` passed by value) and turned into a texture with
`SDL_CreateTextureFromSurface`; the changing text uses SDL_ttf's text engine (`TTF_CreateText`,
`TTF_DrawRendererText`).

```
vizcomp examples\examples.vzp run_bouncing_quad
```

The [project file](#project-files) builds `build\examples\bouncing_quad.exe` with SDL3's libraries and copies `SDL3.dll` and
`SDL3_ttf.dll` beside it. It looks for `SDL3.lib`, `SDL3.dll`, `SDL3_ttf.lib` and `SDL3_ttf.dll` (x64, from the
`SDL3-devel-3.x-VC` and `SDL3_ttf-devel-3.x-VC` releases) in
`third_party\SDL3\lib\x64`, which git ignores, or in the folder named by `SDL3_DIR`.
The [live inspector](#live-inspector) can attach to it; bouncing_quad passes its quad,
speed, counters and scene to `inspect(x)`.

### Stackfall (a falling-block game)

`examples\stackfall\stackfall.vc` is a complete falling-block puzzle game in VIZC + SDL3: shapes of four cells drop
into a 10 x 20 well, full rows flash and clear, and the level (and speed) rises every 10 rows. It has a ghost showing
where the block lands, a next preview, a kept block (C), a lock delay, pause (P), restart (R) and Escape to quit.
The game state is one `Game` struct, registered with `inspect(game)`, so the live inspector shows the
well, score and falling block changing as you play, alongside the heat map and profile of every game function.

```
vizcomp examples\examples.vzp run_stackfall
vizcomp examples\examples.vzp run_inspector           # in another console
```

Keys: Left/Right or A/D move, Down or S drops faster, Up, X or W turns clockwise, Z turns back, Space drops at once.

### Emberdeep (a roguelike)

`examples\emberdeep\emberdeep.vc` is a turn-based dungeon crawl in VIZC + SDL3. Go down ten levels of generated
labyrinth (rooms joined by a winding maze, the same each time you pass through), take the Dawnblade from the Cinder
Wyrm on level 10, then climb back to the surface with it; the levels on the way back are busier. Monsters get tougher
with depth; weapons and armour are worn at once when better, healing potions are kept (H), and elixirs of might and
vigour work when picked up. Killing earns experience and levels. The map is lit by the hero's torch and remembered as
it's explored; clicking a place walks there. The whole game state is one `Game` struct passed to `inspect(game)`.

```
vizcomp examples\examples.vzp run_emberdeep
vizcomp examples\examples.vzp test_emberdeep              # 3000 levels, then a bot plays it through
vizcomp examples\examples.vzp run_emberdeep -- --demo     # watch that bot play
```

Keys: arrows, WASD or the numpad move and attack, Q/E/Z/C move diagonally, Space waits, Enter takes the stairs,
H drinks a potion, R starts again after the game ends, Escape quits.

### Runtime functions

These are available in every VIZC program without an `extern` declaration. All output goes through
`print` and `string.format`; there are no separate print functions for each type.

| Function | Does |
| --- | --- |
| `print(fmt, args...)` | Print a formatted string, like C++'s `std::format` (see *Formatting* below). `print(s)` with a string variable prints it as is |
| `string.format(fmt, args...)` | The same text as a new `string` |
| `exitProcess(i32)` | Exit immediately with a code |
| `vizc_frame()` | A frame has passed: count every non-zero byte of `heat_map` down by one, and publish the frame's `--profile` times and call counts in `profile_map` and `call_map` (see *Heat map* and *Profiling*; does nothing without `--profile`) |
| `clear_spikes()` | Start `spike_map` again at 0 (see *Profiling*; does nothing without `--profile`) |
| `timer_now()` | The high-resolution performance counter (`QueryPerformanceCounter`), as an `i64` number of ticks |
| `timer_ticks_per_second()` | How many `timer_now()` ticks make a second (`QueryPerformanceFrequency`), as an `i64` |
| `heapAllocations()` | Number of heap blocks (string, array and hashtable buffers and lambda captures) currently allocated (returns `i32`; `0` when all are freed) |
| `file_...`, `dir_...`, `pipe_...` | Files, folders and named pipes (see *Filesystem* below) |
| `inspect(x)`, `uninspect(x)` | Watch a value in the live inspector, or stop (see [Live inspector](#live-inspector)) |

### Command-line arguments

`main` can take the command line as an `array<string>`:

```c
i32 main(array<string> args)              // or array<string> &args; the same thing
{
    print("program: {}\n", args[0]);
    countup<i> 1..args.size() - 1 { print("arg {}: {}\n", i, args[i]); };
    return 0;
};
```

* `args[0]` is the program as it was started, so `args.size()` is at least 1. The rest are the arguments,
  as UTF-8 strings.
* The command line is split the way the Microsoft C runtime splits it: spaces and tabs separate arguments
  unless they're inside `"double quotes"`, `\"` is a literal quote, backslashes are literal except before a
  quote (where each pair gives one backslash), and `""` inside quotes is a literal quote. `""` alone is an
  empty argument.
* The array is passed by reference and belongs to the runtime. `main` can change it (append, remove, edit
  the strings), and whatever is left is freed after `main` returns, so it never shows as a leak. While
  `main` runs, `heapAllocations()` counts its blocks: one for the array, plus one per non-empty argument.
* `i32 main()` is still fine when a program doesn't need its arguments, and then nothing is built.
* `vizcomp app.vc --run -- one "two words"` passes everything after `--` on to the program.

### Filesystem

These functions and enums are available in every program. They depend on the operating system, so each
system has its own runtime file with the same functions: `runtime\vizrt_fs_win32.c` is the only one so far,
and `runtime\vizrt.c` includes it.

```c
enum file_open_mode  { Read, Create, Append };
enum file_seek_mode  { Start, Current, End };
enum file_error_code { Success, UnknownPath, Failure };
enum dir_entry_type  { File, Folder };

file_error_code file_open(string &path, file_open_mode mode, file &f);
file_error_code file_size(file &f, i64 &size);
file_error_code file_seek(file &f, file_seek_mode mode, i64 offset);
file_error_code file_read(file &f, i64 length, array<u8> &memory, i64 &bytesRead);
file_error_code file_write(file &f, array<u8> &memory);
file_error_code file_close(file &f);
file_error_code fprint(file &f, fmt, args...);   // like print, into the file
file_error_code file_erase(string &path);
file_error_code file_exists(string &path, bool &exists, i64 &size, dir_entry_type &type);

file_error_code dir_open(string &path, dir &folder);
file_error_code dir_getnext(dir &folder, string &name, dir_entry_type &type);
file_error_code dir_close(dir &folder);
```

```c
file f;
if (file_open("notes.txt", file_open_mode.Read, f) == file_error_code.Success)
{
    i64 size;
    file_size(f, size);
    string text;                      // a string is an array<u8>, so file_read can fill it
    i64 got;
    file_read(f, size, text, got);    // text now holds exactly the bytes read
    file_close(f);
};

file log;
file_open("log.txt", file_open_mode.Append, log);
fprint(log, "{} files, {:.1f}% done\n", 12, 37.5);
file_close(log);

dir folder;
string name;
dir_entry_type type;
dir_open(".", folder);
while (dir_getnext(folder, name, type) == file_error_code.Success) { print("{} {}\n", type, name); };
dir_close(folder);
```

* Paths are UTF-8 strings, relative to the working folder or absolute. `\` and `/` both work. A literal or a
  temporary can be passed as the path.
* `UnknownPath` means the path, or a folder on it, doesn't exist or isn't a valid path (an empty path is one).
  `Failure` is anything else, such as a file in use, a missing permission or a file that isn't open.
* `file_open` modes:
  * `Read` opens an existing file for reading.
  * `Create` makes a new file, or empties an existing one, for reading and writing.
  * `Append` opens a file, making it if needed, for reading and writing, starting at its end.
* `file` and `dir` hold the platform's native handle (on Windows a `HANDLE`). They start empty, and
  `f.is_open()` says whether one is open. `file_open` and `dir_open` set it, and leave it empty when they
  fail; `file_close` and `dir_close` empty it again. Close every one you open.
  * They are copied like numbers: a copy refers to the same open file, and closing one doesn't change the
    other, which then holds a closed handle. They can't be compared, printed or used in arithmetic.
  * `fprint(f, fmt, args...)` formats exactly like `print` and writes the text to `f`, and `fprint(f, s)`
    writes a string as it is. It returns a `file_error_code`, which can be ignored.
* `file_read` reads up to `length` bytes (at most 2 GB at a time) from the current position. `memory` is
  resized to the bytes read, which is fewer at the end of the file and 0 after it.
* `file_write` writes all of `memory` at the current position. `file_seek` moves that position `offset` bytes
  from the start, the current position or the end (the offset can be negative).
* `file_exists` gives `Success` with `exists` false when nothing is at the path. Otherwise `type` says
  whether it's a `File` or a `Folder`, and a folder has size 0.
* `dir_getnext` gives the next entry's name (not its full path) and type, in the order the system gives
  them, skipping `.` and `..`. After the last entry it returns `Failure` and an empty name, so a loop can run
  until it doesn't return `Success`. An open `dir` is a heap block until `dir_close` frees it.

#### Named pipes

```c
file_error_code pipe_create(string &name, file &pipe);              // a server end
file_error_code pipe_accept(file &pipe);                            // wait for a client
file_error_code pipe_disconnect(file &pipe);                        // drop it, to accept the next
file_error_code pipe_connect(string &name, i32 ms, file &pipe);     // a client end
file_error_code pipe_read(file &pipe, i64 length, array<u8> &memory, i64 &bytesRead);
file_error_code pipe_available(file &pipe, i64 &bytes);
```

```c
// server (on its own thread)                       // client
file server;                                        file client;
pipe_create("my-app", server);                      pipe_connect("my-app", 1000, client);
pipe_accept(server);                                fprint(client, "hello\n");
array<u8> got;                                      array<u8> reply;
i64 n;                                              i64 n;
pipe_read(server, 4096, got, n);                    pipe_read(client, 4096, reply, n);
fprint(server, "{} bytes\n", n);                    file_close(client);
pipe_disconnect(server);
file_close(server);
```

* A pipe end is a `file`, so `file_write`, `fprint` and `file_close` work on it. Pipes carry bytes, not messages, and
  only between programs on this machine.
* A name without a leading `\\` is put under `\\.\pipe\`: `"my-app"` is `\\.\pipe\my-app`.
  `dir_open("\\\\.\\pipe\\", d)` lists the pipes that exist.
* `pipe_create` makes one server end, which takes one client at a time; create more with the same name to serve
  several clients at once. `pipe_accept` waits until a client connects, and `pipe_disconnect` drops the client so the
  same end can accept the next.
* `pipe_connect` gives `UnknownPath` if there's no such pipe. If every server end has a client, it waits up to `ms`
  milliseconds (`-1`: for ever) for one, then gives `Failure`.
* `pipe_read` waits until at least one byte has arrived, then gives what's there, up to `length` bytes (unlike
  `file_read`, which waits for all of them). It gives `Failure` and no bytes once the other end has closed.
  `pipe_available` says how many bytes are waiting, without waiting.

### Formatting

```
string name = "hello";
i32 value = 127;
print("this is a string {} a 4 digit hex {:04x}  a number {}\n", name, value, value);
string str = string.format("{:>8}|{:<6.2f}|{:#b}", name, 3.14159, 5);   // "   hello|3.14  |0b101"
```

Each `{}` takes the next argument; `{0}`, `{1}` pick one by number (the two styles can't be mixed).
`{{` and `}}` print a brace. After a `:` comes a spec, `[[fill]align][sign][#][0][width][.precision][type]`:

| Part | Meaning |
| --- | --- |
| fill, align | `<` left, `>` right, `^` centre, padded with the fill character (default space). Numbers align right and text left by default. |
| sign | `+` always show a sign, `-` only for negatives (the default), space: a space for positives |
| `#` | Prefix `0x`, `0b` or `0` for hex, binary and octal; keep the `.` in floats |
| `0` | Pad numbers with zeros after the sign and prefix (`{:04x}` gives `007f`) |
| width | Minimum number of characters |
| .precision | Floats: digits after the point (`f`, `e`) or significant digits (`g`). Strings: the most characters to show |
| type | Integers: `d` (default) `x` `X` `b` `B` `o` `c` (a character). Floats: `f` `F` `e` `E` `g` `G`. Strings: `s`. Bools: `s` (default, `true`/`false`) or an integer type (`1`/`0`). Enums: `s` (default, the entry's name) or an integer type (the value) |

* The format string must be a string literal, so vizcomp checks every `{}` against its argument when it
  compiles: a missing argument, a spec that doesn't fit the type, or a value that can't be formatted is
  an error, and an argument nothing uses is a warning. Numbers, bools, strings and enums can be formatted.
* An enum prints the name of its entry, looked up in the reflection data (`Colour.blue` prints `blue`).
  When entries share a value, the first one's name is used; a value no entry has prints as a number.
* `{}` on a float prints up to 6 decimals (`3.141593`, `100.0`, `1.5e+20`), not C++'s
  shortest round-trip form. Fixed notation rounds halves up (`{:.0f}` of 2.5 is `3`), and digits past the
  17th are written as zeros.
* A user function or variable named `print` hides the built-in one.

## The language so far

```c
// Built-in types: i8 u8 i16 u16 i32 u32 i64 u64 f32 f64
u8  myByte  = 10;          // unsigned 8-bit
i32 myInt   = 2031;        // signed 32-bit
u64 myBig   = 0xFFFFFFFFFFFFFFFF;
f32 mySmall = 1.5;         // IEEE single
f64 myFloat = 10239.0;     // IEEE double

// Structs with fields, default values and methods
struct Counter
{
    i32 count = 5;
    u8 steps = 6;

    i32 add(i32 param1, i32 param2)
    {
        return param1 + param2;
    };

    i32 total(i32 test)
    {
        return count + cast<i32>(steps) + test;
    };
};

// Functions
i32 add(i32 a, i32 b) { return a + b; };

i32 main()
{
    Counter counter;
    print("{}", counter.total(10)); // 21
    Counter &ref := counter;   // a reference; ':=' binds or re-points it, '=' copies into it
    return 0;
};

// Windows API functions
extern i32 MulDiv(i32 number, i32 numerator, i32 denominator);

// Strings
void greet()
{
    string name = "James";
    string msg = "hello " + name + "\n";
    print(msg);
};

// Function types and lambdas
function i32 Callback(i32);                  // a type: takes an i32, returns an i32

i32 useIt()
{
    i32 val = 10;
    Callback myCall = [val] (i32 param) { return param + 5 + val; };
    return myCall(5);                        // 20
};
```

* **Semicolons:** every statement and declaration ends with `;`, including structs, methods and
  functions (`};`). Blocks inside a function body (`{ ... }`) don't need one.
* **Types:** `i8 u8 i16 u16 i32 u32 i64 u64` (signed and unsigned integers), `f32 f64` (IEEE floats) and
  `bool` (`true` or `false`, 1 byte).
  Integer arithmetic wraps in the type's own width. `/` and `%` are signed or unsigned to match the type.
* **Operators:** `+ - * / %` and, for integers, `|` `&` `^` `<<` `>>`. Comparisons `== != < > <= >=` give a `bool`;
  both sides must have the same type, and `<` etc. are signed, unsigned or floating to match it (bools only
  compare with `==` and `!=`). `&&` `||` and `!` work on bools, and `&&` `||` only evaluate their right side
  when it decides the result. Precedence follows C: `||` lowest, then `&&`, `|`, `^`, `&`, `== !=`,
  `< > <= >=`, `<< >>`, `+ -`, `* / %`, then unary `-`, `!` and `~`.
  * `value << shift` and `value >> shift` work on every integer type, and the result has `value`'s type.
    `shift` is a `u8` (a literal adapts; cast anything else, as in `x >> cast<u8>(n)`). `>>` copies the sign
    bit for signed types and shifts in zeros for unsigned ones. Shifting by the type's width or more gives
    0, or -1 for a negative signed value shifted right. Literals alone are worked out as `i64`, so
    `u64 big = 1 << 40;` is right.
  * `>>` is two touching `>`, so `array<array<i32,2>>` still closes both types.
  * `~x` flips every bit of an integer (`~cast<u8>(1)` is 254). On a literal alone, write it in the type
    you want: `u32 mask = ~cast<u32>(0);`.
  * Compound assignment `+= -= *= /= <<= >>= |= &= ^=` works on variables, fields, array elements and references.
    `x += v` works like `x = x + v`, so `v` must have `x`'s type (`u8 b; b += cast<u8>(myInt);`), but `x` is
    worked out once: calls and index checks in it run once, so `t.find(h).value += 1;` and `a[next()] += 2;`
    work. `s += x` on a string appends in place, and `s += s` is safe.
* **if:** `if (a > 0) { ... } elif (a == 0) { ... } else { ... };` The `elif` and `else` parts are optional,
  and the whole statement ends with `;`. A condition must be a `bool`, so write `if (x != 0)`, not `if (x)`.
  A function that returns from every branch, including an `else`, needs no `return` after the `if`.
* **Conversions:** there are no implicit conversions. Every conversion is written `cast<T>(value)`, e.g.
  `cast<u8>(x)`, `cast<f64>(n)`, `cast<i32>(u)`; even `u8 → i32` and `f32 → f64` need one. Casts to a smaller
  integer wrap, and float to integer truncates. `bool` converts to and from integers: `cast<i32>(true)` is 1 and
  `cast<bool>(n)` is `n != 0`. Assignments, initialisers, arguments and return values must
  have exactly the target's type, and both sides of an operator must have the same type. The old C-style
  `(u8)x` is an error.
* **Literals:** the one exception. A literal adapts to the type it's used with if its value fits, so
  `u8 b = 10;`, `x += 1` and `myF32 * 2` need no cast, while `u8 b = 256;` is an error. Arithmetic on
  nothing but literals adapts the same way (`u8 m = 0xF0 | 0x0F;`, `f32 t = 1.0 / 3.0;`). On its own an
  integer literal is `i32` if it fits, else `i64`, else `u64`. A float literal never becomes an integer.
* **Variables:** globals must be initialised with constant expressions. Globals and locals without an
  initialiser start at zero, or for a struct, at its fields' default values.
  * Globals can hold strings, dynamic arrays, hashtables and function values, and structs with any of these. Strings,
    arrays, structs and function values can have a starting value, and hashtables start empty:
    ```c
    string gTitle = "Voyager";
    array<string> gModules = { "window", "render" };
    Callback gTwice = [] (i32 x) { return x * 2; };   // it can't capture, but can use other globals
    hashtable<Item> gItems;                            // insert items in code
    ```
  * A starting value is part of the program's data, so nothing runs before `main` and no memory is allocated until
    the global grows. What a global holds isn't freed when `main` returns (Windows frees it with the program), so
    `heapAllocations()` counts it until you empty the global.
  * Globals aren't locked: guard one that several threads use with a `mutex`. A `thread` can't be a global.
* **Structs:** inside a method, a bare field or method name refers to the current object;
  `this.field` also works. Structs can nest, be copied (`Counter b = a;`) and be globals.
  Fields can have constant default values (`i32 count = 5;`). Struct and static array fields take a list of constants
  (`Colour tint = { 1.0, 1.0, 1.0 };`), unless they hold something that owns memory, such as a string.
  * `{ ... }` fills a struct's fields in order, and any left out keep their defaults:
    `Item item1 = { "Dog", 5 };`, `item1 = { "Cat" };`. Lists nest for struct and array fields
    (`Person p = { { "Ada", "Lovelace" }, 36 };`), and work as array elements and as the value of
    `append`, `insert` and a hashtable's `insert`. A global struct takes a list of constants (and strings).
  * Fields can be strings, dynamic arrays and hashtables. A struct holding any of them (in a field, a nested struct
    or a static array) owns them: copying the struct copies them, and they're freed with the struct, including when
    the struct is an array element or hashtable item. They start empty and can't have a default yet.
    A struct can hold an array or hashtable of its own type (`struct Node { i32 value; array<Node> children; };`).
    A struct that owns memory can be a global or a lambda capture.
* **Operators on structs:** any struct or union can have operators. Each is a function declared outside the struct,
  named `operator` and the symbol, with every operand as a parameter:
  ```c
  struct vec3 { f32 x; f32 y; f32 z; };
  vec3 operator+(vec3 &a, vec3 &b) { return { a.x + b.x, a.y + b.y, a.z + b.z }; };
  vec3 operator*(vec3 &v, f32 s) { return { v.x * s, v.y * s, v.z * s }; };
  vec3 operator*(f32 s, vec3 &v) { return v * s; };
  vec3 operator-(vec3 &v) { return { -v.x, -v.y, -v.z }; };

  vec3 p = a + b * 2.0;
  p += -a;                                        // uses operator+
  ```
  * The operators are `+ - * / % & | ^ << >> == != < > <= >=`, `-` and `~` with one operand, and `[]`. The comparisons
    return `bool`. `&&`, `||`, `!` and `=` can't be declared.
  * One operator can be declared many times, for different operand types, and the types written pick which one runs. At
    least one operand must be a struct or union, and it can be one from another file or a C library. A literal adapts when
    only one operator takes a number there (`v * 2`).
  * `a += b` is `a = a + b`, with `a` worked out once, and so are the other compound assignments. `a != b` is
    `!(a == b)` unless `operator!=` is declared.
  * Operands can be taken by reference or by value. An operator's reference parameter also takes a temporary, as in
    `(a + b) * c`, and what a temporary owns is freed after the call. Other functions' reference parameters need a
    variable, so take structs by value there to pass `a + b`.
  * `f32 &operator[](vec3 &v, i32 i) { ... };` returns a reference, so `v[1] = 3.0;` works. An operator that returns
    a reference can't be given a temporary.
  * C sees them as `operator_add_vec3_vec3` and so on.
* **Unions:** `union Name { ... };` is written like a struct, but every field starts at the same place
  (offset 0), so writing one field changes what the others read. Its size is its largest field's, rounded
  up to its strictest alignment, as a C union's is, so it can match a C union in a struct or `extern` call.
  ```
  union Bits { f32 f; u32 u; array<u8, 4> bytes; };
  Bits b;            // starts with every byte 0
  b.f = 1.0;
  print("{:x}", b.u); // 3f800000
  ```
  * A union holds plain data: numbers, bools, enums, `rawptr`s, static arrays and structs of those (and
    other unions). Nothing records which field is in use, so it can't hold anything that owns memory
    (strings, dynamic arrays, hashtables, function values, `pointer`s), since copying or freeing it
    wouldn't know what to do.
  * Its fields have no defaults: a union starts zeroed. `{ v }` sets the first field (`Bits c = { 2.0 };`).
    A global union starts zeroed and can't take a `{ ... }` list with values.
  * Otherwise it works like a struct: methods, copies (every byte), fields of structs, array elements,
    references and reflection, where `Bits.reflect.type` is `ReflectionType.union` and every member's
    offset is 0. To know which field is in use, keep a tag next to it yourself:
    `struct Value { Kind kind; Payload data; };`.
* **References:** `Counter &ref := counter1;` or `i32 &r := x;` gives another name for an existing object.
  `:=` is the only way to bind a reference, and it can re-point one later: `ref := counter2;`.
  `=` always copies a value into the object the reference points at, so `ref = counter2;` copies `counter2` into
  whatever `ref` refers to. A reference binds to a variable, field, `this` or another reference of exactly
  its type (no conversions).
  * A reference declared without `:=` (`i32 &r;`) is empty: its pointer is 0. `r.valid` is `true` once it
    refers to something. In a debug build (`--debug`), every use of a reference is checked, and using an
    empty one prints `vizc: empty reference 'r' used at file.vc(line,col)` and exits with code 3. Binding
    (`:=`), passing one on to a reference parameter and `.valid` aren't uses. A release build (the default)
    doesn't check, so using an empty reference crashes, like a null pointer in C. An empty reference can be passed to a
    reference parameter, which can test it the same way. A field can't be called `valid`.
  * `r := nullptr;` empties a reference (`T &r := nullptr;` declares an empty one), and passing `nullptr` to a `T&`
    parameter gives the function an empty reference, so a C function's optional pointer can be a reference
    (`SDL_FRect &srcrect`, then `nullptr` for none). `r = nullptr;` is an error, since `=` writes through a
    reference: bind with `:=`. A reference is tested with `r.valid`, not compared with `nullptr`.

  Parameters can be references (`void bump(Counter &c)`), and arguments bind to them automatically. A global
  reference must refer to a global.
  * **Reference fields:** `struct Node { i32 value; Node &next; };`. A reference field is an address: it starts
    empty, is bound with `:=` (`n.next := other;`, `n.next := nullptr;`) and is tested with `n.next.valid`. `=`
    writes through it, as with any reference. In a `{ ... }` list its item is bound (`Node n = { 1, other };`).
    Copying the struct copies the address, and nothing the field refers to is cloned or freed with the struct, so a
    struct can refer to its own type. A union can have reference fields (they're plain data). A field can't have a
    default; it starts empty.
  * **Reference returns:** `Node &find(i32 v) { ... return n; };` returns a reference, which can be bound
    (`Node &r := list.find(2);`), used directly (`list.find(3).value = 30;`, `total() += 2;`) or tested
    (`list.find(9).valid`). `return nullptr;` returns an empty one. It can't refer to a local or a by-value
    parameter (or part of one), which are freed on return: return a global, a field of `this`, a reference
    parameter's object, something reached through a reference, or a new object. Function types can return
    references too (`function Node &Getter();`).
* **new and delete:** `new T` makes an object of any type on the heap, starting at T's default value (zeroed, with
  field defaults); `new T { ... }` fills it from a list. It can only be bound: to a reference
  (`Node &n := new Node { 1, "one" };`, `array<i32> &a := new array<i32>;`), a reference field, a `pointer`
  (`pointer p := new Node;`), a `T&` parameter or a returned reference. `new T;` on its own, `i32 x = new i32;`
  and `print("{}", new i32)` are errors.
  * `delete r;` takes a reference variable, a reference field (`delete n.next;`) or a `pointer`. It frees
    what the object owns (strings, arrays, ...), then the object, then empties `r`. Through a pointer it frees
    by the type the pointer records (with that `reflect_type`'s own drop function, so a pointer made in another
    file of the program is freed right too). Deleting an empty one does nothing. Other references to the object are
    not emptied, so don't use them afterwards.
  * **new(type)** makes an object of a type that's only known when the program runs, from its `reflect_type&`, and
    gives a `pointer` to it. It starts at the type's default value, like `new T`, and `delete p;` frees it:
    ```c
    reflect_type &t := find_struct(name);  // e.g. a struct named in a data file, found in reflect_types()
    pointer p := new(t);                   // a t, with its field defaults
    UBO_Material &u := p;                  // checked as with any pointer: empty if t isn't UBO_Material
    delete p;
    ```
    * It can only be bound to a pointer (`pointer p := new(t);`, `h.values := new(t);`). Binding it straight to a
      reference is an error, as the object would be lost when the type didn't match.
    * `type` can be any `reflect_type&` the program has: `MyStruct.reflect`, `x.reflect`, `m.type`, `p.type`, an item
      of `reflect_types()`. An empty one, `void`, a function type, the reflection structs and `globals` can't be made,
      and give an empty pointer.
    * With `--debug` it gets the same header as `new T`, and the leak report names it by its type:
      `vizc: leaked Block made with new(type) at file.vc(line,col)`. `tests/run/new_type.vc` uses it.
  * Release builds do only that. Debug builds (`--debug`) put a header before each new object: `delete`
    of an object already deleted, or of one `new` didn't make (a local, a field), prints
    `vizc: delete at file.vc(line,col): ...` and exits with code 3; deleted memory is filled with `0xDD`; and
    when `main` returns, each object never deleted is listed as
    `vizc: leaked Node made with new at file.vc(line,col)`. `heapAllocations()` counts new objects too.
    `tests/run/new_delete.vc` builds a linked list and a tree.
* **Structs by value:** structs and unions can be passed and returned by value. A parameter without `&`
  (`f32 length(Vec2 v)`) gets its own copy,
  which it can change without touching the caller's. The argument can be a variable, a reference, a field, a call's
  result or a `{ ... }` list (`length({ 3.0, 4.0 })`). A struct that owns memory (a string field) is cloned for
  the call and freed when the function returns.
  * A function, method or lambda can return a struct: `Vec2 scaled(f32 k) { return { x * k, y * k }; };`. The
    result can initialise a variable, be assigned, be passed on as an argument, be returned again, or be used
    directly: `make().x`, `a.scaled(2.0).plus(b)`. It's built straight in its destination, so nothing is copied
    twice. `return v;` of a local (or a by-value parameter) moves it out rather than cloning what it owns;
    returning a global, a capture or a reference's object clones it. A result that's not used is freed at once.
  * Every function, method, lambda and `extern` passes and returns structs the way C does on Windows x64: one of
    1, 2, 4 or 8 bytes in an integer register (floats too); any other size is passed as a pointer to a copy the
    caller made, and returned through a hidden pointer to the caller's slot (`sret`, the first argument, before a
    method's `this`). So C functions that take or return a struct by value can be declared and called directly
    (`SDL_Color`, `POINT`), and C can call VIZC functions that do.
  * An `extern` can only take or return plain-data structs by value: one holding a string (or anything else VIZC
    frees) is an error, since C can't copy, make or free it. Pass it by reference instead.
  * Strings, arrays, hashtables and function values are returned by value too (below), but are passed by reference.
* **Returning strings, arrays, hashtables and function values:** a function, method, operator or lambda can return
  any of these by value, or a struct that holds them:
  ```c
  string label(i32 n) { return string.format("item {}", n); };
  array<i32> primes() { return { 2, 3, 5 }; };
  Op adder(i32 k) { return [k] (i32 x) { return x + k; }; };   // function i32 Op(i32 x);

  string s = label(1) + ", " + label(2);
  print("{} {} {}\n", label(3), primes()[1], adder(3)(4));     // item 3 3 7
  iterate<i, p> primes() { print("{} ", p); };
  ```
  * The result is built straight in the variable, field or element it's for. `return v;` of a local moves it out;
    returning a global, a field or a reference's object copies it.
  * A result can be used in place: its fields, elements and methods (`make().items[0].name`, `names().size()`,
    `table().find(h)`), `iterate`, and a reference parameter of its own type (`total(primes())`). It's freed when
    the statement ends, at the end of the loop for `iterate`, or once a condition has been worked out. A result
    that's not used is freed at once.
  * A result can't be changed in place (`names().append("x")`), and `.cstr()` needs a variable. Binding a reference
    or pointer to part of one (`Item &r := make().first();`) is an error, as it's about to be freed: store the
    result in a variable first. The compiler can't tell when a function returns a reference to a temporary it was
    passed (`string &r := longer("a" + b, c);`), so use such a reference only in the same statement.
  * Static arrays (`array<T,N>`) can't be returned; return a struct with one in it. An `extern` can't return any of
    these, as C can't make what VIZC frees.
* **Pointers:** a `pointer` is like a reference that can point at an object of any type, and remembers which
  type it is.
  ```c
  i32 count = 41;
  Item dog = { "Dog", 5 };
  pointer p;                     // empty: p.valid is false
  p := count;                    // := points it at any variable, field, element or reference's object
  print("{}\n", p.type.name);    // i32
  i32 &n := p;                   // checked when it runs: n refers to count, since p points at an i32
  p := dog;
  Item &it := p;                 // it refers to dog
  i32 &m := p;                   // p points at an Item, not an i32, so m is empty (m.valid is false)
  ```
  * A pointer is 16 bytes: bytes 0..7 the address of the object (0 when empty), and 8..15 the address of the
    `reflect_type` of the object's type.
  * `p.valid` is `true` if it points at something, and `p.type` is that object's `reflect_type&` (empty when
    `p` is empty), so `p.type.name`, `p.type.type` (a `ReflectionType`) and the rest are available.
  * Binding a reference to a pointer (`T &r := p;`, `r := p;`, or passing `p` to a `T&` parameter) checks the
    type when it runs: the reference refers to p's object if p points at a `T`, and is empty otherwise.
    Test it with `.valid`; a debug build reports a use of the empty reference by name.
  * `q = p;`, `pointer q = p;` and `q := p;` copy a pointer. Pointing at an empty reference gives an empty
    pointer. `=` can't put anything else in a pointer, and a pointer can't point at a temporary value or
    part of the reflection data.
  * Pointers can be locals, struct fields, array elements, hashtable items, lambda captures and parameters, and
    `p := x;` also works on a pointer field or element (`h.target := dog;`). A global pointer starts empty.
  * Like a reference, a pointer doesn't keep its object alive: don't use it after the object's block ends,
    or after the array or hashtable holding the object grows or removes it.
  * **Fields and items through a pointer:** `p.member(i)` is a pointer to field `i` of p's struct or union, in the order
    `p.type.members` lists them, typed as that field. A reference field gives the object it refers to. `p.item(i)` is a
    pointer to item `i` of p's static or dynamic array, typed as its items. Either one is empty if p is empty, isn't a
    struct (or an array), or has no such field or item, so they're safe to use with indexes from reflection or a file:
    ```c
    pointer p := new(t);
    iterate<i, m&> t.members
    {
        f32 &f := p.member(i);         // empty unless field i is an f32
        if (f.valid) { f = 1.0; };
    };
    i32 &third := p.member(2).item(3); // item 3 of field 2, if it's an array of i32s with 4 or more items
    ```
    Together with `new(type)` they let a program fill in an object of any struct without a `rawptr`.
* **Interfaces:** an `interface` is a named set of method signatures. A struct implements one by listing it after its
  name, and an interface value refers to any object whose struct does, calling its methods through a table
  (a vtable). Structs keep their own layout: nothing is added to them.
  ```c
  interface Shape
  {
      f32 area();
      void grow(f32 by);
  };

  struct Circle : Shape            // a struct lists the interfaces it implements (any number: Shape, Named)
  {
      f32 r = 1.0;
      f32 area() { return 3.0 * r * r; };
      void grow(f32 by) { r += by; };
  };

  void report(Shape s) { print("{} has area {}\n", s.type.name, s.area()); };

  Circle c = { 2.0 };
  Shape s := c;                    // := binds: s refers to c (nothing is copied)
  s.grow(1.0);                     // calls Circle.grow on c
  report(c);                       // "Circle has area 27": a Circle binds to a Shape parameter
  Circle &back := s;               // checked when it runs: empty if s doesn't refer to a Circle
  pointer p := s;                  // the object, typed as Circle
  array<Shape> list;
  list.append(c);                  // elements, fields and hashtable items bind the same way
  Shape h := new Circle { 1.0 };
  delete h;                        // frees the object (and what it owns) through its vtable
  ```
  * `interface Name { ... };` holds method signatures only: no fields and no bodies. A method can't be called
    `reflect`, `valid` or `type`.
  * `struct Circle : Shape, Named { ... };` promises the methods. The compiler checks them there: each must have
    exactly the interface's signature (the same parameter and return types, and the same `&`s). There's no
    inheritance: nothing else comes from the interface.
  * An interface value is 16 bytes, like a `pointer`: the object's address (0 when empty) and the address of the
    vtable for its struct. A vtable holds the struct's `reflect_type`, its drop function, and the struct's method for
    each of the interface's methods, so a call is one load and an indirect call to the struct's own method (which is
    what the heat map and profiler count).
  * `Shape s := x;` (and `s := x;` on a variable, field or element) binds s to x, a variable, field, element,
    reference's object, `this` or `new` object whose struct lists `Shape`. `Shape s = x;` with a struct is an error:
    an interface value refers to its object rather than copying it. `t = s;`, `t := s;` and `Shape t = s;` copy
    another `Shape`, and `s := nullptr;` empties one.
  * A struct passed as a `Shape` argument, appended or inserted into an `array<Shape>` or `hashtable<Shape>`, listed
    in a `{ ... }` for a `Shape` field or element, or returned from a `Shape` function binds the same way. It can't
    be a temporary.
  * `s.valid` is `true` if it refers to something, `s.type` is its object's `reflect_type&` (`Circle`; empty when
    `s` is), and `s.reflect` is `Shape`'s own (`ReflectionType.interface`, with its methods).
  * `Circle &c := s;` is checked when it runs, like a reference bound to a `pointer`: c refers to s's object if it's
    a `Circle`, and is empty otherwise. `pointer p := s;` points at the object, typed as its struct. To go from one
    interface to another, go through the struct: `Circle &c := s; Named n := c;`.
  * `delete s;` frees a `new` object through an interface value and empties it.
  * Interface values can be locals, parameters, return values, struct fields, array elements, hashtable items,
    lambda captures and globals (which start empty). Like a reference, one doesn't keep its object alive.
  * Each file has its own vtables and reflection data, so a downcast or `s.type` check is reliable within one file of
    a multi-file program; calls through an interface work across files.
* **Volatile:** `volatile u8 &border := cast<rawptr>(0xD020);` makes every read and write of `border` happen, in the order
  written. Otherwise the optimiser drops a write that the next one replaces, and reads once what a loop waits on. It's for
  hardware registers and other memory that something outside the program reads or changes, not for sharing between threads
  (use `atomic<T>`).
  * It goes on variables, globals, fields, parameters and references to numbers, bools, enums, rawptrs, and static arrays
    and structs of them. What's reached through a volatile struct or array is volatile too.
  * Reading one gives an ordinary value. A reference to something volatile has to be `volatile T &`, which can also refer to
    something that isn't.
  * A whole volatile array or struct can't be copied, assigned or iterated: use its elements or fields.
  * A global reference can be bound to a constant address: `volatile u8 &border := cast<rawptr>(0xD020);`.
* **Raw C pointers:** a `rawptr` is a plain 8-byte C pointer (`void*`), for passing pointers to and from
  `extern` functions such as `HeapAlloc`, `SDL_CreateWindow` or `GetModuleHandleA`.
  ```c
  extern rawptr GetProcessHeap();
  extern rawptr HeapAlloc(rawptr heap, u32 flags, u64 bytes);
  rawptr heap = GetProcessHeap();
  rawptr mem = HeapAlloc(heap, 8, 64);
  if (mem.valid) { print("{}\n", mem); };   // the address in hex, e.g. 0x1a2b3c0
  ```
  * It starts null (0). `p.valid` is `true` when it isn't null.
  * `p := x;` stores the address of a variable, field, element or the object a reference refers to, with
    no type attached (`p := q;` with another rawptr copies it). A temporary has no address, so `p := 5;` is an error.
  * `T &r := p;` (or passing `p` to a `T&` parameter) makes a reference to whatever is at p's address.
    **This isn't checked**: unlike `pointer`, a rawptr doesn't know what it points at, so a wrong type reads
    or writes the wrong bytes, as a C cast would. A null rawptr gives an empty reference (`r.valid` is
    `false`, and a debug build reports a use of it).
    Don't use one to write over an array's or string's own size or address: optimised builds assume that writing
    a number never changes those, and may go on using the old ones.
    ```c
    i64 some_value = 64;
    rawptr ptr := some_value;
    i64 &some_int := ptr;          // refers to some_value
    ```
  * `=` copies one, and `==` and `!=` compare two. Nothing else works on it: no arithmetic, no `<`.
  * `cast<u64>(p)` and `cast<i64>(p)` give the address as a number, and `cast<rawptr>(n)` turns an `i64`,
    `u64` or integer literal back into one (`cast<rawptr>(0)` is null). A literal never converts on its
    own, so `rawptr p = 0;` is an error.
  * `nullptr` is the null rawptr: `rawptr p = nullptr;`, `p == nullptr`, `SDL_CreateRenderer(window, nullptr)`.
    It also works for every `rawptr` typedef (`SDL_Window w = nullptr;`), as a constant global initialiser, and as
    an empty `pointer` (`p = nullptr;` or `p := nullptr;`). It never becomes a number or a bool
    (`i32 x = nullptr;` and `if (nullptr)` are errors), and on its own (`print("{}", nullptr)`) it's a rawptr.
  * `print("{}", p)` prints the address in hex with `0x`; an integer spec such as `{:x}` or `{:d}` prints it
    like a `u64`.
  * It can be a local, global, struct field (laid out like a C pointer), array element, hashtable item,
    lambda capture, parameter (by value or `rawptr &p`) and return value.
* **Typedefs:** `typedef Name : Base;` (at the top level, in any order, and through `import`) makes a new type that
  works like `Base`, an integer, float or `rawptr` type, but is a type of its own. It has Base's size, alignment and
  C calling convention, so `extern`s can use it exactly as C does.
  ```c
  typedef SDL_Window : rawptr;        // SDL_Window*: an opaque handle
  typedef SDL_Renderer : rawptr;
  typedef SDL_WindowID : u32;
  extern void SDL_DestroyRenderer(SDL_Renderer renderer);
  SDL_Window window = SDL_CreateWindow(title.cstr(), 800, 600, flags);
  SDL_DestroyRenderer(window);        // error: cannot convert SDL_Window to SDL_Renderer in argument 1 ...
  ```
  * It never mixes with its base type or another typedef without a cast, in either direction:
    `cast<rawptr>(window)`, `cast<SDL_Window>(p)`, `cast<u32>(id)`, `cast<SDL_WindowID>(n)`. A literal still
    adapts to a numeric typedef (`id + 1`, `WindowID first = 1;`).
  * A `rawptr` typedef is a handle: it starts null, and keeps `=`, `==` and `!=` with its own type, `.valid`,
    printing and `cast<u64>`. It can't be read through (`T &r := handle;` is an error) or pointed at a VIZC object
    with `:=`; handles come from C, and `cast<Handle>(p)` makes one from a `rawptr`.
  * A numeric typedef keeps its base type's arithmetic and comparisons, between values of the same typedef.
  * Reflection gives the typedef's own name with its base type's kind and size: `SDL_WindowID.reflect.type` is
    `ReflectionType.u32`, and its `name` is `SDL_WindowID`.
* **Arrays:** `array<T,N>` is a static array, `array<T>` a dynamic one.
  ```c
  array<i32,2> range = { 2, 5 };
  array<array<i32,3>,2> arr2d = { { 1, 2, 3 }, { 4, 5, 6 } };
  array<i32> dynamic_range = { 2, 5, 6, 7 };
  i32 last = dynamic_range[dynamic_range.size() - 1];
  ```
  * A static array is just N packed elements, laid out like a C array. Its `{ ... }` list must have exactly N
    values; without one it starts zeroed (or at its struct elements' field defaults). `a.size()` is the constant N.
  * A dynamic array is 16 bytes: bytes 0..3 the size, 4..7 the capacity, 8..15 a pointer to a heap buffer of
    packed elements. A list sets size and capacity to its length; `{}` or no initialiser is empty, with no
    buffer. `a.size()` and `a.capacity()` give `i32`s.
  * Containers (arrays, hashtables and strings) have methods, not properties, so sizes always take `()`:
    `a.size()`, never `a.size`. Writing `a.size` is an error that says to add `()`. A static array has
    `size()` and `sort(less)` only.
    Built-in method names put `_` between words: `set_size`, `set_capacity`, `remove_unordered`, `ends_with`.
  * `a[i]` reads and writes elements, with any integer index. Every index is checked: a constant index into
    a static array at compile time, anything else when it runs, which reports the index and size and exits
    with code 3.
  * Dynamic arrays have methods (counts and indexes are `i32`):

    | Method | Does |
    | --- | --- |
    | `a.append(v)` | Adds `v` at the end. A full array first doubles its capacity, to at least 4. |
    | `a.insert(i, v)` | Inserts `v` at index `i` (0 to `a.size()`), shifting the elements from `i` up by one. Grows like `append`. |
    | `a.set_size(n)` | Sets the size to `n`. New elements are zeroed; past the capacity, the capacity grows to exactly `n`. |
    | `a.set_capacity(n)` | Moves the elements to a new buffer of exactly `n` elements and frees the old one. If the size is above `n`, it's cut to `n`. |
    | `a.remove(i)` | Removes element `i` and moves the elements above it down by one, keeping their order. |
    | `a.remove_unordered(i)` | Removes element `i` and moves the last element into its place. Quicker, but the order changes. |
    | `a.clear()` | Sets the size to 0 and keeps the capacity and buffer. |
    | `a.free()` | Sets size and capacity to 0 and frees the buffer. |
    | `a.sort(less)` | Sorts the elements so that `less(x, y)` is `false` for every later `x` and earlier `y`. Equal elements keep their order. Works on static arrays and strings too. |

    `a.append(a[0])` is safe: the value is read before the buffer can move. An `insert` index outside 0 to
    `a.size()`, a `remove` or `remove_unordered` index outside 0 to `a.size() - 1`, or a negative `set_size`/`set_capacity`, reports it and exits with code 3.
  * `a.sort(less)` takes a lambda or a function value that compares two elements and returns `bool`: `true`
    when its first argument belongs before its second. It takes them as `(T &a, T &b)` or `(T a, T b)`, where
    `T` is the element type; elements that own memory (strings, dynamic arrays, structs holding them) must
    be taken by reference. A lambda passed straight in needs no function type of its own:
    ```
    array<i32> v = { 5, 3, 9, 1 };
    v.sort([] (i32 a, i32 b) { return a < b; });             // 1 3 5 9
    v.sort([] (i32 a, i32 b) { return a > b; });             // 9 5 3 1

    function bool PersonLess(Person &a, Person &b);
    PersonLess byAge = [] (Person &a, Person &b) { return a.age < b.age; };
    people.sort(byAge);                                         // a function value in a variable or field

    string s = "sorting";
    s.sort([] (u8 a, u8 b) { return a < b; });               // "ginorst": a string sorts its bytes
    ```
    The sort is a stable merge sort (`n log n` comparisons; runs of 16 are insertion sorted first). It moves
    elements as bytes without copying them, and uses a scratch buffer of `a.size()` elements that it frees
    before returning. `less` should be a strict ordering (`a < b`, never `a <= b`) for equal elements to keep
    their order; any other answer still leaves every element in the array, just in an unspecified order.
  * `iterate` loops over every element of a static or dynamic array, in order:
    ```
    iterate<index, item> myArray  { print("{}:{}\n", index, item); };
    iterate<index, item&> myArray { item = item * 2; };   // item& refers to the element itself
    ```
    The names are yours to choose. The first is always the index, an `i32` from 0 to `a.size() - 1`, and
    the second is the item: a copy of the element, or with `&` a reference to it. Both belong to the loop
    and end with it. Changing `index`, or a copied `item`, doesn't change the array or which element comes
    next. The array can be a variable, reference, field or element (`iterate<c, cell> grid[1] { ... };`),
    and is looked up once. A dynamic array's size is read again before each pass, so clearing it inside
    the loop ends the loop, and appending inside it makes the loop run longer. After the body resizes the
    array, an `item&` from that pass may point at the old buffer, so don't use it again in that pass.
  * `iterate myArray visit;` calls a function value once for each element, as `visit(index, item)`: the
    same order as the block form, `iterate<index, item>`.
    ```
    function void Visitor(i32, i32 &);
    Visitor visit = [a] (i32 index, i32 &item) { print("{}:{}\n", index, item); };
    iterate myArray visit;
    ```
    The function type must take `(i32 index, T &item)`, where `T` is the array's element type, to change
    the elements, or `(i32 index, T item)` to get copies. Any return value is ignored. The function value
    can be a variable or a reference (such as a `Visitor &visit` parameter).
  * Copies are independent: `b = a;` copies a static array's elements and duplicates a dynamic array's
    buffer. Assigning a list replaces the contents. Dynamic arrays free their buffer when their block ends
    or their function returns, like strings, and `heapAllocations()` counts their buffers.
  * Elements can be numbers, bools, strings, structs or static arrays. Elements that hold strings are
    copied with the array and freed when they're removed (`set_size`, `set_capacity`, `clear`, `free`) or when
    the array is. Static arrays can be locals, globals (with a list of constants or strings), struct
    fields, lambda captures and reference parameters. Dynamic arrays can be locals, globals, struct fields,
    lambda captures, references and reference parameters (`array<i32> &values`).
* **Hashtables:** `hashtable<T>` holds items keyed by an `i64` hash, in no particular order.
  `hashtable<T&>` holds references to existing objects instead.
  ```c
  hashtable<Item> itemset;
  Item item1 = { "Dog", 5 };
  itemset.insert(item1.name.hash(), item1);       // a copy of item1
  itemset.insert("Cat".hash(), { "Cat", 9 });
  Item &dog := itemset.find("Dog".hash());        // empty if the hash isn't there
  if (dog.valid) { print("{} {}\n", dog.name, dog.value); };
  iterate<i, it&> itemset { it.value += 1; };   // every item; i counts 0..size-1
  ```
  * Methods (hashes are `i64`):
    * `insert(hash, item)` adds the item, or replaces the item already there with that hash: each hash is
      in the table at most once. When the table would be more than 3/4 full, its capacity doubles (from 8).
    * `find(hash)` is a reference to the item, empty if the hash isn't there. Bind it (`Item &r := t.find(h);`),
      test it with `.valid`, or use it directly (`t.find(h).value = 3;`). In a debug build, using an empty one
      reports `vizc: empty reference 'find(...)'` and exits with code 3; a release build crashes.
    * `contains(hash)` and `remove(hash)` give a `bool` (`remove` is `true` if it removed something).
    * `clear()` removes every item and keeps the capacity, and `free()` also frees the buffer.
    * `size()` (the number of items) and `capacity()` (the number of slots) give `i32`s.
  * `iterate<index, item> table { ... };` and `iterate table fn;` visit every item, as with arrays. Inserting or
    removing items inside the loop is safe, but the loop may then see some items twice or miss some.
  * Items can be numbers, bools, enums, strings, structs or static arrays. A `hashtable<T&>`'s `insert` takes a
    variable, field or element to refer to, and `find` gives the object it refers to.
  * Copies are independent (`hashtable<Item> b = a;` copies every item), and a table is freed when its block
    ends, like a dynamic array. Hashtables can be locals, globals, struct fields, references and
    reference parameters (`hashtable<Item> &table`).
  * A hashtable is 16 bytes like a dynamic array: the size, the capacity and a pointer to `capacity` slots,
    each holding the hash, a used flag and the item. Slots are found by linear probing, and removing an item
    moves the ones after it back, so there are no tombstones.
* **Enums:** a named set of values, stored as an integer type: `i32` unless the enum names another one.
  ```
  enum MyEnum
  {
      entry1,          // 0
      entry2,          // 1
      entry3 = entry2  // 1
  };
  MyEnum e = MyEnum.entry2;

  enum WindowFlags : u64 { none = 0, fullscreen = 0x1, hidden = 0x8, resizable = 0x20 };
  WindowFlags f = WindowFlags.resizable | WindowFlags.hidden;
  f &= ~WindowFlags.hidden;
  if (cast<bool>(f & WindowFlags.resizable)) { ... };
  ```
  * `enum Name : T { ... }` stores the enum as `T`, any of `i8 u8 i16 u16 i32 u32 i64 u64`: its size,
    alignment and C layout are `T`'s, so it can match a C enum or flags type in a struct or an `extern`
    function. Without `: T` an enum is an `i32`.
  * Entries count up from 0, and after an `= value` they count up from that value. A value can use
    integer literals, earlier entries by their bare name, and arithmetic (`blue = green * 4`,
    `all = read | write`). It must fit in the enum's type. A trailing `,` after the last entry is allowed.
  * Write an entry as `MyEnum.entry2`. `MyEnum.count` is the number of entries (an `i32`) and `MyEnum.max`
    the largest entry value (the enum's type, e.g. a `u8` for `enum E : u8`), both constants. They can also size a static array:
    `array<i32, MyEnum.count> perEntry;`. Entries can't be called `count` or `max`.
  * An enum is its own type: there are no implicit conversions, not even from literals. Use
    `cast<i32>(e)` and `cast<MyEnum>(n)`. A cast from an integer isn't checked against the entries.
    `cast<bool>(e)` is `true` when any bit is set, which tests flags: `cast<bool>(f & Flags.read)`.
  * Enums can be compared with `== != < > <= >=` against the same enum, and combined as bit flags:
    `a | b`, `a & b`, `a ^ b` (both sides the same enum) and `~a` give the same enum, and `|= &= ^=` work
    too. They can't be used in arithmetic (`+ - * /`) without a cast.
  * `print` shows an enum by its entry's name, or as a number when no entry has that value (as with
    combined flags); `{:d}` or `{:x}` always shows the number.
  * `MyEnum.from_string(text, value)` goes the other way: if `text` is exactly an entry's name (case matters), it sets
    `value`, a `MyEnum` variable, field, element or reference, and gives `true`. Otherwise it gives `false` and leaves
    `value` as it was:
    ```
    MyEnum e;
    if (!MyEnum.from_string(word, e)) { print("unknown entry '{}'\n", word); };
    ```
    They work as variables, parameters, return values, struct fields (with defaults), globals and
    array elements. One that isn't initialised starts at 0, even if no entry is 0.
* **Reflection:** `x.reflect` gives the `reflect_type` of x's type, and so does `MyStruct.reflect` (for
  any struct, interface, enum or function type name). The expression isn't evaluated, so `arr[100].reflect` is fine.
  Every type the compiler knows has a unique `i32` id, and the compiler builds the data as constants:
  ```
  enum ReflectionType { i8, i16, i32, f32, f64, struct, enum, string, array, function,
                        u8, u16, u32, i64, u64, bool, dynarray, void, hashtable, pointer, file, dir,
                          rawptr, union, atomic, atomic_flag, mutex, semaphore, thread, interface };

  struct reflect_member     { string name; reflect_type &type; i32 offset; bool isRef; };   // offset in bytes;
                                                       // isRef: a reference field (8 bytes: the address), type is its target's
  struct reflect_enum_entry { string name; i64 value; };   // value: any enum type's value fits
  struct reflect_param      { string name; reflect_type &type; bool isRef; };   // name is "" if unnamed
  struct reflect_method     { string name; i32 id; reflect_type &returnType; bool returnsRef;
                              array<reflect_param> params;      // id: heat_map/profile_map index with --profile, else -1
                              string file; i32 line; };         // where it's declared: the source's full path, and the line

  struct reflect_type
  {
      i32 id;
      string name;                   // "Particle", "u8", "array<i32,4>", ...
      ReflectionType type;
      i32 size;                      // bytes
      i32 count;                     // static arrays: the element count; otherwise 0
      reflect_type &itemType;        // arrays and hashtables: the item type; atomic<T>: T; otherwise empty (.valid is false)
      array<reflect_member> members; // structs: their fields, in order
      array<reflect_enum_entry> entries; // enums: their entries, in order
      reflect_type &returnType;      // function types: the return type (void too); otherwise empty
      array<reflect_param> params;   // function types: the parameters, in order
      bool itemIsRef;                // hashtable<T&>: the items are references
      array<reflect_method> methods; // structs and interfaces: their methods, in order (an interface's have id -1);
                                     // globals: the functions
  };

  Particle p;
  reflect_type &t := p.reflect;
  iterate<i, m&> t.members { print("{}: {}\n", m.name, m.type.name); };
  if (t.type == ReflectionType.struct) { ... };
  ```
  * A `reflect_type` also holds two function pointers that programs can't see (reflection doesn't list them): the one
    that gives a new object of the type its default value, for `new(type)`, and the one that frees what an object owns,
    for `delete` through a pointer. So `reflect_type.reflect.size` is 16 bytes more than its listed fields come to (8 on
    the Amiga).
  * Reflection data is read-only: it can't be assigned to or changed with array methods, and
    the `reflect_...` structs are only used by reference (`reflect_type &t`, `iterate<i, m&>`).
    `print` and the built-in functions can read its strings; to pass one to your own `string&`
    parameter, copy it first (`string name = t.name;`).
  * Ids: void and the built-in types first, then the reflection types, then structs, enums and function
    types in declaration order, then array types. The table is only built into programs that use
    reflection, so other programs stay the same size.
  * **Every type:** `reflect_types()` is the whole table as an `array<reflect_type>`, in id order (so
    `reflect_types()[t.id]` is `t`). Use it by reference: `array<reflect_type> &all := reflect_types();` or
    `iterate<i, t&> reflect_types() { if (t.type == ReflectionType.struct) { ... }; };`. It holds the types
    this file knows: the built-in ones, the reflection structs, `globals`, every struct, enum and function type
    declared or imported, and the arrays the file uses. In a program built from several `.vc` files, each file
    has its own table.
  * **Methods:** a struct's `methods` lists each method's name, return type and parameters (`this` isn't
    one of them), and its `id`.
  * **Globals:** `globals` is an implicit struct with a reference field for each global the file knows, its
    own and imported ones, in order (globals that are references themselves are left out). `globals.count`
    is the global `count` itself, so it can be read, assigned or bound (`i32 &c := globals.count;`), and
    `dump(globals)` prints every global. `globals.reflect.members` lists them, and `globals.reflect.methods`
    lists the file's functions (not `extern`s, runtime functions or lambdas). The struct itself is read-only:
    its fields can't be re-pointed with `:=` or deleted. A variable, global or function named `globals`,
    `heat_map`, `profile_map`, `call_map`, `spike_map` or `reflect_types` hides the built-in one.

    ```c
    iterate<i, m&> globals.reflect.members { print("{} {}\n", m.type.name, m.name); };
    iterate<i, f&> globals.reflect.methods { print("{}() returns {}\n", f.name, f.returnType.name); };
    ```
  * **Heat map:** `vizcomp app.vc --profile` gives every function and method an id, the same in every file
    of the build, and each one sets its byte of `heat_map`, a read-only `array<u8>` with one byte per id, to
    255 whenever it's called. `vizc_frame()` counts every non-zero byte down by one, so a program that calls
    it once per frame can tell how recently each function ran: `heat_map[m.id]` is 255 if `m` ran this frame,
    `255 - n` if it last ran n frames ago, and 0 if it hasn't run in the last 255. Without `--profile`,
    `heat_map` is empty, every `id` is -1 and `vizc_frame()` does nothing. Lambdas have no id. The bytes are
    written without locks, so a call on another thread that races with `vizc_frame()` may lose one count.

    ```c
    iterate<i, f&> globals.reflect.methods
    {
        if (f.id >= 0 && heat_map[f.id] != 0) { print("{} ran {} frames ago\n", f.name, 255 - cast<i32>(heat_map[f.id])); };
    };
    vizc_frame();
    ```
  * **Profiling:** `--profile` also times every call, by the same ids: `timer_now()` at entry, `timer_now()`
    again at each way out (every `return`, and falling off the end), and the difference is added to the
    function's total for the current frame. `vizc_frame()` publishes the totals in `profile_map`, a read-only
    `array<i64>` indexed by `m.id`, and starts the next frame at 0, so `profile_map[m.id]` is the ticks spent in
    `m` during the last completed frame. Before the first `vizc_frame()` every entry is 0; a program without
    frames can call it once before reading. Divide by `timer_ticks_per_second()` for seconds.
    * Times include everything the function calls (inclusive time), and every call is counted, so a recursive
      function counts its inner calls again at every level, and calls on several threads add up.
    * The totals are added atomically, so threads don't lose time, but a call still running when
      `vizc_frame()` runs is counted in the frame it ends in.
    * A function that never returns (because of `exitProcess`, or because it's `main`) adds nothing.
    * Each timed call costs two `QueryPerformanceCounter` calls, tens of nanoseconds, which shows up in tiny
      functions.
    * Each call also adds one to the function's call count for the frame, and `vizc_frame()` publishes the counts in
      `call_map`, a read-only `array<u32>` by `m.id`, and starts them at 0 again: `call_map[m.id]` is how many times
      `m` was called (or started, for a call still running) in the last completed frame.
    * `vizc_frame()` also keeps each function's longest frame in `spike_map`, a read-only `array<i64>` of ticks by
      `m.id`: the most `profile_map[m.id]` has been since the program started, or since `clear_spikes()` was last
      called. Loading makes long first frames, so a game can call `clear_spikes()` once it has started. Any thread can.
    * Without `--profile`, `profile_map`, `call_map` and `spike_map` are empty.

    ```c
    vizc_frame();
    f64 ms = 1000.0 / cast<f64>(timer_ticks_per_second());
    iterate<i, f&> globals.reflect.methods
    {
        if (f.id >= 0 && profile_map[f.id] > 0) { print("{}: {:.3f} ms\n", f.name, cast<f64>(profile_map[f.id]) * ms); };
    };
    ```
  * `ReflectionType.struct`: keywords can be used as member names after `.`. Fields and enum entries
    can't be called `reflect`.
* **While loops:** `while (condition) { ... };` tests the condition before every pass, so the body may run
  zero times. Like `if`, the condition must be a `bool` (`while (n != 0)`, not `while (n)`), and the loop
  ends with `};`. `return`, `break` and `continue` work inside the body.
* **Counting loops:** `countup<index> first..last step n { ... };` runs the body with `index` set to
  `first`, `first + n`, `first + 2n`, ... for as long as it is `<= last`. `countdown<index> first..last step n`
  counts the other way, for as long as `index >= last`. `step` is optional: countup's default is 1 and
  countdown's is -1.
  ```
  countup<index> 1..7 step 2 { print("{}\n", index); };    // 1 3 5 7
  countdown<index> 7..1 step -2 { print("{}\n", index); }; // 7 5 3 1
  countdown<i> v.size() - 1..0 { print("{}", v[i]); };                     // an array, backwards
  ```
  * `countup<T index>` and `countdown<T index>` give the index's type, as in `countup<u8 i> 0..7`. `T` is any
    integer type, and the bounds and step must be a `T` or literals that fit in one.
  * Without a type, `index` takes the type of the bounds, which must be integers of one type. Literals adapt, so
    `countup<i> 0..count` with a `u8 count` gives a `u8` index, and all literals give an `i32`.
  * `first`, `last` and `step` are read once, before the first pass. Changing `index` (or the variables
    the bounds came from) inside the body doesn't change the next value.
  * The body never runs if `first` is already past `last` (`first > last` for countup, `first < last` for
    countdown). Counting stops at `last` without wrapping round, so `countup<i> lo..255` with a `u8` ends at
    255 and `countdown<i> hi..0` with a `u8` ends at 0.
  * countup's step must be above 0 and countdown's below 0. A constant step with the wrong sign is an
    error; a variable step is checked when the loop starts, and a bad one reports it and exits with code 3.
    With an unsigned index, countdown's step has to be a constant (`step -2`), since the index type can't
    hold a negative number.
  * `index` belongs to the loop. `return`, `break` and `continue` work inside the body.
* **Switch:** `switch (value) { case a: ... case b, c: ... default: ... };` runs the case whose value
  matches, or `default` (optional, anywhere in the list) if none does. `value` is an integer, an enum or a
  string.
  ```c
  switch (colour)
  {
      case Colour.red: print("stop\n");
      case Colour.amber, Colour.flashing:   // several values share a case
          print("slow\n");
      case Colour.green:
      case Colour.blue:                     // labels with nothing between them share the next body
          print("go\n");
      default: print("?\n");
  };
  switch (command)                          // a string: each case is a string literal
  {
      case "quit", "exit": return 0;
      case "help": showHelp();
  };
  ```
  * There's no fall-through: a case ends where the next label starts, then the program goes on after the
    switch. `break;` leaves the switch early, and writing it at the end of a case (as in C) does no harm.
    A case that should do nothing is `case x: break;`.
  * Case values are constants of the switch's type: literals for an integer (they must fit), enum values
    for an enum, and string literals for a string. A value can't appear twice. Strings match only when
    they hold exactly the same bytes (case matters).
  * Each case is its own scope, so two cases can declare the same name.
  * A switch counts as returning on every path (for a function's missing-return check) only if it has a
    `default` and every case ends with `return`.
  * Integer and enum switches become an LLVM `switch` (a jump table or a binary search); a string switch
    compares the string with each case's literal first.
* **Break:** `break;` leaves the innermost `while`, `countup`, `countdown`, `iterate` or `switch`. Inside a
  switch in a loop, it leaves the switch, not the loop. Strings and other values owned by the blocks it
  leaves are freed, and a `lock` it leaves is unlocked. It can't leave a lambda's body; outside a loop or
  switch it's an error.
* **Continue:** `continue;` skips the rest of the pass and goes on to the innermost `while`, `countup`,
  `countdown` or `iterate`'s next pass (a while tests its condition again; the counting loops and iterate
  step on). Inside a switch in a loop, it leaves the switch and goes on with the loop. Like `break`, it frees
  what the blocks it leaves own and unlocks any `lock` it leaves; outside a loop it's an error.
* **Strings:** `string msg = "hello\n";` A string is an `array<u8>` with extra methods. It has the same
  16 bytes as a dynamic array: bytes 0..3 the size (in bytes), 4..7 the capacity, and 8..15 a pointer to a
  heap buffer. There's no 0 terminator. The empty string, `""` or a `string s;` with no initialiser, is
  size 0 with no buffer. `+=` grows the buffer by doubling, like `append`.
  * `+` joins strings and literals in any mix: `"hello " + name + "\n"`. `+=` appends.
  * Escapes: `\n \t \r \0 \\ \" \'` and `\xHH`.
  * A character literal such as `'x'` or `'\n'` is another way to write the character's number (120, 10), so it's an integer
    literal and takes the type it's used with: `if (s[i] == '/') { ... };`, `s.append('!');`. It holds one ASCII character or
    escape. `print` shows it as a number unless the format is `{:c}`.
  * Every string owns its buffer. `string b = a;` and `b = a;` copy it, and a string's buffer is freed when its
    block ends or its function returns. Temporaries, like the middle of `"a" + s + "b"` or a string built for a
    `string&` argument, are freed straight away (or when the statement ends, if the function returns a reference).
  * Strings have every dynamic array method, with bytes (`u8`) as the elements: `s.capacity()`,
    `s.append(b)`, `s.insert(i, b)`, `s.set_size(n)`, `s.set_capacity(n)`, `s.clear()`, `s.free()` and
    `s.sort(less)`. These
    work on string variables, fields, elements and references, as they do for arrays.
  * `string` and `array<u8>` are still different types, but a `string&` can refer to an `array<u8>` and an
    `array<u8>&` to a string, since they're laid out the same: `string &text := bytes;`, or pass a string to
    an `array<u8>&` parameter such as `file_read`'s.
  * The string methods work on variables, literals and temporaries alike:
    * `s.size()` is the number of bytes in the string (an `i32`).
    * `s.hash()` is its 64-bit FNV-1a hash, as an `i64`: the same text always gives the same hash, and
      `"".hash()` is the FNV offset basis (`0xcbf29ce484222325`).
    * `s.lower()` is a new string with the ASCII letters `A`-`Z` made lower case.
    * `s.upper()` is the other way round, and `s.trim()` is s without the spaces, tabs and line ends around it.
    * `s.ends_with(x)` is `true` if s ends with the string `x` (an empty `x` always matches). Case matters, so
      `name.lower().ends_with(".vc")` ignores it. `s.starts_with(x)` is the same for the start.
    * `s.find(x)` is the index of the first `x`, or -1 if there isn't one, and `s.find(x, from)` starts looking at index `from`.
      `s.contains(x)` says whether there is one. `x` is a string or a character (a `u8`): `s.find("ab")`, `s.find('/')`.
    * `s.substring(start, end)` is bytes `start` to `end - 1`, and `s.substring(start)` goes to the end of s. Positions outside s are
      moved to its ends, so it's never an error.
    * `s.replace(from, to)` is s with every `from` made `to`: two strings or two characters.
    * `s.split(x)` is an `array<string>` of the parts around each `x`, a string or a character. There's always one more part than
      there are `x`s: `"a,,b,".split(',')` is `"a"`, `""`, `"b"` and `""`.
    * `s.to_i32()`, `s.to_i64()`, `s.to_f32()` and `s.to_f64()` read the number at the start of s, after any spaces, and ignore
      what's after it. They give 0 if there isn't one. A whole number that doesn't fit becomes the nearest that does.
    * `s.equals_ignore_case(x)` compares without the case of ASCII letters.
  * `==` and `!=` compare the bytes of two strings: `if (name == "James")`. Comparing with a literal allocates nothing. There's no
    `<` for strings.
  * `s.cstr()` gives a `rawptr` to the string's bytes followed by a 0, to pass to C functions that take a
    `const char*` (`extern i32 lstrlenA(rawptr text);`, then `lstrlenA(name.cstr())`). It works on string
    variables, fields, elements and references, not on literals or temporaries.
    * It writes a 0 just after the last byte, which isn't part of the string: `s.size()` doesn't change. If
      the buffer is full, it first grows like `append` does.
    * It's never null. An empty string with no buffer (`string s;` or `s = "";`) gives the address of its own
      data field, which holds 0, so C reads it as `""`; no memory is allocated for it.
    * Like any `rawptr`, it isn't kept up to date: after the string changes or is freed, the pointer may point
      at freed memory. Call `cstr()` again after changing the string. A 0 byte inside the string ends the C
      string there.
  * `s[i]` is byte `i`, a `u8`, which can be read and assigned (`s[0] = 72;`). The index is checked like an
    array's. `iterate<i, b> s { };` visits every byte, and `iterate<i, b&> s { };` can change them.
  * Strings can be local variables, globals, struct fields, array elements, hashtable items, references
    (`string &r := s;`) and reference parameters (`string &name`), and a `string&` parameter also accepts a
    temporary. Functions can return them, but lambdas can capture them, but they can't be by-value parameters yet. Use
    `string.format` to turn numbers into text.
* **Function types and lambdas:** `function i32 Callback(i32);` declares a function type (parameter names are
  optional). A lambda, `[captures] RET (params) { body }`, can be stored in a variable of that type and called
  like a function: `myCall(5)`. Details:
  * The return type is optional; if it's written it must match. Parameters must match exactly (types and `&`).
    Like any function returning a value, the body must end with `return`.
  * Captures are copied by value when the lambda is made. Inside a method, a capture can name a field
    (`[count]`). The body can only see its captures, its parameters, globals and functions; using an
    uncaptured local is an error. A lambda may change its own captures, and the change persists between its calls.
  * Any type that can be copied can be captured: strings, arrays, hashtables, other function values and structs
    holding them too. The lambda owns its copies, which are copied and freed with the function value:
    ```c
    Op compose(Op &f, Op &g) { return [f, g] (i32 x) { return f(g(x)); }; };
    button.onPress = [name, tags] () { print("{} has {} tags\n", name, tags.size()); };
    ```
    To share a variable instead of copying it, capture a `pointer` to it. Don't replace a function value while
    it's running (from inside its own lambda): that frees the captures it's using.
  * A function value is 32 bytes. Captures of up to 15 bytes are stored in bytes 0..14 and byte 15 is `0xff`.
    Larger captures go in a heap block: bytes 0..7 point to it and 8..15 hold its size. Bytes 16..23 hold the
    manage function, which copies or frees captures that own memory (null if none do), and 24..31 the action, the lambda's code, which is
    called with a pointer to the captures followed by the arguments. Lambdas are named after the function
    they're written in (`main.lambda.1`), which is how they appear in `--list` and, unless the optimiser
    inlined them, in the `--map` file.
  * Copying (`Callback b = a;` or `b = a;`) duplicates a heap block and what its captures own, so every value has its own.
    Assigning a new lambda releases the old captures first. Function values are released, and their heap
    blocks freed, when their block ends or the function returns.
  * A function value declared without a lambda is empty; calling it prints an error and exits with code 3.
  * Function values can be local variables, struct fields, lambda captures, references (`Callback &r := myCall;`)
    and reference parameters (`i32 callTwice(Callback &cb, i32 v)`), and a lambda can be passed straight to one
    (`callTwice([k] (i32 x) { return x + k; }, 1)`) or put in a `{ ... }` list. A field is called like a method:
    `struct Job { string name; Op op; };` then `job.op(5)`. A global can start with a lambda that
    captures nothing. Functions can return them, but they can't be by-value parameters, or array or
    hashtable items unless a struct holds them, yet.
* **Threads:** `thread t; t.start(w.run, "name");` runs method `run` of `w` on a new thread (the name is
  optional). The method takes nothing and returns `void` or `i32`. `t.start(lambda)` runs a `thread_function`
  (`function void thread_function();`, made by the compiler) and `t.start(f)` any function value that takes nothing
  and returns `void` or `i32`. The thread keeps its own copy of a lambda's captures, but `w` must stay alive.
  * `t.join()` waits and returns the `i32` result (0 for `void`); `t.join(ms)` gives up after `ms` and returns
    whether it finished; `t.running()`. A thread variable that goes out of scope (or is deleted, or started again)
    joins its thread first, so a forgotten join is safe. When `main` returns, threads still running (in objects
    never deleted) are waited for before the process exits.
  * `thread_context &ctx := thread_context.current();` works anywhere. It has `index` (0 for the main thread,
    then 1, 2, ... in start order), `os_id`, `name` (`"main"`, the name given to start, or `"thread N"`) and
    `pointer user`, for each thread's own data: `ctx.user := myData;` then `MyData &d := ctx.user;`. `index` is
    unique for the whole run (never reused; `os_id` can be). A thread VIZC didn't start, such as a C library's
    callback thread, gets a context of its own (a new index, an empty name) the first time it asks; it's never freed.
  * `mutex m;`: `m.lock()`, `m.unlock()`, `m.try_lock()` (bool), and `lock (m) { ... };`, which unlocks however
    the block ends, `return` included. It's **recursive**: the thread holding it can lock it again (a locked method
    calling another that locks the same mutex, nested `lock` blocks, `try_lock`), which only counts; it's released
    when every lock has been matched by an unlock. It records the holder's `thread_context` index. Unlocking a mutex
    the thread doesn't hold prints `vizc: thread 'main' unlocked a mutex it doesn't hold` (with the place, in a debug
    build) and exits with code 3. 16 bytes (a Windows SRW lock, the holder, the count), starts unlocked, needs no
    freeing.
  * `semaphore s = { count, max };` (`max` 0, the default, means no limit): `s.signal()`, `s.signal(n)` (stops at
    `max`), `s.wait()`, and `s.wait(ms)`, which returns false if nothing came in `ms` (`s.wait(0)` polls).
  * `atomic<T>` for integers, `bool` and `rawptr`: `load()`, `store(v)`, `exchange(v)` (the old value),
    `compare_exchange(expected, desired)` (true if it held `expected` and now holds `desired`), and for integers
    `add`, `sub`, `and`, `or`, `xor`, which return the old value. `atomic_flag`: `test_and_set()` (the old
    value), `clear()`, `test()`. Every operation is sequentially consistent; they compile to LLVM atomics.
  * `cpu_count()` (logical processors), `cpu_pause()` (a spin-wait hint), `thread_yield()` and `sleep_ms(ms)`.
  * thread, mutex, semaphore, `atomic<T>` and `atomic_flag` are shared by address, so **they can't be copied**,
    and neither can a struct or static array holding one. They live in place (locals, fields, static arrays, `new`
    objects, and globals except threads) and are passed by reference. Copies, by-value parameters and returns,
    captures, iterating by copy, and dynamic arrays or hashtables of them are compile errors. A lambda reaches shared
    data through a captured `pointer`: `pointer p := results;` then `array<i64,64> &r := p;` inside it.
  * Nothing checks for data races: two threads changing one string, array or struct without a lock corrupt it, as
    in C. The runtime itself is thread-safe (the heap counter, `new`/`delete` tracking, and each `print` is
    written in one piece).
* **Jobs:** `lib/jobs.vc` is a job system written in VIZC. `import` it, then:

  ```c
  job_system jobs;
  jobs.start(0);                                  // one worker per processor (or a count, at most 64)
  job_group g;
  pointer p := results;
  countup<i> 0..63 { jobs.run(g, [p, i] () { array<i64,64> &r := p; r[i] = work(i); }); };
  g.wait();                                       // runs queued jobs itself until all of g's are done
  jobs.stop();                                    // runs what's queued, then ends the workers: always call it
  ```

  Jobs can run more jobs and wait for them (capture a `pointer` to the `job_system`); a waiting job helps run
  the queue instead of blocking its worker. `tests/run/jobs.vc` sums 64 chunks, splits a range recursively and
  nests groups.
* **Vulkan:** `lib/vulkan.vc` declares Vulkan 1.3 with its C names, plus the surface, swapchain, debug utils,
  robustness 2, extended dynamic state and mesh shader extensions. `import` it and link the Vulkan loader
  (`-lvulkan-1 -L%VULKAN_SDK%\Lib` on Windows). Building needs LunarG's Vulkan SDK, for `vulkan-1.lib`, `glslc.exe` for
  shaders and the validation layer (`winget install KhronosGroup.VulkanSDK`, or https://vulkan.lunarg.com). Running a
  Vulkan program needs only a graphics driver with Vulkan:

  ```c
  VkApplicationInfo app;                          // sType is already right, in every struct
  app.apiVersion = VK_API_VERSION_1_3;
  VkInstanceCreateInfo info;
  info.pApplicationInfo := app;                   // C pointers are references, bound with :=
  VkInstance instance;                            // every handle is a type of its own
  if (vkCreateInstance(info, nullptr, instance) != VkResult.VK_SUCCESS) { return 1; };
  ```

  The comment at its top has the few rules for how C types are written. EXT functions, and messages from the validation
  layers as calls to a lambda (`vk_create_messenger`), also need `lib/vulkan_ext.c` on the command line and a call to
  `vk_load_extensions(instance)`. Nothing in it belongs to one window system. `examples/vulkan/gpu_info.vc` goes from
  an instance to a buffer filled by the GPU.

  Both files are generated from the Vulkan registry by `tools/vkgen/vkgen.py`, where the Vulkan version and the
  extensions are listed. `tests/run/vulkan_layout.vc` checks every struct's size and field offsets against C's.
* **Linking:** globals and functions keep their names. A method `S.m(args)` is the C-callable function
  `S_m(S* this, args)`, and struct layout matches the
  equivalent C struct.

Not there yet: pointers, string and array parameters by value,
and the visualisation features.

## Writing VIZC with Claude

`.claude/skills/vizc-programming/SKILL.md` is a Claude Code project skill (loaded only in sessions opened in this repo) that summarises the language, its rules and how to build and test
programs, with a complete example in `.claude/skills/vizc-programming/example.vc`.

## Editing in VS Code

`editors\vscode\install.ps1` installs the VizC extension in Visual Studio Code: syntax highlighting for `.vc` files, and Go to Definition on `import "file.vc";`. Run it again after
changing the grammar, then reload VS Code. See [editors/vscode](editors/vscode/README.md).

## Tests

```
tests\run_tests.ps1                       # uses bin\x64\Debug\vizcomp.exe
```

Each `tests\run\*.vc` is built into its own exe and run. It must print exactly its `.expected` file
and exit with the code on its `// exit: N` line (default 0). A `// args: ...` line is passed to it as the rest
of its command line, exactly as written (`\u00e9` stands for `é`). Each `tests\errors\*.vc` must fail
to compile with the message on its first `// expect:` line. Each `tests\debugger\*.vc` is run under cdb with the
commands on its `// cdb:` line (`{name}` there is the line marked `// @name`), and every line of its `.expected` file
must appear in cdb's output; these are skipped if cdb (Windows SDK Debugging Tools) isn't installed.

The programs in `examples\c64` are run on an emulated C64, without a window, by [Mad64U](https://github.com/madpuppet/Mad64U), and what
they leave on its screen is checked. That's skipped unless llvm-mos is installed and Mad64U's folder is next to VizC's, or the
environment variable `VIZC_MAD64U` has the path of `Mad64U.exe`. To run a C64 program that way yourself:

```
Mad64U.exe game.prg --headless --frames 600 --screenshot game.png --text game.txt
```

It stops when the program ends (exit code 0), after that many frames (2), or when the CPU jams (3); 1 is an error.

## Layout

| File | Role |
| --- | --- |
| `src/Lexer.*`, `Token.h` | Source text → tokens |
| `src/Parser.*`, `Ast.h` | Tokens → syntax tree, with error recovery per declaration |
| `src/Sema.*` | Name and type resolution, implicit conversions, constant folding |
| `src/IrGen.*` | Syntax tree → LLVM IR text |
| `src/IrToC.*` | LLVM IR text → C, for `--target amiga` |
| `src/AmigaDisk.*` | Bootable Amiga floppy images (`-o game.adf`) |
| `src/Types.*` | Built-in and struct types |
| `src/Dependencies.*` | The `.dep` file written beside each output, and the check of it that skips a build |
| `src/Project.*` | `.vzp` project files: reading them, and building their targets |
| `src/main.cpp` | Command line, and running clang to build the exe |
| `runtime/vizrt.c` | The VIZC runtime: output, exit, and the helpers LLVM code needs |
| `runtime/vizrt_fs_win32.c` | The filesystem functions for Windows, included by `vizrt.c` |
| `runtime/vizrt_debug.c` | The debugging built-ins: `dump`, `stacktrace`, `assert`, `breakpoint`; included by `vizrt.c` |
| `runtime/vizrt_inspect.c` | The live inspector's server (`--profile`) and `inspect(x)`; included by `vizrt.c` |
| `runtime/amiga/` | The runtime for `--target amiga`: `vizrt.c` on AmigaOS, its files, threads, pipes, startup code, software floating point and maths |
| `runtime/vizc.natvis` | How debuggers show VIZC's types, embedded in the PDB of builds with debug information |
| `src/DebugInfo.cpp` | Debug information (`-g`): LLVM debug metadata for lines, variables and types |
| `docs/debugging/` | Plans for debugging features, done and to come |
| `lib/std/` | The [standard library](#standard-library): maths, vectors, matrices, random numbers and text, to `import` |
| `lib/jobs.vc` | A job system (worker threads running queued lambdas), to `import` |
| `lib/inspect_client.vc` | A client for the live inspector's pipe, to `import` |
| `lib/vulkan.vc`, `lib/vulkan_ext.c` | The Vulkan bindings, to `import`, and the extension functions to compile with them (both generated) |
| `tools/vkgen/vkgen.py` | Generates the Vulkan bindings from the Vulkan SDK's `vk.xml` (needs Python 3) |
| `editors/vscode/` | The VS Code extension: syntax highlighting for `.vc` files, Go to Definition on imports, and its `install.ps1` |
| `examples/inspector/` | The live inspector, a VIZC + SDL3 program, and `inspector_mcp.vc`, the one for the command line and AI assistants |
| `examples/` | Example programs, such as `print_vc_files.vc` (prints every .vc file in the current folder), and `examples.vzp`, which builds them |
