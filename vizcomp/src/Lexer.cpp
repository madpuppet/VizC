#include "Lexer.h"
#include <cctype>
#include <cerrno>
#include <cstdlib>
#include <unordered_map>

namespace viz {

const char* tokName(Tok t) {
    switch (t) {
    case Tok::Eof: return "end of file";
    case Tok::Error: return "invalid token";
    case Tok::Ident: return "identifier";
    case Tok::IntLit: return "integer literal";
    case Tok::FloatLit: return "floating literal";
    case Tok::StringLit: return "string literal";
    case Tok::KwString: return "'string'";
    case Tok::KwNumeric: return "a numeric type";
    case Tok::KwVoid: return "'void'";
    case Tok::KwStruct: return "'struct'";
    case Tok::KwReturn: return "'return'";
    case Tok::KwExtern: return "'extern'";
    case Tok::KwThis: return "'this'";
    case Tok::KwFunction: return "'function'";
    case Tok::KwCast: return "'cast'";
    case Tok::Less: return "'<'";
    case Tok::Greater: return "'>'";
    case Tok::Shl: return "'<<'";
    case Tok::Shr: return "'>>'";
    case Tok::LessEq: return "'<='";
    case Tok::GreaterEq: return "'>='";
    case Tok::EqEq: return "'=='";
    case Tok::NotEq: return "'!='";
    case Tok::AndAnd: return "'&&'";
    case Tok::OrOr: return "'||'";
    case Tok::Bang: return "'!'";
    case Tok::KwIf: return "'if'";
    case Tok::KwElif: return "'elif'";
    case Tok::KwElse: return "'else'";
    case Tok::KwTrue: return "'true'";
    case Tok::KwFalse: return "'false'";
    case Tok::KwBool: return "'bool'";
    case Tok::KwArray: return "'array'";
    case Tok::KwIterate: return "'iterate'";
    case Tok::KwCountUp: return "'countup'";
    case Tok::KwCountDown: return "'countdown'";
    case Tok::KwWhile: return "'while'";
    case Tok::KwEnum: return "'enum'";
    case Tok::KwTypedef: return "'typedef'";
    case Tok::KwNullptr: return "'nullptr'";
    case Tok::KwNew: return "'new'";
    case Tok::KwDelete: return "'delete'";
    case Tok::KwAtomic: return "'atomic'";
    case Tok::KwVolatile: return "'volatile'";
    case Tok::KwSwitch: return "'switch'";
    case Tok::KwCase: return "'case'";
    case Tok::KwDefault: return "'default'";
    case Tok::KwBreak: return "'break'";
    case Tok::KwContinue: return "'continue'";
    case Tok::KwUnion: return "'union'";
    case Tok::KwHashtable: return "'hashtable'";
    case Tok::KwPointer: return "'pointer'";
    case Tok::DotDot: return "'..'";
    case Tok::LParen: return "'('";
    case Tok::RParen: return "')'";
    case Tok::LBrace: return "'{'";
    case Tok::RBrace: return "'}'";
    case Tok::LBracket: return "'['";
    case Tok::RBracket: return "']'";
    case Tok::Semi: return "';'";
    case Tok::Comma: return "','";
    case Tok::Dot: return "'.'";
    case Tok::Assign: return "'='";
    case Tok::Bind: return "':='";
    case Tok::PlusAssign: return "'+='";
    case Tok::MinusAssign: return "'-='";
    case Tok::StarAssign: return "'*='";
    case Tok::SlashAssign: return "'/='";
    case Tok::Plus: return "'+'";
    case Tok::Minus: return "'-'";
    case Tok::Star: return "'*'";
    case Tok::Slash: return "'/'";
    case Tok::Percent: return "'%'";
    case Tok::Pipe: return "'|'";
    case Tok::Amp: return "'&'";
    case Tok::Caret: return "'^'";
    case Tok::Tilde: return "'~'";
    case Tok::Colon: return "':'";
    case Tok::PipeAssign: return "'|='";
    case Tok::AmpAssign: return "'&='";
    case Tok::CaretAssign: return "'^='";
    }
    return "?";
}

std::vector<Token> Lexer::tokenize() {
    std::vector<Token> toks;
    for (;;) {
        Token t = next();
        if (t.kind == Tok::Error) continue; // already reported
        toks.push_back(t);
        if (t.kind == Tok::Eof) break;
    }
    return toks;
}

char Lexer::advance() {
    char c = src_[pos_++];
    if (c == '\n') {
        ++loc_.line;
        loc_.col = 1;
    } else {
        ++loc_.col;
    }
    return c;
}

void Lexer::skipWhitespaceAndComments() {
    for (;;) {
        char c = peek();
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            advance();
        } else if (c == '/' && peek(1) == '/') {
            while (peek() != '\n' && peek() != '\0') advance();
        } else if (c == '/' && peek(1) == '*') {
            SourceLoc start = loc_;
            advance();
            advance();
            while (!(peek() == '*' && peek(1) == '/')) {
                if (peek() == '\0') {
                    diag_.error(start, "unterminated /* comment");
                    return;
                }
                advance();
            }
            advance();
            advance();
        } else {
            return;
        }
    }
}

Token Lexer::next() {
    skipWhitespaceAndComments();
    Token t;
    t.loc = loc_;
    char c = peek();
    if (c == '\0') {
        t.kind = Tok::Eof;
        return t;
    }
    if (std::isdigit(static_cast<unsigned char>(c)) ||
        (c == '.' && std::isdigit(static_cast<unsigned char>(peek(1)))))
        return lexNumber();
    if (std::isalpha(static_cast<unsigned char>(c)) || c == '_') return lexIdentOrKeyword();
    if (c == '"' || c == '\'') return lexString(c);

    advance();
    t.text = std::string(1, c);
    // Two-character operators: == != <= >= && ||
    static const struct { char a, b; Tok kind; } twoChar[] = {
        {'=', '=', Tok::EqEq}, {'!', '=', Tok::NotEq}, {'<', '=', Tok::LessEq},
        {'>', '=', Tok::GreaterEq}, {'&', '&', Tok::AndAnd}, {'|', '|', Tok::OrOr},
        {'.', '.', Tok::DotDot}, {'|', '=', Tok::PipeAssign}, {'&', '=', Tok::AmpAssign}, {'^', '=', Tok::CaretAssign},
    };
    for (auto& op : twoChar) {
        if (c == op.a && peek() == op.b) {
            advance();
            t.kind = op.kind;
            t.text += op.b;
            return t;
        }
    }
    switch (c) {
    case '(': t.kind = Tok::LParen; break;
    case ')': t.kind = Tok::RParen; break;
    case '{': t.kind = Tok::LBrace; break;
    case '}': t.kind = Tok::RBrace; break;
    case '[': t.kind = Tok::LBracket; break;
    case ']': t.kind = Tok::RBracket; break;
    case ';': t.kind = Tok::Semi; break;
    case ',': t.kind = Tok::Comma; break;
    case '.': t.kind = Tok::Dot; break;
    case '=': t.kind = Tok::Assign; break;
    case '<': t.kind = Tok::Less; break;
    case '>': t.kind = Tok::Greater; break;
    case '!': t.kind = Tok::Bang; break;
    case ':':
        if (peek() == '=') {
            advance();
            t.kind = Tok::Bind; // ":=" binds a reference
            t.text = ":=";
        } else {
            t.kind = Tok::Colon; // enum Name : u32 { ... }
        }
        break;
    case '+':
    case '-':
    case '*':
    case '/': {
        static const Tok plain[] = {Tok::Plus, Tok::Minus, Tok::Star, Tok::Slash};
        static const Tok compound[] = {Tok::PlusAssign, Tok::MinusAssign, Tok::StarAssign, Tok::SlashAssign};
        int i = c == '+' ? 0 : c == '-' ? 1 : c == '*' ? 2 : 3;
        if (peek() == '=') { // += -= *= /=
            advance();
            t.kind = compound[i];
            t.text += "=";
        } else {
            t.kind = plain[i];
        }
        break;
    }
    case '%': t.kind = Tok::Percent; break;
    case '|': t.kind = Tok::Pipe; break;
    case '&': t.kind = Tok::Amp; break;
    case '^': t.kind = Tok::Caret; break;
    case '~': t.kind = Tok::Tilde; break;
    default:
        diag_.error(t.loc, std::string("unexpected character '") + c + "'");
        t.kind = Tok::Error;
        break;
    }
    return t;
}

Token Lexer::lexNumber() {
    Token t;
    t.loc = loc_;
    size_t start = pos_;

    // Hex integer: 0x1F
    if (peek() == '0' && (peek(1) == 'x' || peek(1) == 'X')) {
        advance();
        advance();
        while (std::isxdigit(static_cast<unsigned char>(peek())) || peek() == '_') advance();
        t.text = src_.substr(start, pos_ - start);
        std::string digits;
        for (char ch : t.text.substr(2))
            if (ch != '_') digits += ch;
        t.kind = Tok::IntLit;
        if (digits.empty()) {
            diag_.error(t.loc, "hex literal has no digits");
            return t;
        }
        errno = 0;
        t.intValue = std::strtoull(digits.c_str(), nullptr, 16);
        if (errno == ERANGE) diag_.error(t.loc, "integer literal '" + t.text + "' is too large");
        return t;
    }

    bool isFloat = false;
    while (std::isdigit(static_cast<unsigned char>(peek())) || peek() == '_') advance();
    if (peek() == '.' && std::isdigit(static_cast<unsigned char>(peek(1)))) {
        isFloat = true;
        advance();
        while (std::isdigit(static_cast<unsigned char>(peek())) || peek() == '_') advance();
    } else if (peek() == '.' && !std::isalpha(static_cast<unsigned char>(peek(1))) && peek(1) != '_' && peek(1) != '.') {
        // "10." is accepted as a float; "s.x" style member access and "1..10" ranges are left for the parser.
        isFloat = true;
        advance();
    }
    if (peek() == 'e' || peek() == 'E') {
        char sign = peek(1);
        if (std::isdigit(static_cast<unsigned char>(sign)) ||
            ((sign == '+' || sign == '-') && std::isdigit(static_cast<unsigned char>(peek(2))))) {
            isFloat = true;
            advance();
            if (peek() == '+' || peek() == '-') advance();
            while (std::isdigit(static_cast<unsigned char>(peek()))) advance();
        }
    }

    t.text = src_.substr(start, pos_ - start);
    std::string clean;
    for (char ch : t.text)
        if (ch != '_') clean += ch;

    if (isFloat) {
        t.kind = Tok::FloatLit;
        t.floatValue = std::strtod(clean.c_str(), nullptr);
    } else {
        t.kind = Tok::IntLit;
        errno = 0;
        t.intValue = std::strtoull(clean.c_str(), nullptr, 10);
        if (errno == ERANGE) diag_.error(t.loc, "integer literal '" + t.text + "' is too large");
    }
    if (std::isalpha(static_cast<unsigned char>(peek())) || peek() == '_') {
        diag_.error(loc_, "invalid suffix on numeric literal '" + t.text + "'");
        while (std::isalnum(static_cast<unsigned char>(peek())) || peek() == '_') advance();
    }
    return t;
}

// "text" with escapes \n \t \r \0 \\ \" \' and \xHH. With ' as the quote, one character: 'x' is the integer literal 120.
Token Lexer::lexString(char quote) {
    Token t;
    t.loc = loc_;
    t.kind = Tok::StringLit;
    size_t start = pos_;
    advance(); // opening quote
    for (;;) {
        char c = peek();
        if (c == '\0' || c == '\n') {
            diag_.error(t.loc, quote == '"' ? "unterminated string literal" : "unterminated character literal");
            t.text = src_.substr(start, pos_ - start);
            if (quote == '\'') t.kind = Tok::IntLit;
            return t;
        }
        advance();
        if (c == quote) break;
        if (c != '\\') {
            t.strValue += c;
            continue;
        }
        SourceLoc escLoc = loc_;
        char e = peek();
        if (e == '\0' || e == '\n') continue; // reported as unterminated next time round
        advance();
        switch (e) {
        case 'n': t.strValue += '\n'; break;
        case 't': t.strValue += '\t'; break;
        case 'r': t.strValue += '\r'; break;
        case '0': t.strValue += '\0'; break;
        case '\\': t.strValue += '\\'; break;
        case '"': t.strValue += '"'; break;
        case '\'': t.strValue += '\''; break;
        case 'x': {
            int v = 0, digits = 0;
            while (digits < 2 && std::isxdigit(static_cast<unsigned char>(peek()))) {
                char h = advance();
                v = v * 16 + (std::isdigit(static_cast<unsigned char>(h)) ? h - '0' : (std::tolower(h) - 'a' + 10));
                ++digits;
            }
            if (!digits) diag_.error(escLoc, "\\x needs one or two hex digits");
            t.strValue += static_cast<char>(v);
            break;
        }
        default: diag_.error(escLoc, std::string("unknown escape '\\") + e + (quote == '"' ? "' in string literal" : "' in character literal"));
                 t.strValue += e;
        }
    }
    t.text = src_.substr(start, pos_ - start);
    if (quote == '\'') {
        if (t.strValue.size() != 1 || (static_cast<unsigned char>(t.strValue[0]) >= 0x80 && t.text[1] != '\\'))
            diag_.error(t.loc, "a character literal holds one ASCII character or escape, as in 'x' or '\\n'; use a string for " + t.text);
        t.kind = Tok::IntLit;
        t.intValue = t.strValue.empty() ? 0 : static_cast<unsigned char>(t.strValue[0]);
    }
    return t;
}

Token Lexer::lexIdentOrKeyword() {
    static const std::unordered_map<std::string, Tok> keywords = {
        {"i8", Tok::KwNumeric},    {"u8", Tok::KwNumeric},    {"i16", Tok::KwNumeric},   {"u16", Tok::KwNumeric},
        {"i32", Tok::KwNumeric},   {"u32", Tok::KwNumeric},   {"i64", Tok::KwNumeric},   {"u64", Tok::KwNumeric},
        {"f32", Tok::KwNumeric},   {"f64", Tok::KwNumeric},
        {"void", Tok::KwVoid},     {"struct", Tok::KwStruct}, {"return", Tok::KwReturn},
        {"extern", Tok::KwExtern}, {"this", Tok::KwThis},     {"function", Tok::KwFunction}, {"string", Tok::KwString},
        {"if", Tok::KwIf},         {"elif", Tok::KwElif},     {"else", Tok::KwElse},     {"true", Tok::KwTrue},
        {"false", Tok::KwFalse},   {"bool", Tok::KwBool},     {"array", Tok::KwArray}, {"cast", Tok::KwCast},
        {"iterate", Tok::KwIterate}, {"countup", Tok::KwCountUp}, {"countdown", Tok::KwCountDown}, {"while", Tok::KwWhile}, {"enum", Tok::KwEnum}, {"typedef", Tok::KwTypedef}, {"nullptr", Tok::KwNullptr}, {"new", Tok::KwNew}, {"delete", Tok::KwDelete}, {"atomic", Tok::KwAtomic}, {"volatile", Tok::KwVolatile},
        {"hashtable", Tok::KwHashtable}, {"pointer", Tok::KwPointer}, {"union", Tok::KwUnion},
        {"switch", Tok::KwSwitch}, {"case", Tok::KwCase}, {"default", Tok::KwDefault}, {"break", Tok::KwBreak}, {"continue", Tok::KwContinue},
    };
    Token t;
    t.loc = loc_;
    size_t start = pos_;
    while (std::isalnum(static_cast<unsigned char>(peek())) || peek() == '_') advance();
    t.text = src_.substr(start, pos_ - start);
    auto it = keywords.find(t.text);
    t.kind = it != keywords.end() ? it->second : Tok::Ident;
    return t;
}

} // namespace viz
