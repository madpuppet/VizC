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

## Installing

Download `vizc-<version>-windows-x64.zip` from the [latest release](https://github.com/madpuppet/VizC/releases/latest) and unpack
it wherever you want VizC, such as `C:\`. It makes one folder, `vizc`, with `vizcomp.exe`, its runtime and libraries, the
examples, this README and DEVELOPER.md. Add that folder to your PATH to run `vizcomp` from anywhere. You don't need the
release's **Source code** downloads unless you're building vizcomp yourself.

* **Windows programs:** vizcomp uses clang, so install Visual Studio's "C++ Clang Compiler for Windows" (in the Visual Studio
  Installer, under Individual components).
* **Commodore 64 and Amiga programs:** nothing more to install. Their compilers and headers are in `vizc\tools`.
  If you cloned the repository instead of using a release, the tools aren't there (git leaves them out, at about 170 MB), so
  run this once in the repository's folder to get them from the latest release:

  ```
  powershell -ExecutionPolicy Bypass -File tools\setup_toolchains.ps1
  ```
* **Vulkan development:** install LunarG's [Vulkan SDK](https://vulkan.lunarg.com/sdk/home), or run
  `winget install KhronosGroup.VulkanSDK`. It has `vulkan-1.lib` to link with, `glslc` to compile shaders, and the validation
  layer. Open a new terminal afterwards so that `VULKAN_SDK` is set. Running a Vulkan program only needs a graphics driver.
* **Visual Studio Code:** the `editors` folder has the VizC extension (`vizc-<version>.vsix`), with syntax highlighting for
  `.vc` files and Go to Definition on imports. In VS Code, open the Extensions view, then its `...` menu, choose **Install from VSIX...** and pick it, or run
  `code --install-extension editors\vizc-<version>.vsix`.

See [DEVELOPER.md](DEVELOPER.md) for building vizcomp, its command-line options, project files, the targets, debugging, the
standard library and the full language reference.
