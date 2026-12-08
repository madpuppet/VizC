// vizcomp: the VIZC compiler.
//
// Compile one file to LLVM IR:
//   vizcomp source.vc [-o source.ll]
//
// Or build an exe in one step (vizcomp runs clang for you):
//   vizcomp a.vc b.vc [extra.c lib.lib ...] -o app.exe [--nocrt] [-O2]
//
// See usage() for every option.
#include "IrGen.h"
#include "Lexer.h"
#include "Parser.h"
#include "Sema.h"
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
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

static void usage() {
    std::fprintf(stderr,
        "usage: vizcomp <inputs...> [-o <output>] [options]\n"
        "\n"
        "Inputs are .vc files; when building an exe, .c/.obj/.lib files and -l<lib>/-L<dir> are\n"
        "passed to clang too.\n"
        "The output decides what is built:\n"
        "  -o out.ll           LLVM IR for a single .vc file (the default is <source>.ll)\n"
        "  -o out.exe          a program: each .vc becomes a .ll next to the exe, then clang\n"
        "                      compiles and links them with the VIZC runtime\n"
        "\n"
        "Options:\n"
        "  --nocrt             build without the C runtime: the exe needs only kernel32.dll\n"
        "  -O0 -O1 -O2 -O3     optimisation level passed to clang (default -O2)\n"
        "  --target <triple>   LLVM target triple (default on Windows: x86_64-pc-windows-msvc)\n"
        "  --clang <path>      clang to use (default: VIZC_CLANG, PATH, then Visual Studio's)\n"
        "  --runtime <file>    vizrt.c to use (default: VIZC_RUNTIME, else runtime\\vizrt.c\n"
        "                      found next to vizcomp.exe or in a folder above it)\n"
        "  -v                  print the clang command line\n"
        "  --tokens            print the token stream of the first input and stop\n");
}

static bool endsWith(const std::string& s, const std::string& suffix) {
    if (s.size() < suffix.size()) return false;
    for (size_t i = 0; i < suffix.size(); ++i)
        if (std::tolower(static_cast<unsigned char>(s[s.size() - suffix.size() + i])) != suffix[i]) return false;
    return true;
}

static bool readFile(const std::string& path, std::string& out) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    std::stringstream ss;
    ss << in.rdbuf();
    out = ss.str();
    return true;
}

// Compiles one .vc file to LLVM IR text. Returns false (after printing errors) on failure.
static bool compileToIr(const std::string& input, const std::string& triple, bool noCrt, std::string& ir) {
    std::string src;
    if (!readFile(input, src)) {
        std::fprintf(stderr, "vizcomp: cannot open '%s'\n", input.c_str());
        return false;
    }
    Diagnostics diag(input);
    Lexer lexer(src, diag);
    Parser parser(lexer.tokenize(), diag);
    Module module = parser.parseModule();
    if (diag.errorCount() == 0) {
        Sema sema(diag);
        sema.run(module);
    }
    if (diag.errorCount()) {
        std::fprintf(stderr, "%d error(s)\n", diag.errorCount());
        return false;
    }
    IrGen gen(diag);
    ir = gen.generate(module, fs::path(input).filename().string(), triple, noCrt);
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

static fs::path selfDirectory() {
#if defined(_WIN32)
    char buf[MAX_PATH * 4];
    DWORD n = GetModuleFileNameA(nullptr, buf, sizeof buf);
    if (n > 0 && n < sizeof buf) return fs::path(buf).parent_path();
#else
    std::error_code ec;
    fs::path p = fs::read_symlink("/proc/self/exe", ec);
    if (!ec) return p.parent_path();
#endif
    return fs::current_path();
}

static std::string findRuntime(const std::string& explicitPath) {
    if (!explicitPath.empty()) return explicitPath;
    if (const char* env = std::getenv("VIZC_RUNTIME")) return env;
    // vizcomp.exe normally lives in bin\x64\<Config>, three levels below the repo root.
    fs::path dir = selfDirectory();
    for (int i = 0; i < 5 && !dir.empty(); ++i) {
        fs::path candidate = dir / "runtime" / "vizrt.c";
        if (fs::exists(candidate)) return candidate.string();
        if (dir == dir.parent_path()) break;
        dir = dir.parent_path();
    }
    return "";
}

#if defined(_WIN32)
static std::string trim(std::string s) {
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) s.pop_back();
    return s;
}
#endif

static std::string findClang(const std::string& explicitPath) {
    if (!explicitPath.empty()) return explicitPath;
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
            if (std::fgets(line, sizeof line, p)) result = trim(line);
            _pclose(p);
            if (!result.empty() && fs::exists(result)) return result;
        }
    }
    return "";
#else
    return "clang";
#endif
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

int main(int argc, char** argv) {
    std::vector<std::string> inputs;
    std::string output, clangPath, runtimePath, optLevel = "-O2";
#if defined(_WIN32) && defined(_M_ARM64)
    std::string triple = "aarch64-pc-windows-msvc";
#elif defined(_WIN32)
    std::string triple = "x86_64-pc-windows-msvc";
#else
    std::string triple; // let clang use its default
#endif
    bool dumpTokens = false, noCrt = false, verbose = false;

    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        auto value = [&](const char* opt) -> std::string {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "vizcomp: %s needs a value\n", opt);
                std::exit(2);
            }
            return argv[++i];
        };
        if (a == "-o") output = value("-o");
        else if (a == "--target") triple = value("--target");
        else if (a == "--clang") clangPath = value("--clang");
        else if (a == "--runtime") runtimePath = value("--runtime");
        else if (a == "--nocrt") noCrt = true;
        else if (a == "--tokens") dumpTokens = true;
        else if (a == "-v") verbose = true;
        else if (a == "-O0" || a == "-O1" || a == "-O2" || a == "-O3") optLevel = a;
        else if (a.rfind("-l", 0) == 0 || a.rfind("-L", 0) == 0) inputs.push_back(a); // passed to the linker
        else if (a == "-h" || a == "--help") {
            usage();
            return 0;
        } else if (!a.empty() && a[0] == '-') {
            std::fprintf(stderr, "vizcomp: unknown option '%s'\n", a.c_str());
            usage();
            return 2;
        } else inputs.push_back(a);
    }
    if (inputs.empty()) {
        usage();
        return 2;
    }

    if (dumpTokens) {
        std::string src;
        if (!readFile(inputs[0], src)) {
            std::fprintf(stderr, "vizcomp: cannot open '%s'\n", inputs[0].c_str());
            return 2;
        }
        Diagnostics diag(inputs[0]);
        Lexer lexer(src, diag);
        for (auto& t : lexer.tokenize())
            std::printf("%d:%d\t%-18s %s\n", t.loc.line, t.loc.col, tokName(t.kind), t.text.c_str());
        return diag.errorCount() ? 1 : 0;
    }

    std::vector<std::string> vcFiles, linkFiles;
    for (auto& in : inputs) (endsWith(in, ".vc") ? vcFiles : linkFiles).push_back(in);
    bool buildExe = endsWith(output, ".exe") || (!output.empty() && !endsWith(output, ".ll") && !linkFiles.empty());

    // ---- .ll output: one .vc file in, one .ll file out.
    if (!buildExe) {
        if (vcFiles.size() != 1 || !linkFiles.empty()) {
            std::fprintf(stderr, "vizcomp: to compile several files, or .c/.lib files, build an exe with -o <name>.exe\n");
            return 2;
        }
        std::string ir;
        if (!compileToIr(vcFiles[0], triple, noCrt, ir)) return 1;
        if (output.empty()) output = fs::path(vcFiles[0]).replace_extension(".ll").string();
        return writeFile(output, ir) ? 0 : 2;
    }

    if (noCrt && triple.find("windows") == std::string::npos) {
        std::fprintf(stderr, "vizcomp: --nocrt is only supported for Windows targets so far\n");
        return 2;
    }

    // ---- exe output: compile every .vc to a .ll beside the exe, then link with clang.
    fs::path outDir = fs::path(output).parent_path();
    if (!outDir.empty()) {
        std::error_code ec;
        fs::create_directories(outDir, ec);
    }
    std::vector<std::string> llFiles;
    bool ok = true;
    for (auto& vc : vcFiles) {
        std::string ir;
        if (!compileToIr(vc, triple, noCrt, ir)) {
            ok = false;
            continue;
        }
        fs::path ll = outDir / fs::path(vc).filename().replace_extension(".ll");
        if (!writeFile(ll.string(), ir)) return 2;
        llFiles.push_back(ll.string());
    }
    if (!ok) return 1;

    std::string runtime = findRuntime(runtimePath);
    if (runtime.empty() || !fs::exists(runtime)) {
        std::fprintf(stderr, "vizcomp: cannot find the VIZC runtime (runtime\\vizrt.c); use --runtime <path> or set VIZC_RUNTIME\n");
        return 2;
    }
    std::string clang = findClang(clangPath);
    if (clang.empty()) {
        std::fprintf(stderr,
                     "vizcomp: cannot find clang. Install \"C++ Clang Compiler for Windows\" in the Visual Studio "
                     "Installer, add clang to PATH, or use --clang <path>\n");
        return 2;
    }

    std::vector<std::string> cmd = {clang, optLevel, "-Wno-override-module"};
    if (!triple.empty()) cmd.insert(cmd.end(), {"-target", triple});
    if (noCrt) {
        // No C runtime: the entry point is vizcomp's mainCRTStartup and only kernel32 is linked.
        cmd.insert(cmd.end(), {"-nostdlib", "-DVIZRT_NOCRT", "-Xlinker", "/NODEFAULTLIB", "-Xlinker",
                               "/SUBSYSTEM:CONSOLE"});
    }
    if (triple.find("windows") != std::string::npos) cmd.push_back("-lkernel32"); // vizrt writes output through kernel32
    cmd.insert(cmd.end(), llFiles.begin(), llFiles.end());
    cmd.push_back(runtime);
    cmd.insert(cmd.end(), linkFiles.begin(), linkFiles.end());
    cmd.insert(cmd.end(), {"-o", output});

    int rc = runCommand(cmd, verbose);
    if (rc != 0) {
        std::fprintf(stderr, "vizcomp: clang failed (exit code %d)\n", rc);
        return 1;
    }
    return 0;
}
