#pragma once
#include <string>
// --target amiga: the program's LLVM IR as C, for GCC's 68000 back end (released LLVMs don't have an M68k one).
// It reads the IR that IrGen writes, not LLVM IR in general. Throws std::runtime_error for anything it doesn't know.
std::string irToC(const std::string& ir);
