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
    StringLit,
    // keywords
    KwNumeric, KwVoid, KwString, // KwNumeric: i8 u8 i16 u16 i32 u32 i64 u64 f32 f64 (spelling in text)
    KwStruct, KwReturn, KwExtern, KwThis, KwFunction, KwCast, KwIf, KwElif, KwElse, KwTrue, KwFalse, KwBool, KwArray, KwIterate, KwCountUp, KwCountDown, KwWhile, KwEnum, KwHashtable, KwPointer, KwUnion, KwTypedef, KwNullptr, KwNew, KwDelete, KwAtomic, KwVolatile, KwSwitch, KwCase, KwDefault, KwBreak, KwContinue,
    // punctuation
    LParen, RParen, LBrace, RBrace, LBracket, RBracket, Semi, Comma, Dot, DotDot, Assign, Bind, Less, Greater, LessEq, GreaterEq, EqEq, NotEq, AndAnd, OrOr, Bang, PlusAssign, MinusAssign, StarAssign, SlashAssign,
    Shl, Shr, // << and >>: the parser joins two touching < or > (the lexer keeps them apart for array<array<T,N>>)
   
    Plus, Minus, Star, Slash, Percent, Pipe, Amp, Caret,
    Tilde, Colon, PipeAssign, AmpAssign, CaretAssign, // ~ : |= &= ^=
};

struct Token {
    Tok kind = Tok::Eof;
    SourceLoc loc;
    std::string text;
    uint64_t intValue = 0;
    double floatValue = 0.0;
    std::string strValue; // StringLit: the bytes, escapes decoded
};

const char* tokName(Tok t);

} // namespace viz
