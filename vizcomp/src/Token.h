#pragma once
#include "Diagnostics.h"
#include <cstdint>
#include <string>

namespace viz {

enum class Tok {
    Eof,
    Error,
    Ident,
    IntLit,
    FloatLit,
    // keywords
    KwU8, KwI32, KwF64, KwVoid, KwStruct, KwReturn, KwExtern, KwThis, KwFunction,
    // punctuation
    LParen, RParen, LBrace, RBrace, LBracket, RBracket, Semi, Comma, Dot, Assign, Bind,
    Plus, Minus, Star, Slash, Percent, Pipe, Amp, Caret,
};

struct Token {
    Tok kind = Tok::Eof;
    SourceLoc loc;
    std::string text;
    uint64_t intValue = 0;
    double floatValue = 0.0;
};

const char* tokName(Tok t);

} // namespace viz
