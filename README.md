# VIZC

VIZC is a compiled language built around reflection and runtime visualisation. Every type is described at run time, with its
fields, methods, parameters and enum names, so a program can look at its own data: print any value, walk its structs, arrays
and hashtables, or find the real type behind a pointer or interface, without writing any code for it. It has structs with
methods, interfaces, lambdas, enums, generic arrays and hashtables, threads, a filesystem and a small standard library, with no
header files and no declaration order to worry about.

The compiler, **vizcomp**, generates LLVM IR and uses clang to optimise it and build the executable. On Windows x64 the result is
a small exe that doesn't even need the C runtime. Programs can also be built for the Commodore 64 and the Amiga, with
libraries that expose each machine's hardware. VIZC programs can call into C libraries directly and link C source alongside
their own, and VIZC comes with bindings for SDL3 and Vulkan, so games and graphics programs can be written from the start.

Build a program with `--profile` and you can connect to it while it runs with the live inspector, itself written in VIZC. It
shows the cost and call frequency of every function each frame, a heat map of what's running, every thread and what it's
waiting on, and the program's globals and heap objects as a live tree. You can watch variables as they change, set breakpoints
on functions to stop a thread and look at its call stack and parameters, and pause or step the program frame by frame.

![The live inspector attached to Emberdeep, a roguelike written in VIZC](media/inspector_emberdeep.png)

See [developer.md](developer.md) for building vizcomp, its command-line options, project files, the targets, debugging, the
standard library and the full language reference.
