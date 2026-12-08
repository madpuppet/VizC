// vizcomp: compiles a VIZC source file (.vc) to LLVM IR (.ll).
//
//   vizcomp source.vc [-o out.ll] [--target <triple>] [--tokens]
//
// Then build and link with C using clang, e.g.
//   clang source.ll main.c -o app.exe
#include "IrGen.h"
#include "Lexer.h"
#include "Parser.h"
#include "Sema.h"
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iostream>
#include <sstream>

using namespace viz;

static void usage() {
    std::fprintf(stderr,
                 "usage: vizcomp <source.vc> [-o <output.ll>] [--target <triple>] [--tokens]\n"
                 "  -o <file>          output file (default: source name with .ll)\n"
                 "  --target <triple>  set the LLVM target triple (default on Windows: x86_64-pc-windows-msvc)\n"
                 "  --tokens           print the token stream and stop\n");
}

int main(int argc, char** argv) {
    std::string input, output;
#if defined(_WIN32) && defined(_M_ARM64)
    std::string triple = "aarch64-pc-windows-msvc";
#elif defined(_WIN32)
    std::string triple = "x86_64-pc-windows-msvc";
#else
    std::string triple; // let clang use its default
#endif
    bool dumpTokens = false;
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "-o" && i + 1 < argc) output = argv[++i];
        else if (a == "--target" && i + 1 < argc) triple = argv[++i];
        else if (a == "--tokens") dumpTokens = true;
        else if (a == "-h" || a == "--help") {
            usage();
            return 0;
        } else if (!a.empty() && a[0] == '-') {
            std::fprintf(stderr, "vizcomp: unknown option '%s'\n", a.c_str());
            usage();
            return 2;
        } else if (input.empty()) input = a;
        else {
            std::fprintf(stderr, "vizcomp: only one source file is supported for now\n");
            return 2;
        }
    }
    if (input.empty()) {
        usage();
        return 2;
    }

    std::ifstream in(input, std::ios::binary);
    if (!in) {
        std::fprintf(stderr, "vizcomp: cannot open '%s'\n", input.c_str());
        return 2;
    }
    std::stringstream ss;
    ss << in.rdbuf();
    std::string src = ss.str();

    Diagnostics diag(input);
    Lexer lexer(src, diag);
    std::vector<Token> toks = lexer.tokenize();

    if (dumpTokens) {
        for (auto& t : toks)
            std::printf("%d:%d\t%-18s %s\n", t.loc.line, t.loc.col, tokName(t.kind), t.text.c_str());
        return diag.errorCount() ? 1 : 0;
    }

    Parser parser(std::move(toks), diag);
    Module module = parser.parseModule();
    if (diag.errorCount() == 0) {
        Sema sema(diag);
        sema.run(module);
    }
    if (diag.errorCount()) {
        std::fprintf(stderr, "%d error(s)\n", diag.errorCount());
        return 1;
    }

    std::string base = input;
    size_t slash = base.find_last_of("/\\");
    std::string fileName = slash == std::string::npos ? base : base.substr(slash + 1);
    IrGen gen(diag);
    std::string ir = gen.generate(module, fileName, triple);

    if (output.empty()) {
        size_t dot = base.find_last_of('.');
        output = (dot != std::string::npos && (slash == std::string::npos || dot > slash) ? base.substr(0, dot) : base) +
                 ".ll";
    }
    std::ofstream out(output, std::ios::binary);
    if (!out) {
        std::fprintf(stderr, "vizcomp: cannot write '%s'\n", output.c_str());
        return 2;
    }
    out << ir;
    return 0;
}
