// vizcomp: the VIZC compiler.
//
//   vizcomp a.vc [b.vc ...] [-o app.exe]     build a Windows exe
//   vizcomp a.vc ... --list                  ...and keep each .ll file next to the exe
//   vizcomp a.vc ... --map                   ...and write the linker map, app.map
//   vizcomp a.vc -o a.ll                     only produce LLVM IR
//   vizcomp a.vc [b.vc ...] -o mylib.lib     build a static library (the .vc files and the runtime)
//   vizcomp a.vc ... --force                 ...even if nothing it's built from has changed
//   vizcomp a.vc ... --target amiga          a program for an Amiga instead (or c64), see the README
//   vizcomp a.vc ... --target amiga -o a.adf  ...on a floppy disk that runs it
//   vizcomp game.vzp [target ...]            build targets of a project file (see Project.h)
//
// VIZC programs never link the C runtime. Each .vc file becomes a .ll file (in a temporary
// folder unless --list is given), then clang compiles them with the VIZC runtime (runtime/vizrt.c) and links against
// kernel32 only. The module that defines main also gets the exe's entry point.
#include "AmigaDisk.h"
#include "Dependencies.h"
#include "IrGen.h"
#include "IrToC.h"
#include "Lexer.h"
#include "Parser.h"
#include "Project.h"
#include "Sema.h"
#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <unordered_map>
#include <random>
#include <sstream>
#include <string>
#include <vector>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

namespace fs = std::filesystem;
using namespace viz;

static const char* kTriple = "x86_64-pc-windows-msvc";

static void usage() {
    std::fprintf(stderr,
        "usage: vizcomp <file.vc ...> [-o <output>] [options]\n"
        "       vizcomp <project.vzp> [target ...] [options] [-- args...]\n"
        "\n"
        "  -o app.exe          build a program (the default is <first source>.exe)\n"
        "  -o file.ll          only write LLVM IR, for a single .vc file\n"
        "  -o name.lib         build a static library: every .vc file and the VIZC runtime, compiled\n"
        "                      and archived (with llvm-lib) instead of linked; C files alone work too\n"
        "\n"
        "Options:\n"
        "  --target <name>     build for an Amiga (amiga) or a Commodore 64 (c64) instead of Windows. Experimental: see\n"
        "                      the README for the tools they need and what isn't there. -o <file>.adf makes an Amiga\n"
        "                      floppy disk that runs the program\n"
        "  --list              keep the LLVM IR: writes <source>.ll next to the exe for each .vc file\n"
        "  --map               write the linker's map file, <exe>.map: sections, symbols, addresses, sizes\n"
        "  --debug             debug build: checks every use of a reference and reports an empty one\n"
        "                      by name and line (exit code 3); optimises with -O0 unless -O is given\n"
        "  --release           release build, the default: no checks, -O2\n"
        "  --profile           a build to look inside while it runs, with the live inspector (examples\\inspector)\n"
        "                      or its own code. Every function has an id (reflect_method.id), times its calls and\n"
        "                      marks them in heat_map; vizc_frame() publishes each frame in profile_map, call_map\n"
        "                      and spike_map. The inspector attaches through \\\\.\\pipe\\vizc-<pid>-<program>, and\n"
        "                      shows threads, values, new objects, times and the heat map, sets breakpoints, and\n"
        "                      pauses the program at vizc_frame()\n"
        "  -g                  debug information (a PDB beside the exe), for Visual Studio, VS Code and WinDbg;\n"
        "                      always on in --debug builds\n"
        "  -O0 -O1 -O2 -O3     optimisation level clang uses to compile the code (default -O2)\n"
        "  -Os -Oz             optimise for size (-Oz is smaller still)\n"
        "  -l<lib>, -L<dir>    extra libraries to link, e.g. -luser32 (.lib and .obj files work too)\n"
        "  -I<dir>             another folder where import \"file.vc\" looks, after the importing file's own\n"
        "                      and before VizC's lib folder\n"
        "  -D<name>[=<value>]  a macro for the C files on the command line\n"
        "  --run [-- args...]  run the program if it built, with any arguments after --; vizcomp exits\n"
        "                      with the program's exit code\n"
        "  --run-in <folder>   the folder --run starts the program in (default: the current one)\n"
        "  --force             build even if nothing has changed since the last build. Every build writes\n"
        "                      <output>.dep, listing the options and the files it used (.vc files and their\n"
        "                      imports, libraries, the runtime, clang and vizcomp itself), and the next one is\n"
        "                      skipped if they're all the same\n"
        "  -v                  print the clang command line\n"
        "\n"
        "Environment variables:\n"
        "  VIZC_CLANG          clang to use (default: the one on PATH, then Visual Studio's)\n"
        "  VIZC_AMIGA          the Amiga tools' folder (default: tools\\m68k-amiga-elf beside the runtime folder)\n"
        "  VIZC_MOS            llvm-mos, for the C64 (default: tools\\llvm-mos beside the runtime folder)\n"
        "  VIZC_RUNTIME        vizrt.c to use (default: runtime\\vizrt.c next to vizcomp.exe or in a folder above it)\n"
        "\n"
        "Project files (.vzp) name targets, each with its sources, libraries, options and the targets it depends on:\n"
        "  vizcomp game.vzp run_release       build what the target needs, and it, where something has changed\n"
        "  vizcomp game.vzp                   the same for the file's default target\n"
        "  vizcomp game.vzp game --profile    options are added to the target's own\n"
        "  --targets           list the file's targets\n"
        "  --force             build everything the target needs, even what's up to date\n");
}

static bool endsWith(const std::string& s, const std::string& suffix) {
    if (s.size() < suffix.size()) return false;
    for (size_t i = 0; i < suffix.size(); ++i)
        if (std::tolower(static_cast<unsigned char>(s[s.size() - suffix.size() + i])) != suffix[i]) return false;
    return true;
}

static bool readFile(const std::string& path, std::string& out) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        std::fprintf(stderr, "vizcomp: cannot open '%s'\n", path.c_str());
        return false;
    }
    std::stringstream ss;
    ss << in.rdbuf();
    out = ss.str();
    return true;
}

static bool writeFile(const std::string& path, const std::string& data) {
    std::ofstream out(path, std::ios::binary);
    if (!out) {
        std::fprintf(stderr, "vizcomp: cannot write '%s'\n", path.c_str());
        return false;
    }
    out << data;
    return true;
}

// ---------------------------------------------------------------- phase timing

// How long each phase took, summed over all source files. Printed when vizcomp finishes,
// whether it succeeded or not; phases that never ran are left out.
enum Phase { Read, Lex, Parse, Check, IrGen_, WriteIr, Compile, Link, Archive, PhaseCount };
static const char* kPhaseNames[PhaseCount] = {"read source", "lex", "parse", "type check", "generate IR",
                                              "write IR", "clang compile", "link", "archive"};

struct Timings {
    using Clock = std::chrono::steady_clock;
    Clock::time_point start = Clock::now();
    double ms[PhaseCount] = {};
    int runs[PhaseCount] = {};
    std::string optLevel; // shown next to the clang compile time

    // Times f() and adds it to phase p.
    template <typename F> auto time(Phase p, F&& f) {
        auto t0 = Clock::now();
        struct Add {
            Timings& t; Phase p; Clock::time_point t0;
            ~Add() {
                t.ms[p] += std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
                ++t.runs[p];
            }
        } add{*this, p, t0};
        return f();
    }

    bool reported = false;
    ~Timings() {
        if (!reported) report();
    }
    // Prints the timings (once): when vizcomp ends, or before --run starts the program.
    void report() {
        reported = true;
        double total = std::chrono::duration<double, std::milli>(Clock::now() - start).count();
        std::fflush(stdout);
        std::fprintf(stderr, "vizcomp timings:\n");
        for (int p = 0; p < PhaseCount; ++p) {
            if (!runs[p]) continue;
            std::fprintf(stderr, "  %-14s %9.2f ms", kPhaseNames[p], ms[p]);
            if (p == Compile) std::fprintf(stderr, "  (%s, %d file%s)", optLevel.c_str(), runs[p], runs[p] == 1 ? "" : "s");
            else if (runs[p] > 1) std::fprintf(stderr, "  (%d runs)", runs[p]);
            std::fprintf(stderr, "\n");
        }
        std::fprintf(stderr, "  %-14s %9.2f ms\n", "total", total);
    }
};

static Timings* gTimings; // set in main; lives until main returns
static Dependencies gDeps; // what this build reads, for <output>.dep

// Compiles one .vc file to LLVM IR text. Returns false (after printing errors) on failure.
static bool gDebug = false; // --debug: check every use of a reference
static bool gDebugInfo = false; // -g, and --debug: debug information for debuggers
static bool gOptimized = true;
// --profile: every function gets an id, shared across the build's files, marks heat_map[id] when called and adds its
// time to profile_map[id], and the program serves the live inspector on \\.\pipe\vizc-<pid>-<program>.
static std::string gTarget = kTriple;
static bool gProfile = false;
static IrGen::Profile gProfileData;
static std::vector<fs::path> gImportDirs; // -I<dir>: where import "x.vc" looks after the importing file's folder
static fs::path gLibDir;                  // VizC's own lib folder (std/math.vc, jobs.vc, ...), where it looks last

// A path as a key for "already imported": absolute and normalised (and lower case on Windows, where names
// ignore case), so "sdl3.vc" and "..\\lib\\sdl3.vc" reached two ways count once.
static std::string importKey(const fs::path& p) {
    std::error_code ec;
    fs::path c = fs::weakly_canonical(fs::absolute(p, ec), ec);
    std::string s = (ec ? p : c).lexically_normal().string();
#if defined(_WIN32)
    for (char& ch : s) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
#endif
    return s;
}

// import "file.vc"; adds that file's declarations to the module: structs, enums, function types, globals,
// extern declarations and functions, and whatever it imports in turn. Each file is read once, however often
// or circularly it's imported. A path is looked up next to the file that imports it, then in each -I folder, then in
// VizC's own lib folder.
// Functions and globals from imports are marked imported, so every program file that imports them can carry a
// copy and the linker keeps one. Errors in an imported file are reported with that file's name.
static void loadImports(Module& root, const std::string& rootPath, Diagnostics& diag) {
    Timings& t = *gTimings;
    struct Pending {
        Module::Import imp;
        fs::path dir; // the importing file's folder
    };
    std::vector<Pending> pending;
    for (auto& imp : root.imports) pending.push_back({imp, fs::path(rootPath).parent_path()});
    std::vector<std::string> seen{importKey(rootPath)};
    for (size_t next = 0; next < pending.size(); ++next) {
        const Module::Import imp = pending[next].imp;
        std::vector<fs::path> tries;
        fs::path rel(imp.path);
        if (rel.is_absolute()) tries.push_back(rel);
        else {
            tries.push_back(pending[next].dir / rel);
            for (auto& d : gImportDirs) tries.push_back(d / rel);
            if (!gLibDir.empty()) tries.push_back(gLibDir / rel);
        }
        fs::path found;
        for (auto& p : tries) {
            std::error_code ec;
            gDeps.input(p); // the ones that aren't there too: a file appearing there would be imported instead
            if (fs::is_regular_file(p, ec)) {
                found = p;
                break;
            }
        }
        if (found.empty()) {
            std::string where;
            for (auto& p : tries) where += (where.empty() ? "" : ", ") + p.lexically_normal().string();
            diag.error(imp.loc, "can't find imported file '" + imp.path + "' (looked for " + where +
                                    "; add a folder to search with -I<dir>)");
            continue;
        }
        std::string key = importKey(found);
        bool already = false;
        for (auto& s : seen) already |= s == key;
        if (already) continue;
        seen.push_back(key);

        std::string src;
        if (!t.time(Read, [&] { return readFile(found.string(), src); })) {
            diag.error(imp.loc, "can't read imported file '" + found.string() + "'");
            continue;
        }
        int fileId = diag.addFile(found.lexically_normal().string());
        Lexer lexer(src, diag, fileId);
        std::vector<Token> tokens = t.time(Lex, [&] { return lexer.tokenize(); });
        Parser parser(std::move(tokens), diag);
        Module m = t.time(Parse, [&] { return parser.parseModule(); });
        for (auto& i : m.imports) pending.push_back({i, found.parent_path()});

        for (auto& s : m.structs) {
            for (auto& meth : s->methods) meth->imported = true;
            root.structs.push_back(std::move(s));
        }
        for (auto& in : m.interfaces) root.interfaces.push_back(std::move(in));
        for (auto& f : m.funcTypes) root.funcTypes.push_back(std::move(f));
        root.usesThreads |= m.usesThreads;
        for (auto& e : m.enums) root.enums.push_back(std::move(e));
        for (auto& td : m.typedefs) root.typedefs.push_back(std::move(td));
        for (auto& g : m.globals) {
            g->imported = true;
            root.globals.push_back(std::move(g));
        }
        for (auto& f : m.funcs) {
            if (f->name == "main" && !f->isExtern) {
                diag.error(f->loc, "an imported file can't define main; only the program's own files can");
                continue;
            }
            f->imported = !f->isExtern;
            root.funcs.push_back(std::move(f));
        }
    }
}

// --profile: the entry point sizes heat_map to the number of functions in the whole build.
static void fillHeatCount(std::string& ir) {
    const std::string mark = IrGen::kHeatCountPlaceholder;
    for (size_t at; (at = ir.find(mark)) != std::string::npos;) ir.replace(at, mark.size(), std::to_string(gProfileData.ids.size()));
    if (!gProfile || ir.find("call void @vizc_graph_init(") == std::string::npos) return;
    // Emit one immutable catalogue in the entry module, covering all compilation units.
    auto emit = [&](const std::string& symbol, const std::string& data) {
        ir += "\n@vizc." + symbol + " = private constant [" + std::to_string(data.size() + 1) + " x i8] c\"";
        const char* hex = "0123456789ABCDEF";
        for (unsigned char c : data) {
            if (c >= 32 && c < 127 && c != '"' && c != '\\') ir += static_cast<char>(c);
            else {
                ir += '\\';
                ir += hex[c >> 4];
                ir += hex[c & 15];
            }
        }
        ir += "\\00\"\n";
    };
    std::string edges;
    for (const auto& call : gProfileData.calls) {
        auto it = gProfileData.ids.find(call.second);
        if (it != gProfileData.ids.end())
            edges += std::to_string(call.first) + "\t" + std::to_string(it->second) + "\n";
    }
    emit("catalog", gProfileData.functions);
    emit("structs", gProfileData.structs);
    emit("edges", edges);
}

static bool compileToIr(const std::string& input, std::string& ir) {
    Timings& t = *gTimings;
    std::string src;
    gDeps.input(input);
    if (!t.time(Read, [&] { return readFile(input, src); })) return false;
    Diagnostics diag(input);
    Lexer lexer(src, diag);
    std::vector<Token> tokens = t.time(Lex, [&] { return lexer.tokenize(); });
    Parser parser(std::move(tokens), diag);
    Module module = t.time(Parse, [&] { return parser.parseModule(); });
    loadImports(module, input, diag);
    if (diag.errorCount() == 0) {
        Sema sema(diag);
        sema.setProfile(gProfile);
        t.time(Check, [&] { sema.run(module); });
    }
    if (diag.errorCount()) {
        std::fprintf(stderr, "%d error(s)\n", diag.errorCount());
        return false;
    }
    IrGen gen(diag, gDebug, gDebugInfo, gOptimized);
    if (gProfile) gen.setProfile(&gProfileData);
    ir = t.time(IrGen_, [&] { return gen.generate(module, fs::path(input).filename().string(), gTarget); });
    if (diag.errorCount()) { // --target c64: something IrGen can't do there
        std::fprintf(stderr, "%d error(s)\n", diag.errorCount());
        return false;
    }
    return true;
}

// vizcomp's own program file.
static fs::path selfPath() {
#if defined(_WIN32)
    char buf[MAX_PATH * 4];
    DWORD n = GetModuleFileNameA(nullptr, buf, sizeof buf);
    if (n > 0 && n < sizeof buf) return fs::path(buf);
#else
    std::error_code ec;
    fs::path p = fs::read_symlink("/proc/self/exe", ec);
    if (!ec) return p;
#endif
    return fs::current_path() / "vizcomp";
}

static std::string findRuntime() {
    if (const char* env = std::getenv("VIZC_RUNTIME")) return env;
    // vizcomp.exe normally lives in bin\x64\<Config>, three levels below the repo root.
    fs::path dir = selfPath().parent_path();
    for (int i = 0; i < 5 && !dir.empty(); ++i) {
        fs::path candidate = dir / "runtime" / "vizrt.c";
        if (fs::exists(candidate)) return candidate.string();
        if (dir == dir.parent_path()) break;
        dir = dir.parent_path();
    }
    return "";
}

static std::string findClang() {
    if (const char* env = std::getenv("VIZC_CLANG")) return env;
#if defined(_WIN32)
    char found[MAX_PATH];
    if (SearchPathA(nullptr, "clang.exe", nullptr, MAX_PATH, found, nullptr)) return found;
    // Visual Studio's own clang ("C++ Clang Compiler for Windows" component), located with vswhere.
    const char* pf86 = std::getenv("ProgramFiles(x86)");
    fs::path vswhere = fs::path(pf86 ? pf86 : "C:\\Program Files (x86)") / "Microsoft Visual Studio" / "Installer" /
                       "vswhere.exe";
    if (fs::exists(vswhere)) {
        std::string cmd = "\"\"" + vswhere.string() +
                          "\" -latest -products * -find VC\\Tools\\Llvm\\x64\\bin\\clang.exe\"";
        if (FILE* p = _popen(cmd.c_str(), "r")) {
            char line[1024];
            std::string result;
            if (std::fgets(line, sizeof line, p)) result = line;
            _pclose(p);
            while (!result.empty() && (result.back() == '\n' || result.back() == '\r')) result.pop_back();
            if (!result.empty() && fs::exists(result)) return result;
        }
    }
    return "";
#else
    return "clang"; // cross-building from Linux/macOS also needs lld and a kernel32.lib (-L<dir>)
#endif
}

// The librarian for -o name.lib: llvm-lib, which ships beside clang (Visual Studio's clang included),
// else whatever llvm-lib is on PATH.
static std::string findLibrarian(const std::string& clang) {
    fs::path dir = fs::path(clang).parent_path();
    if (!dir.empty()) {
        for (const char* name : {"llvm-lib.exe", "llvm-lib"}) {
            std::error_code ec;
            if (fs::exists(dir / name, ec)) return (dir / name).string();
        }
    }
    return "llvm-lib";
}

static std::string quote(const std::string& s) {
    if (!s.empty() && s.find_first_of(" \t\"") == std::string::npos) return s;
    std::string q = "\"";
    for (char c : s) {
        if (c == '"') q += '\\';
        q += c;
    }
    return q + "\"";
}

// --run: starts the program just built (by its full path, so DLLs beside it are found) in a folder (empty: the current
// one), sharing vizcomp's console, and returns its exit code once it ends. An exe without a folder is found on PATH.
static int runProgram(const std::string& exe, const std::vector<std::string>& args, bool verbose, const std::string& folder = "") {
    // Quoted for CommandLineToArgvW (which the program's startup follows): backslashes double only before a quote.
    auto arg = [](const std::string& s) {
        if (!s.empty() && s.find_first_of(" \t\"") == std::string::npos) return s;
        std::string q = "\"";
        size_t slashes = 0;
        for (char c : s) {
            if (c == '\\') { ++slashes; q += c; continue; }
            if (c == '"') q.append(slashes + 1, '\\');
            slashes = 0;
            q += c;
        }
        q.append(slashes, '\\');
        return q + "\"";
    };
    std::string cmd = arg(exe);
    for (auto& a : args) cmd += " " + arg(a);
    if (verbose) std::fprintf(stderr, "%s\n", cmd.c_str());
    std::fflush(stdout);
    std::fflush(stderr);
#if defined(_WIN32)
    STARTUPINFOA si = {};
    si.cb = sizeof si;
    PROCESS_INFORMATION pi = {};
    std::vector<char> line(cmd.begin(), cmd.end());
    line.push_back(0);
    const char* path = exe.find_first_of("/\\") == std::string::npos ? nullptr : exe.c_str();
    if (!CreateProcessA(path, line.data(), nullptr, nullptr, TRUE, 0, nullptr, folder.empty() ? nullptr : folder.c_str(), &si, &pi)) {
        std::fprintf(stderr, "vizcomp: can't run %s (error %lu)\n", exe.c_str(), GetLastError());
        return 2;
    }
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 0;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return static_cast<int>(code);
#else
    std::error_code ec;
    fs::path was = fs::current_path(ec);
    if (!folder.empty()) fs::current_path(folder, ec);
    int status = std::system(cmd.c_str()); // --run starts a Windows exe, so this needs something like Wine to work
    fs::current_path(was, ec);
    return status > 255 ? status >> 8 : status;
#endif
}

static int runCommand(const std::vector<std::string>& args, bool verbose) {
    std::string cmd;
    for (auto& a : args) cmd += (cmd.empty() ? "" : " ") + quote(a);
    if (verbose) std::fprintf(stderr, "%s\n", cmd.c_str());
#if defined(_WIN32)
    cmd = "\"" + cmd + "\""; // cmd.exe strips one outer pair of quotes
#endif
    std::fflush(stdout);
    std::fflush(stderr);
    return std::system(cmd.c_str());
}

// Makes sure an output is on disk. The linker writes through a memory mapping, and Windows can start an exe from the
// disk before those pages reach it: about one in 25 then crashed on its first instruction, and kept doing so.
// It also settles the file's time, which <output>.dep records.
static void flushFile(const fs::path& path) {
#if defined(_WIN32)
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;
    FlushFileBuffers(h);
    CloseHandle(h);
#else
    (void)path;
#endif
}

static bool isCSource(const std::string& s) { return endsWith(s, ".c") || endsWith(s, ".cc") || endsWith(s, ".cpp"); }

// Records the files that linking reads: libraries, objects and C files. A -l library is looked for in the -L folders
// as the linker does; one that isn't in any of them is a system library, which isn't tracked.
static void recordLinkInputs(const std::vector<std::string>& linkInputs) {
    for (auto& in : linkInputs) {
        if (in.rfind("-L", 0) == 0) continue;
        if (in.rfind("-l", 0) != 0) {
            if (isCSource(in)) gDeps.cSource(in);
            else gDeps.input(in);
            continue;
        }
        for (auto& dir : linkInputs) {
            if (dir.rfind("-L", 0) != 0) continue;
            fs::path lib = fs::path(dir.substr(2)) / (in.substr(2) + ".lib");
            gDeps.input(lib);
            std::error_code ec;
            if (fs::exists(lib, ec)) break;
        }
    }
}

int main(int argc, char** argv) {
    Timings timings; // prints the phase timings when main returns
    gTimings = &timings;
    // A project file: each of its targets is built by another vizcomp, which prints its own timings.
    for (int i = 1; i < argc && std::string(argv[i]) != "--"; ++i) {
        if (!endsWith(argv[i], ".vzp")) continue;
        timings.reported = true;
        const std::string runtime = findRuntime();
        ProjectHost host;
        host.vizcomp = selfPath();
        if (!runtime.empty()) host.vizcRoot = fs::absolute(runtime).lexically_normal().parent_path().parent_path().string();
        const bool verbose = std::find(argv + 1, argv + argc, std::string("-v")) != argv + argc;
        host.run = [verbose](const std::string& exe, const std::vector<std::string>& args, const std::string& folder) {
            return runProgram(exe, args, verbose, folder);
        };
        return buildProject({argv + 1, argv + argc}, host);
    }

    std::vector<std::string> vcFiles, linkInputs, defines;
    std::string output, optLevel, runFolder;
    struct ReportOpt {
        Timings& t; std::string& level;
        ~ReportOpt() { t.optLevel = level; }
    } reportOpt{timings, optLevel};
    bool verbose = false, list = false, map = false, run = false;
    bool force = false; // --force: build even what's up to date
    std::vector<std::string> runArgs; // --run -- a b c: the program's arguments

    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if (a.rfind("--", 0) == 0) // --Profile is --profile
            for (char& c : a) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        auto value = [&](const char* opt) -> std::string {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "vizcomp: %s needs a value\n", opt);
                std::exit(2);
            }
            return argv[++i];
        };
        if (a == "-o") output = value("-o");
        else if (a == "--list") list = true;
        else if (a == "--map") map = true;
        else if (a == "-v") verbose = true;
        else if (a == "--run") run = true;
        else if (a == "--run-in") runFolder = value("--run-in");
        else if (a == "--force") force = true;
        else if (a == "--") { // everything after -- is for the program --run starts
            for (++i; i < argc; ++i) runArgs.push_back(argv[i]);
        }
        else if (a == "--debug") gDebug = true;
        else if (a == "--profile") gProfile = true;
        else if (a == "--target") {
            std::string t = value("--target");
            gAmiga = t == "amiga";
            gC64 = t == "c64";
            if (gC64) gTarget = "mos";
            if (!gAmiga && !gC64) {
                std::fprintf(stderr, "vizcomp: unknown target '%s' (there's amiga, c64, and Windows without --target)\n", t.c_str());
                return 2;
            }
        }
        else if (a == "--release") gDebug = false;
        else if (a == "-g") gDebugInfo = true;
        else if (a == "-O0" || a == "-O1" || a == "-O2" || a == "-O3" || a == "-Os" || a == "-Oz") optLevel = a;
        else if (a.rfind("-l", 0) == 0 || a.rfind("-L", 0) == 0) linkInputs.push_back(a);
        else if (a == "-I") gImportDirs.push_back(value("-I"));
        else if (a.rfind("-I", 0) == 0) gImportDirs.push_back(a.substr(2));
        else if (a.rfind("-D", 0) == 0 && a.size() > 2) defines.push_back(a);
        else if (a == "-h" || a == "--help") {
            usage();
            return 0;
        } else if (!a.empty() && a[0] == '-') {
            std::fprintf(stderr, "vizcomp: unknown option '%s'\n", a.c_str());
            usage();
            return 2;
        } else if (endsWith(a, ".vc")) vcFiles.push_back(a);
        else linkInputs.push_back(a);
    }
    if (vcFiles.empty() && (linkInputs.empty() || !endsWith(output, ".lib"))) { // a library can be C files alone
        usage();
        return 2;
    }
    if (gAmiga && (gProfile || run || endsWith(output, ".lib"))) {
        std::fprintf(stderr, "vizcomp: --target amiga has no --profile, --run or .lib output\n");
        return 2;
    }
    if (!gAmiga && endsWith(output, ".adf")) {
        std::fprintf(stderr, "vizcomp: an .adf is an Amiga's floppy disk, so it needs --target amiga\n");
        return 2;
    }
    if (gC64 && (gDebug || gDebugInfo || gProfile || run || endsWith(output, ".lib"))) {
        std::fprintf(stderr, "vizcomp: --target c64 has no --debug, -g, --profile, --run or .lib output\n");
        return 2;
    }
    if (optLevel.empty()) optLevel = gDebug ? "-O0" : gC64 ? "-Os" : "-O2";
    gDebugInfo |= gDebug;
    gOptimized = optLevel != "-O0";

    if (output.empty()) output = fs::path(vcFiles[0]).replace_extension(gC64 ? ".prg" : gAmiga ? "" : ".exe").string();

    // What the output depends on besides the files read: the options, with full paths (as well as the paths given, which
    // messages in the program can show), so the same command in another folder isn't taken for the same build.
    const std::string depFile = output + ".dep";
    const std::string runtime = findRuntime();
    if (!runtime.empty()) gLibDir = fs::absolute(runtime).lexically_normal().parent_path().parent_path() / "lib";
    {
        auto pathOption = [](const std::string& opt, const std::string& path) {
            std::error_code ec;
            std::string full = fs::absolute(path, ec).lexically_normal().string();
            gDeps.option(opt + path + (full == path ? "" : " (" + full + ")"));
        };
        std::error_code ec;
        gDeps.option("-o " + fs::absolute(output, ec).lexically_normal().string());
        for (auto& vc : vcFiles) pathOption("source ", vc);
        for (auto& dir : gImportDirs) pathOption("-I", dir.string());
        for (auto& in : linkInputs) {
            if (in.rfind("-l", 0) == 0) gDeps.option(in);
            else if (in.rfind("-L", 0) == 0) pathOption("-L", in.substr(2));
            else pathOption("link ", in);
        }
        for (auto& d : defines) gDeps.option(d);
        gDeps.option(optLevel);
        gDeps.option(gDebug ? "--debug" : "--release");
        if (gDebugInfo) gDeps.option("-g");
        if (gProfile) gDeps.option("--profile");
        if (gC64) gDeps.option("--target c64");
        if (gAmiga) gDeps.option("--target amiga");
        if (list) gDeps.option("--list");
        if (map) gDeps.option("--map");
        if (const char* env = std::getenv("VIZC_CLANG")) gDeps.option(std::string("clang ") + env);
        if (!runtime.empty()) pathOption("runtime ", runtime);
    }
    // True if the last build is still good. Otherwise says why not.
    auto upToDate = [&] {
        if (force) return false;
        std::string why = gDeps.staleReason(depFile);
        std::fprintf(stderr, "vizcomp: %s\n", why.empty() ? (output + " is up to date").c_str() : ("building " + output + ": " + why).c_str());
        if (why.empty()) timings.reported = true; // nothing was timed
        return why.empty();
    };
    // After a build: flushes what it wrote, and writes the dependency file (for the next build to check).
    auto writeDependencies = [&](const std::vector<fs::path>& outputs) {
        for (auto& o : outputs) {
            flushFile(o);
            gDeps.output(o);
        }
        if (!gDeps.write(depFile)) std::fprintf(stderr, "vizcomp: warning: cannot write '%s'\n", depFile.c_str());
    };

    // ---- IR only: one .vc file in, one .ll file out.
    if (!runArgs.empty() && !run) {
        std::fprintf(stderr, "vizcomp: arguments after -- are for the program, so they need --run\n");
        return 2;
    }
    if (endsWith(output, ".ll")) {
        if (run) {
            std::fprintf(stderr, "vizcomp: --run needs a program to run; -o <file>.ll only writes LLVM IR\n");
            return 2;
        }
        if (vcFiles.size() != 1 || !linkInputs.empty()) {
            std::fprintf(stderr, "vizcomp: -o <file>.ll takes exactly one .vc file\n");
            return 2;
        }
        if (upToDate()) return 0;
        gDeps.input(selfPath());
        std::string ir;
        if (!compileToIr(vcFiles[0], ir)) return 1;
        fillHeatCount(ir);
        if (!timings.time(WriteIr, [&] { return writeFile(output, ir); })) return 2;
        writeDependencies({output});
        return 0;
    }

    // ---- static library: the same objects as an exe (each .vc file and the runtime), archived instead of linked.
    bool buildLib = endsWith(output, ".lib");
    if (buildLib) {
        if (run || map || gProfile) {
            std::fprintf(stderr, "vizcomp: %s needs an exe; -o <file>.lib builds a static library\n",
                         run ? "--run" : map ? "--map" : "--profile");
            return 2;
        }
        for (auto& in : linkInputs) {
            if (in.rfind("-l", 0) == 0 || in.rfind("-L", 0) == 0 || endsWith(in, ".lib")) {
                std::fprintf(stderr, "vizcomp: '%s': a static library isn't linked, so it can't take libraries; "
                                     "pass them when linking the exe that uses it\n", in.c_str());
                return 2;
            }
        }
    }

    // ---- exe: compile every .vc to a .ll beside the exe, then link with clang.
    if (upToDate()) return run ? runProgram(fs::absolute(output).string(), runArgs, verbose, runFolder) : 0;
    gDeps.input(selfPath());
    recordLinkInputs(linkInputs);
    fs::path outDir = fs::path(output).parent_path();
    if (!outDir.empty()) {
        std::error_code ec;
        fs::create_directories(outDir, ec);
    }
    // Intermediate files go in a temporary folder that is removed afterwards.
    // With --list the .ll files are written next to the exe instead.
    std::error_code ec;
    fs::path tempDir = fs::temp_directory_path(ec) / ("vizcomp-" + std::to_string(std::random_device{}()));
    fs::create_directories(tempDir, ec);
    if (ec) {
        std::fprintf(stderr, "vizcomp: cannot create a temporary folder: %s\n", ec.message().c_str());
        return 2;
    }
    struct TempCleanup {
        fs::path dir;
        ~TempCleanup() {
            std::error_code ec;
            fs::remove_all(dir, ec);
        }
    } cleanup{tempDir};
    fs::path llDir = list ? outDir : tempDir;

    std::vector<fs::path> llFiles;
    std::vector<fs::path> outputs{output}; // everything the build leaves behind
    bool ok = true;
    std::vector<std::string> irs; // written once every file is compiled: --profile needs the final function count
    for (auto& vc : vcFiles) {
        std::string ir;
        if (!compileToIr(vc, ir)) {
            ok = false;
            continue;
        }
        irs.push_back(std::move(ir));
        llFiles.push_back(llDir / fs::path(vc).filename().replace_extension(".ll"));
    }
    if (!ok) return 1;
    if (list) outputs.insert(outputs.end(), llFiles.begin(), llFiles.end());
    for (size_t i = 0; i < irs.size(); ++i) {
        fillHeatCount(irs[i]);
        if (!timings.time(WriteIr, [&] { return writeFile(llFiles[i].string(), irs[i]); })) return 2;
    }

    if (gAmiga) { // the IR becomes C, which GCC compiles and links into an ELF file, and elf2hunk makes that an AmigaOS executable
        const fs::path rt = fs::path(runtime).parent_path() / "amiga";
        if (runtime.empty() || !fs::exists(rt / "vizrt_amiga.c")) {
            std::fprintf(stderr, "vizcomp: cannot find the Amiga runtime (runtime\\amiga)\n");
            return 2;
        }
        const char* env = std::getenv("VIZC_AMIGA"); // the tools' folder, if it isn't VizC's tools\m68k-amiga-elf
        const fs::path tools = env && *env ? fs::path(env) : rt.parent_path().parent_path() / "tools" / "m68k-amiga-elf";
        const fs::path gcc = tools / "opt" / "bin" / "m68k-amiga-elf-gcc.exe";
        if (!fs::exists(gcc)) {
            std::fprintf(stderr, "vizcomp: --target amiga needs GCC for the Amiga, and it isn't in %s; tools\\setup_toolchains.ps1 installs it, or set "
                                 "VIZC_AMIGA to its folder\n", tools.string().c_str());
            return 2;
        }
        if (!fs::exists(tools / "opt" / "m68k-amiga-elf" / "sys-include" / "exec" / "types.h")) {
            std::fprintf(stderr, "vizcomp: --target amiga needs the AmigaOS headers, and they aren't in %s; VizC's release has them, "
                                 "and tools\\setup_toolchains.ps1 amiga -Force in the repository gets them from it\n", (tools / "opt" / "m68k-amiga-elf" / "sys-include").string().c_str());
            return 2;
        }
        std::vector<std::string> cmd = {gcc.string(), "-m68000", optLevel, "-std=gnu17", "-w", "-ffreestanding", "-nostdlib",
                                        "-fomit-frame-pointer", "-ffunction-sections", "-fdata-sections",
                                        // what VIZC code may do that C code may not
                                        "-fno-strict-aliasing", "-fwrapv", "-fno-delete-null-pointer-checks",
                                        "-fno-tree-loop-distribute-patterns", // memset isn't to be compiled into a call to itself
                                        "-I" + (tools / "opt" / "m68k-amiga-elf" / "sys-include").string(),
                                        "-Wl,--emit-relocs,--gc-sections,--no-warn-rwx-segments", "-T", (rt / "link.ld").string()};
        gDeps.input((rt / "link.ld").string());
        if (gDebugInfo) cmd.insert(cmd.end(), {"-g", "-gdwarf-4"});
        if (gDebug) cmd.push_back("-DVIZC_DEBUG=1");
        cmd.insert(cmd.end(), defines.begin(), defines.end());
        for (size_t i = 0; i < irs.size(); ++i) {
            const std::string c = fs::path(llFiles[i]).replace_extension(".c").string();
            try {
                if (!writeFile(c, irToC(irs[i]))) return 2;
            } catch (const std::exception& e) {
                std::fprintf(stderr, "vizcomp: %s\n", e.what());
                return 1;
            }
            cmd.push_back(c);
            if (list) outputs.push_back(c);
        }
        for (const char* name : {"crt0.asm", "support.asm", "stack.asm"}) {
            const fs::path source = rt / name;
            const std::string o = (tempDir / name).string() + ".o";
            gDeps.input(source.string());
            if (runCommand({(tools / "vasmm68k_mot.exe").string(), "-m68000", "-Felf", "-quiet", "-x", "-nowarn=62", "-o", o,
                            source.string()}, verbose) != 0) return 1;
            cmd.push_back(o);
        }
        for (const char* name : {"vizrt_amiga.c", "math64.c", "cmath.c"}) {
            gDeps.cSource(rt / name);
            cmd.push_back((rt / name).string());
        }
        cmd.insert(cmd.end(), linkInputs.begin(), linkInputs.end());
        if (map) {
            const std::string mapFile = fs::path(output).replace_extension(".map").string();
            cmd.push_back("-Wl,-Map=" + mapFile);
            outputs.push_back(mapFile);
        }
        const std::string elf = gDebugInfo ? fs::path(output).replace_extension(".elf").string() : (tempDir / "program.elf").string();
        if (gDebugInfo) outputs.push_back(elf); // what a debugger reads, as MadUAE does
        cmd.insert(cmd.end(), {"-o", elf});
        const bool disk = endsWith(output, ".adf"); // a floppy that runs the program, instead of the program by itself
        const std::string program = disk ? (tempDir / "program").string() : output;
        if (timings.time(Link, [&] { return runCommand(cmd, verbose); }) != 0 ||
            runCommand({(tools / "elf2hunk.exe").string(), elf, program, "-s"}, verbose) != 0) {
            std::fprintf(stderr, "vizcomp: building for the Amiga failed\n");
            return 1;
        }
        if (disk) {
            try {
                std::ifstream in(program, std::ios::binary);
                const std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
                if (!writeFile(output, amigaDisk(bytes, fs::path(output).stem().string()))) return 2;
            } catch (const std::exception& e) {
                std::fprintf(stderr, "vizcomp: %s\n", e.what());
                return 1;
            }
        }
        writeDependencies(outputs);
        return 0;
    }

    if (gC64) { // llvm-mos compiles, optimises and links it all as one program
        const fs::path rt = fs::path(runtime).parent_path() / "vizrt_c64.c";
        if (runtime.empty() || !fs::exists(rt)) {
            std::fprintf(stderr, "vizcomp: cannot find the C64 runtime (runtime\\vizrt_c64.c)\n");
            return 2;
        }
        const char* env = std::getenv("VIZC_MOS"); // its folder, if it isn't VizC's tools\llvm-mos
        const fs::path mos = env && *env ? fs::path(env) : rt.parent_path().parent_path() / "tools" / "llvm-mos";
        if (!fs::exists(mos / "bin" / "mos-c64.cfg")) {
            std::fprintf(stderr, "vizcomp: --target c64 needs llvm-mos, and it isn't in %s; tools\\setup_toolchains.ps1 installs it, or set VIZC_MOS to its "
                                 "folder\n", mos.string().c_str());
            return 2;
        }
        gDeps.cSource(rt);
        std::vector<std::string> cmd = {(mos / "bin" / "clang").string(), "--config", "mos-c64.cfg", optLevel,
                                        "-Wno-override-module"};
        for (auto& ll : llFiles) cmd.push_back(ll.string());
        cmd.push_back(rt.string());
        cmd.insert(cmd.end(), linkInputs.begin(), linkInputs.end());
        if (map) cmd.push_back("-Wl,-Map," + fs::path(output).replace_extension(".map").string());
        cmd.push_back("-lexit-return"); // main returning goes back to BASIC, not into an endless loop
        cmd.insert(cmd.end(), {"-o", output});
        if (timings.time(Link, [&] { return runCommand(cmd, verbose); }) != 0) {
            std::fprintf(stderr, "vizcomp: llvm-mos failed\n");
            return 1;
        }
        writeDependencies(outputs);
        return 0;
    }

    const bool needsRuntime = !vcFiles.empty();
    if (needsRuntime && (runtime.empty() || !fs::exists(runtime))) {
        std::fprintf(stderr, "vizcomp: cannot find the VIZC runtime (runtime\\vizrt.c); set VIZC_RUNTIME to its path\n");
        return 2;
    }
    std::string clang = findClang();
    if (clang.empty()) {
        std::fprintf(stderr,
                     "vizcomp: cannot find clang. Install \"C++ Clang Compiler for Windows\" in the Visual Studio "
                     "Installer, add clang to PATH, or set VIZC_CLANG to its path\n");
        return 2;
    }

    gDeps.input(clang);
    if (needsRuntime) gDeps.cSource(runtime);
    const fs::path natvis = fs::path(runtime).parent_path() / "vizc.natvis";
    if (gDebugInfo && !buildLib) gDeps.input(natvis);

    // Compile each .ll, and the runtime, to an object file named after its source, so the
    // linker (and its map file) shows hello.obj and vizc_runtime.obj rather than temporary names.
    std::vector<std::string> objects;
    auto compile = [&](const fs::path& src, const std::string& objName, bool isRuntime) {
        fs::path obj = tempDir / objName;
        // Each function and global gets its own section, so the linker can drop the ones nothing uses.
        std::vector<std::string> cmd = {clang, optLevel, "-target", kTriple, "-Wno-override-module",
                                        "-ffunction-sections", "-fdata-sections"};
        // Unwind tables for the runtime too, so stacks can be walked through it (stacktrace(), debuggers).
        if (isRuntime) cmd.insert(cmd.end(), {"-ffreestanding", "-fasynchronous-unwind-tables"});
        if (isRuntime && gProfile) cmd.push_back("-DVIZC_PROFILE=1"); // it counts allocations, which other builds needn't pay for
        if (gDebugInfo) cmd.insert(cmd.end(), {"-g", "-gcodeview"});
        cmd.insert(cmd.end(), {"-c", src.string(), "-o", obj.string()});
        objects.push_back(obj.string());
        return timings.time(Compile, [&] { return runCommand(cmd, verbose); }) == 0;
    };
    for (auto& ll : llFiles)
        if (!compile(ll, ll.stem().string() + ".obj", false)) ok = false;
    if (needsRuntime && !compile(runtime, "vizc_runtime.obj", true)) ok = false;
    if (!ok) {
        std::fprintf(stderr, "vizcomp: clang failed to compile\n");
        return 1;
    }

    if (buildLib) {
        // Other inputs on the command line (.obj files, or .c files clang compiles first) go into the library too.
        for (auto& in : linkInputs) {
            if (endsWith(in, ".obj") || endsWith(in, ".o")) {
                objects.push_back(in);
                continue;
            }
            fs::path obj = tempDir / fs::path(in).filename().replace_extension(".obj");
            std::vector<std::string> cmd = {clang, optLevel, "-target", kTriple, "-ffreestanding",
                                            "-ffunction-sections", "-fdata-sections"};
            cmd.insert(cmd.end(), defines.begin(), defines.end());
            if (gDebugInfo) cmd.insert(cmd.end(), {"-g", "-gcodeview"});
            cmd.insert(cmd.end(), {"-c", in, "-o", obj.string()});
            objects.push_back(obj.string());
            if (timings.time(Compile, [&] { return runCommand(cmd, verbose); }) != 0) {
                std::fprintf(stderr, "vizcomp: clang failed to compile '%s'\n", in.c_str());
                return 1;
            }
        }
        // llvm-lib names each member by the path it was given, so it runs in the temporary folder, where the
        // objects and the library get plain names (mylib.obj, vizc_runtime.obj), and the library is copied out after.
        std::string librarian = findLibrarian(clang);
        if (librarian.find_first_of("/\\") != std::string::npos) librarian = fs::absolute(librarian).string();
        std::string libName = fs::path(output).filename().string();
        std::vector<std::string> cmd = {librarian, "/nologo", "/machine:x64", "/out:" + libName};
        for (auto& obj : objects) {
            fs::path o(obj);
            cmd.push_back(o.parent_path() == tempDir ? o.filename().string() : fs::absolute(o).string());
        }
        fs::path cwd = fs::current_path(ec);
        fs::current_path(tempDir, ec);
        int rc = timings.time(Archive, [&] { return runCommand(cmd, verbose); });
        fs::current_path(cwd, ec);
        fs::path tempLib = tempDir / libName;
        if (rc == 0) {
            fs::copy_file(tempLib, output, fs::copy_options::overwrite_existing, ec);
            if (ec) {
                std::fprintf(stderr, "vizcomp: cannot write '%s': %s\n", output.c_str(), ec.message().c_str());
                return 2;
            }
        }
        if (rc != 0) {
            std::fprintf(stderr, "vizcomp: llvm-lib failed to build '%s'\n", output.c_str());
            return 1;
        }
        writeDependencies(outputs);
        return 0;
    }

    // Link. No C runtime: vizcomp's mainCRTStartup is the entry point, the runtime supplies the
    // helpers LLVM code needs (memcpy, __chkstk, ...), and kernel32 is the only default library. After it comes ucrt, for
    // the maths functions in lib\std\math.vc: a program that calls none of them doesn't use its DLL, which is part of Windows.
    // /OPT:REF drops functions and data nothing refers to (unused runtime and program functions alike),
    // and /OPT:ICF folds identical ones together.
    // With debug information: a PDB beside the exe, with runtime\vizc.natvis in it (how debuggers show VIZC's
    // strings, arrays and so on), and no folding of identical functions, which would confuse breakpoints.
    std::vector<std::string> cmd = {clang, "-target", kTriple, "-nostdlib", "-Xlinker", "/NODEFAULTLIB",
                                    "-Xlinker", "/SUBSYSTEM:CONSOLE", "-Xlinker", "/OPT:REF"};
    if (gDebugInfo) {
        cmd.insert(cmd.end(), {"-Xlinker", "/DEBUG"});
        if (fs::exists(natvis)) cmd.insert(cmd.end(), {"-Xlinker", "/NATVIS:" + natvis.string()});
    } else cmd.insert(cmd.end(), {"-Xlinker", "/OPT:ICF"});
#if !defined(_WIN32)
    cmd.push_back("-fuse-ld=lld");
#endif
    if (map) cmd.insert(cmd.end(), {"-Xlinker", "/MAP:" + fs::path(output).replace_extension(".map").string()});
    cmd.insert(cmd.end(), objects.begin(), objects.end());
    cmd.insert(cmd.end(), defines.begin(), defines.end());
    cmd.insert(cmd.end(), linkInputs.begin(), linkInputs.end());
    cmd.push_back("-lkernel32");
#if defined(_WIN32)
    cmd.push_back("-lucrt");
#endif
    cmd.insert(cmd.end(), {"-o", output});

    if (timings.time(Link, [&] { return runCommand(cmd, verbose); }) != 0) {
        std::fprintf(stderr, "vizcomp: linking failed\n");
        return 1;
    }
    if (gDebugInfo) outputs.push_back(fs::path(output).replace_extension(".pdb"));
    if (map) outputs.push_back(fs::path(output).replace_extension(".map"));
    writeDependencies(outputs);
    if (!run) return 0;
    timings.optLevel = optLevel; // (otherwise set as main returns)
    timings.report();            // before the program's own output
    return runProgram(fs::absolute(output).string(), runArgs, verbose, runFolder);
}
