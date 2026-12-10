#include "Diagnostics.h"
#include <cstdio>

namespace viz {

void Diagnostics::error(SourceLoc loc, const std::string& msg) {
    ++errors_;
    std::fprintf(stderr, "%s(%d,%d): error: %s\n", fileName(loc.file).c_str(), loc.line, loc.col, msg.c_str());
}

void Diagnostics::warning(SourceLoc loc, const std::string& msg) {
    ++warnings_;
    std::fprintf(stderr, "%s(%d,%d): warning: %s\n", fileName(loc.file).c_str(), loc.line, loc.col, msg.c_str());
}

} // namespace viz
