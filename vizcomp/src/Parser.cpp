#include "Parser.h"
#include <cctype>
#include <limits>
#include <set>

namespace viz {

static bool isBuiltinTypeTok(Tok k) {
    return k == Tok::KwNumeric || k == Tok::KwVoid || k == Tok::KwString || k == Tok::KwBool || k == Tok::KwArray ||
           k == Tok::KwHashtable || k == Tok::KwPointer || k == Tok::KwAtomic || k == Tok::KwVolatile;
}

const Token& Parser::peek(size_t ahead) const {
    size_t i = pos_ + ahead;
    return i < toks_.size() ? toks_[i] : toks_.back(); // last token is always Eof
}

const Token& Parser::advance() {
    const Token& t = toks_[pos_];
    if (pos_ + 1 < toks_.size()) ++pos_;
    return t;
}

bool Parser::match(Tok k) {
    if (!check(k)) return false;
    advance();
    return true;
}

void Parser::fail(SourceLoc loc, const std::string& msg) {
    diag_.error(loc, msg);
    throw ParseError{};
}

const Token& Parser::expect(Tok k, const char* context) {
    if (!check(k)) {
        const Token& t = peek();
        std::string got = t.kind == Tok::Eof ? "end of file" : "'" + t.text + "'";
        fail(t.loc, std::string("expected ") + tokName(k) + " " + context + ", found " + got);
    }
    return advance();
}

// After an error, skip to the end of the top-level declaration that started at token `start`,
// so one mistake inside a function body doesn't cascade into more errors.
void Parser::syncTopLevel(size_t start) {
    int depth = 0;
    for (size_t i = start; i < pos_; ++i) {
        if (toks_[i].kind == Tok::LBrace) ++depth;
        else if (toks_[i].kind == Tok::RBrace) --depth;
    }
    while (!check(Tok::Eof)) {
        Tok k = advance().kind;
        if (k == Tok::LBrace) ++depth;
        else if (k == Tok::RBrace && --depth <= 0) {
            match(Tok::Semi);
            return;
        } else if (k == Tok::Semi && depth <= 0) {
            return;
        }
    }
}

Module Parser::parseModule() {
    Module m;
    // thread_context and thread_function are made by the compiler, only for programs that use threads.
    for (const Token& t : toks_)
        if (t.kind == Tok::Ident && (t.text == "thread" || t.text == "thread_context" || t.text == "thread_function"))
            m.usesThreads = true;
    while (!check(Tok::Eof)) {
        size_t before = pos_;
        try {
            parseTopLevel(m);
        } catch (ParseError&) {
            syncTopLevel(before);
        }
    }
    return m;
}

bool Parser::atTypeStart() const {
    return isBuiltinTypeTok(peek().kind) || peek().kind == Tok::Ident;
}

TypeRef Parser::parseType() {
    if (check(Tok::KwVolatile)) { // volatile T: Sema allows it on variables, fields and parameters
        SourceLoc loc = advance().loc;
        TypeRef v = parseType();
        v.isVolatile = true;
        v.loc = loc;
        return v;
    }
    TypeRef t;
    const Token& tok = peek();
    t.loc = tok.loc;
    t.name = tok.text;
    switch (tok.kind) {
    case Tok::KwNumeric: t.type = Type::numeric(tok.text); break;
    case Tok::KwString: t.type = Type::string(); break;
    case Tok::KwBool: t.type = Type::boolean(); break;
    case Tok::KwPointer: t.type = Type::pointer(); break;
    case Tok::KwVoid: t.type = Type::voidTy(); break;
    case Tok::Ident: break; // struct name, resolved by Sema
    case Tok::KwArray: {    // array<T,N> or array<T>; the element type is resolved by Sema
        advance();
        expect(Tok::Less, "after 'array', as in array<i32,4> or array<i32>");
        t.elem = std::make_shared<TypeRef>(parseType());
        if (t.elem->isRef) fail(t.elem->loc, "arrays can't hold references");
        t.name = "array<" + t.elem->name;
        if (match(Tok::Comma)) {
            if (check(Tok::Ident) && peek(1).kind == Tok::Dot && peek(2).kind == Tok::Ident) {
                t.countEnum = advance().text; // array<T, MyEnum.count>; Sema sets the size
                advance();
                t.countMember = advance().text;
                t.name += "," + t.countEnum + "." + t.countMember;
                t.arrayCount = 1;             // static, for now
            } else {
                const Token& n = peek();
                if (n.kind != Tok::IntLit || n.intValue == 0 || n.intValue > 0x7FFFFFFF)
                    fail(n.loc, "a static array's size must be a positive integer literal or MyEnum.count, as in array<i32,4>");
                advance();
                t.arrayCount = n.intValue;
                t.name += "," + n.text;
            }
        }
        t.name += ">";
        expect(Tok::Greater, "to close array<...>");
        t.isRef = match(Tok::Amp);
        return t;
    }
    case Tok::KwAtomic: { // atomic<T>; T is resolved by Sema
        advance();
        expect(Tok::Less, "after 'atomic', as in atomic<i32>");
        t.elem = std::make_shared<TypeRef>(parseType());
        t.isAtomic = true;
        t.name = "atomic<" + t.elem->name + ">";
        expect(Tok::Greater, "to close atomic<...>");
        t.isRef = match(Tok::Amp);
        return t;
    }
    case Tok::KwHashtable: { // hashtable<T> or hashtable<T&>; the item type is resolved by Sema
        advance();
        expect(Tok::Less, "after 'hashtable', as in hashtable<Item> or hashtable<Item&>");
        t.elem = std::make_shared<TypeRef>(parseType());
        t.isHashTable = true;
        t.name = "hashtable<" + t.elem->name + (t.elem->isRef ? "&>" : ">");
        expect(Tok::Greater, "to close hashtable<...>");
        t.isRef = match(Tok::Amp);
        return t;
    }
    default: fail(tok.loc, "expected a type, found '" + tok.text + "'");
    }
    advance();
    t.isRef = match(Tok::Amp); // "Counter &ref" or "i32& ref"
    return t;
}

void Parser::parseTopLevel(Module& m) {
    if (match(Tok::Semi)) return; // stray ';' is harmless

    // import "file.vc"; ('import' is only a keyword here, before a string)
    if (check(Tok::Ident) && peek().text == "import" && peek(1).kind == Tok::StringLit) {
        SourceLoc loc = advance().loc;
        Module::Import imp;
        imp.path = advance().strValue;
        imp.loc = loc;
        expect(Tok::Semi, "after import \"file.vc\"");
        m.imports.push_back(std::move(imp));
        return;
    }

    if (check(Tok::KwStruct) || check(Tok::KwUnion)) {
        m.structs.push_back(parseStruct());
        return;
    }
    // interface Name { method signatures };  ('interface' is only a keyword here, before a name and '{')
    if (check(Tok::Ident) && peek().text == "interface" && peek(1).kind == Tok::Ident && peek(2).kind == Tok::LBrace) {
        m.interfaces.push_back(parseInterface());
        return;
    }
    if (check(Tok::KwFunction)) {
        m.funcTypes.push_back(parseFuncType());
        return;
    }
    if (check(Tok::KwEnum)) {
        m.enums.push_back(parseEnum());
        return;
    }
    if (match(Tok::KwTypedef)) { // typedef Name : Base;
        auto td = std::make_unique<TypedefDecl>();
        const Token& name = expect(Tok::Ident, "for the typedef's name");
        td->name = name.text;
        td->loc = name.loc;
        expect(Tok::Colon, "after the typedef's name, as in typedef SDL_Window : rawptr;");
        td->base = parseType();
        if (td->base.isVolatile) fail(td->base.loc, "a typedef can't be volatile; put volatile on the variables and fields");
        expect(Tok::Semi, "after the typedef");
        m.typedefs.push_back(std::move(td));
        return;
    }

    bool isExtern = match(Tok::KwExtern);
    if (!atTypeStart()) fail(peek().loc, "expected a declaration, found '" + peek().text + "'");
    TypeRef type = parseType();
    SourceLoc opLoc = peek().loc;
    if (std::string op = operatorName(); !op.empty()) { // vec3 operator+(vec3 &a, vec3 &b) { ... };
        if (isExtern) fail(opLoc, "an operator can't be extern; write one that calls the C function");
        m.funcs.push_back(parseFunctionRest(std::move(type), op, opLoc, false));
        m.funcs.back()->isOperator = true;
        return;
    }
    const Token& name = expect(Tok::Ident, "after type in declaration");

    if (check(Tok::LParen)) {
        m.funcs.push_back(parseFunctionRest(std::move(type), name.text, name.loc, isExtern));
        return;
    }
    if (isExtern) fail(name.loc, "only functions can be declared 'extern' for now");

    auto g = std::make_unique<GlobalVarDecl>();
    g->type = std::move(type);
    g->name = name.text;
    g->loc = name.loc;
    if (check(Tok::Assign) || check(Tok::Bind)) {
        g->initIsBind = advance().kind == Tok::Bind;
        g->init = parseExpr();
    }
    expect(Tok::Semi, "after global variable declaration");
    m.globals.push_back(std::move(g));
}

// At "operator+" and the like (an identifier, then the operator's tokens): reads it and returns its name, or returns ""
// and reads nothing. 'operator' is only a keyword here.
std::string Parser::operatorName() {
    if (!check(Tok::Ident) || peek().text != "operator" || peek(1).kind == Tok::LParen) return "";
    std::string op;
    size_t n = 1;
    while (peek(n).kind != Tok::LParen && n < 4) op += peek(n++).text;
    static const std::set<std::string> known = {"+", "-", "*", "/", "%", "&", "|", "^", "~", "<<", ">>",
                                                "==", "!=", "<", ">", "<=", ">=", "[]"};
    if (peek(n).kind != Tok::LParen) return "";
    if (!known.count(op)) {
        bool compound = op.size() > 1 && op.back() == '=' && known.count(op.substr(0, op.size() - 1));
        fail(peek(1).loc, "operator" + op + " can't be declared" +
                              (compound ? ": a " + op + " b uses operator" + op.substr(0, op.size() - 1)
                                        : "; the operators are + - * / % & | ^ ~ << >> == != < > <= >= and []"));
    }
    while (n--) advance();
    return "operator" + op;
}

// struct Name { fields and methods };  or  union Name { fields and methods };
std::unique_ptr<StructDecl> Parser::parseStruct() {
    auto s = std::make_unique<StructDecl>();
    s->isUnion = advance().kind == Tok::KwUnion;
    const Token& name = expect(Tok::Ident, s->isUnion ? "after 'union' (unions must be named)"
                                                      : "after 'struct' (structs must be named)");
    s->name = name.text;
    s->loc = name.loc;
    if (match(Tok::Colon)) { // struct Circle : Shape, Named { ... };  the interfaces it implements
        do {
            const Token& iface = expect(Tok::Ident, "for an interface name after ':'");
            TypeRef t;
            t.name = iface.text;
            t.loc = iface.loc;
            s->implements.push_back(std::move(t));
        } while (match(Tok::Comma));
    }
    expect(Tok::LBrace, s->isUnion ? "to open union body" : "to open struct body");
    while (!check(Tok::RBrace) && !check(Tok::Eof)) {
        if (match(Tok::Semi)) continue;
        TypeRef type = parseType();
        if (check(Tok::LParen))
            fail(peek().loc, "struct methods must have a name, e.g. 'i32 total(...)' (nameless methods are not supported)");
        SourceLoc opLoc = peek().loc;
        if (std::string op = operatorName(); !op.empty())
            fail(opLoc, op + " is declared outside the struct, with every operand as a parameter, as in " + s->name +
                            " operator+(" + s->name + " &a, " + s->name + " &b) { ... };");
        const Token& member = expect(Tok::Ident, "for struct member name");
        if (check(Tok::LParen)) {
            auto fn = parseFunctionRest(std::move(type), member.text, member.loc, false);
            fn->owner = s.get();
            s->methods.push_back(std::move(fn));
        } else {
            FieldDecl f;
            f.type = std::move(type);
            f.name = member.text;
            f.loc = member.loc;
            if (match(Tok::Assign)) f.init = parseExpr(); // default value, e.g. i32 count = 5;
            s->fields.push_back(std::move(f));
            expect(Tok::Semi, "after struct field");
        }
    }
    expect(Tok::RBrace, "to close struct body");
    expect(Tok::Semi, "after struct declaration");
    return s;
}

// interface Name { RET method(params); ... };  method signatures only: no fields and no bodies.
std::unique_ptr<StructDecl> Parser::parseInterface() {
    advance(); // 'interface'
    auto s = std::make_unique<StructDecl>();
    s->isInterface = true;
    const Token& name = expect(Tok::Ident, "after 'interface'");
    s->name = name.text;
    s->loc = name.loc;
    expect(Tok::LBrace, "to open interface body");
    while (!check(Tok::RBrace) && !check(Tok::Eof)) {
        if (match(Tok::Semi)) continue;
        auto fn = std::make_unique<FuncDecl>();
        fn->ret = parseType();
        const Token& member = expect(Tok::Ident, "for an interface method name, as in 'f32 area();'");
        if (!check(Tok::LParen))
            fail(peek().loc, "an interface holds method signatures only, as in 'f32 area();'; it has no fields");
        fn->name = member.text;
        fn->loc = member.loc;
        fn->params = parseParams();
        if (check(Tok::LBrace))
            fail(peek().loc, "interface method '" + fn->name + "' can't have a body; the structs that implement the "
                             "interface give it one");
        expect(Tok::Semi, "after interface method signature");
        fn->owner = s.get();
        s->methods.push_back(std::move(fn));
    }
    expect(Tok::RBrace, "to close interface body");
    expect(Tok::Semi, "after interface declaration");
    return s;
}

// function RET Name(T1 [name], T2& [name], ...);
std::unique_ptr<FuncTypeDecl> Parser::parseFuncType() {
    expect(Tok::KwFunction, "");
    auto f = std::make_unique<FuncTypeDecl>();
    f->sig.ret = parseType();
    const Token& name = expect(Tok::Ident, "for the function type's name, e.g. 'function i32 Callback(i32);'");
    f->name = name.text;
    f->loc = name.loc;
    f->sig.name = name.text;
    f->sig.loc = name.loc;
    f->sig.params = parseParams(true);
    expect(Tok::Semi, "after function type declaration");
    return f;
}

// [a, b] RET (params) { body }   -- the return type is optional
ExprPtr Parser::parseLambda() {
    const Token& open = expect(Tok::LBracket, "to open lambda captures");
    auto l = std::make_unique<LambdaExpr>(open.loc);
    if (!check(Tok::RBracket)) {
        do {
            const Token& n = expect(Tok::Ident, "for a captured variable");
            Capture c;
            c.name = n.text;
            c.loc = n.loc;
            l->captures.push_back(std::move(c));
        } while (match(Tok::Comma));
    }
    expect(Tok::RBracket, "to close lambda captures");
    l->fn = std::make_unique<FuncDecl>();
    l->fn->name = "lambda";
    l->fn->loc = open.loc;
    l->fn->isLambda = true;
    if (!check(Tok::LParen)) {
        l->fn->ret = parseType();
        l->hasRet = true;
    }
    l->fn->params = parseParams();
    l->fn->body = parseBlock();
    return l;
}

std::vector<Param> Parser::parseParams(bool namesOptional) {
    std::vector<Param> params;
    expect(Tok::LParen, "to open parameter list");
    if (check(Tok::KwVoid) && peek(1).kind == Tok::RParen) advance(); // f(void)
    if (!check(Tok::RParen)) {
        do {
            Param p;
            p.type = parseType();
            p.loc = p.type.loc;
            if (!namesOptional || check(Tok::Ident)) {
                const Token& n = expect(Tok::Ident, "for parameter name");
                p.name = n.text;
                p.loc = n.loc;
            }
            params.push_back(std::move(p));
        } while (match(Tok::Comma));
    }
    expect(Tok::RParen, "to close parameter list");
    return params;
}

std::unique_ptr<FuncDecl> Parser::parseFunctionRest(TypeRef ret, std::string name, SourceLoc loc, bool isExtern) {
    auto fn = std::make_unique<FuncDecl>();
    fn->ret = std::move(ret);
    fn->name = std::move(name);
    fn->loc = loc;
    fn->isExtern = isExtern;
    fn->params = parseParams();
    if (isExtern) {
        expect(Tok::Semi, "after extern function declaration");
        return fn;
    }
    if (check(Tok::Semi))
        fail(peek().loc, "function '" + fn->name +
                             "' has no body; VIZC has no forward declarations (use 'extern' for external functions)");
    fn->body = parseBlock();
    expect(Tok::Semi, "after function body"); // every declaration ends with ';', including functions and methods
    return fn;
}

// enum Name { a, b = 5, c = b };   (a trailing ',' is allowed)
std::unique_ptr<EnumDecl> Parser::parseEnum() {
    expect(Tok::KwEnum, "");
    const Token& name = expect(Tok::Ident, "for enum name");
    auto e = std::make_unique<EnumDecl>();
    e->name = name.text;
    e->loc = name.loc;
    if (match(Tok::Colon)) { // enum Name : u32 { ... }
        const Token& ut = peek();
        if (ut.kind != Tok::KwNumeric) fail(ut.loc, "expected an integer type after ':' in an enum, as in enum Flags : u32 { ... }");
        advance();
        e->underlying = ut.text;
        e->underlyingLoc = ut.loc;
    }
    expect(Tok::LBrace, "to open the enum's entries");
    while (!check(Tok::RBrace) && !check(Tok::Eof)) {
        const Token& en = expect(Tok::Ident, "for an enum entry name");
        EnumEntry entry;
        entry.name = en.text;
        entry.loc = en.loc;
        if (match(Tok::Assign)) entry.init = parseExpr();
        e->entries.push_back(std::move(entry));
        if (!match(Tok::Comma)) break;
    }
    expect(Tok::RBrace, "to close the enum (entries are separated by ',')");
    expect(Tok::Semi, "after enum declaration (it ends with '};')");
    return e;
}

std::unique_ptr<BlockStmt> Parser::parseBlock() {
    const Token& open = expect(Tok::LBrace, "to open block");
    auto block = std::make_unique<BlockStmt>(open.loc);
    while (!check(Tok::RBrace) && !check(Tok::Eof)) block->stmts.push_back(parseStmt());
    expect(Tok::RBrace, "to close block");
    return block;
}

std::unique_ptr<VarDeclStmt> Parser::parseVarDecl() {
    TypeRef type = parseType();
    const Token& name = expect(Tok::Ident, "for variable name");
    auto d = std::make_unique<VarDeclStmt>(name.loc);
    d->type = std::move(type);
    d->name = name.text;
    if (check(Tok::Assign) || check(Tok::Bind)) {
        d->initIsBind = advance().kind == Tok::Bind;
        d->init = parseExpr();
    } else if (check(Tok::LBracket)) {
        fail(peek().loc, "missing '=' before the lambda: write " + d->type.name + " " + d->name + " = [...] (...) { ... };");
    }
    expect(Tok::Semi, "after variable declaration");
    return d;
}

StmtPtr Parser::parseStmt() {
    const Token& t = peek();
    // A declaration starts with a type: "i32 x", "Counter c", or a reference "Counter &r = c".
    bool structRef = t.kind == Tok::Ident && peek(1).kind == Tok::Amp && peek(2).kind == Tok::Ident &&
                     (peek(3).kind == Tok::Assign || peek(3).kind == Tok::Bind || peek(3).kind == Tok::Semi);
    if (isBuiltinTypeTok(t.kind) || (t.kind == Tok::Ident && peek(1).kind == Tok::Ident) || structRef)
        return parseVarDecl();
    if (t.kind == Tok::LBrace) return parseBlock();
    if (t.kind == Tok::KwIf) return parseIf();
    if (t.kind == Tok::KwIterate) return parseIterate();
    if (t.kind == Tok::KwCountUp || t.kind == Tok::KwCountDown) return parseLoop();
    if (t.kind == Tok::KwWhile) return parseWhile();
    if (t.kind == Tok::KwSwitch) return parseSwitch();
    if (t.kind == Tok::KwCase || t.kind == Tok::KwDefault)
        fail(t.loc, "'" + t.text + "' outside a switch");
    if (t.kind == Tok::KwBreak) {
        SourceLoc loc = advance().loc;
        expect(Tok::Semi, "after break");
        return std::make_unique<BreakStmt>(loc);
    }
    if (t.kind == Tok::KwContinue) {
        SourceLoc loc = advance().loc;
        expect(Tok::Semi, "after continue");
        return std::make_unique<BreakStmt>(loc, true);
    }
    if (t.kind == Tok::KwElif || t.kind == Tok::KwElse)
        fail(t.loc, "'" + t.text + "' without an 'if' (did a ';' end the if statement early?)");
    if (t.kind == Tok::Semi) {
        advance();
        return std::make_unique<BlockStmt>(t.loc); // empty statement
    }
    if (t.kind == Tok::Ident && t.text == "lock" && peek(1).kind == Tok::LParen) {
        // lock (m) { ... }; when the ')' matching the '(' is followed by '{' (otherwise lock(...) is a call).
        size_t depth = 0, i = 1;
        for (;; ++i) {
            Tok k = peek(i).kind;
            if (k == Tok::Eof) break;
            if (k == Tok::LParen) ++depth;
            else if (k == Tok::RParen && --depth == 0) break;
        }
        if (peek(i + 1).kind == Tok::LBrace) {
            auto s = std::make_unique<LockStmt>(advance().loc);
            expect(Tok::LParen, "after 'lock'");
            s->mutex = parseExpr();
            expect(Tok::RParen, "to close lock (...)");
            s->body = parseBlock();
            expect(Tok::Semi, "after lock statement (it ends with '};')");
            return s;
        }
    }
    if (t.kind == Tok::KwDelete) { // delete r;
        SourceLoc loc = advance().loc;
        ExprPtr target = parseExpr();
        expect(Tok::Semi, "after delete statement");
        return std::make_unique<DeleteStmt>(loc, std::move(target));
    }
    if (t.kind == Tok::KwReturn) {
        SourceLoc loc = advance().loc;
        ExprPtr value;
        if (!check(Tok::Semi)) value = parseExpr();
        expect(Tok::Semi, "after return statement");
        return std::make_unique<ReturnStmt>(loc, std::move(value));
    }

    ExprPtr e = parseExpr();
    // <<= and >>= are a < or > touching a <= or >=.
    Tok shiftAssign = Tok::Eof;
    if ((check(Tok::Less) && peek(1).kind == Tok::LessEq) || (check(Tok::Greater) && peek(1).kind == Tok::GreaterEq))
        if (peek(1).loc.line == peek().loc.line && peek(1).loc.col == peek().loc.col + 1)
            shiftAssign = check(Tok::Less) ? Tok::Shl : Tok::Shr;
    // "x += v" works like "x = x + v", but x is only worked out once (see CompoundTargetExpr).
    if (check(Tok::PlusAssign) || check(Tok::MinusAssign) || check(Tok::StarAssign) || check(Tok::SlashAssign) ||
        check(Tok::PipeAssign) || check(Tok::AmpAssign) || check(Tok::CaretAssign) || shiftAssign != Tok::Eof) {
        const Token& op = advance();
        static const std::pair<Tok, Tok> ops[] = {{Tok::PlusAssign, Tok::Plus}, {Tok::MinusAssign, Tok::Minus},
                                                  {Tok::StarAssign, Tok::Star}, {Tok::SlashAssign, Tok::Slash},
                                                  {Tok::PipeAssign, Tok::Pipe}, {Tok::AmpAssign, Tok::Amp},
                                                  {Tok::CaretAssign, Tok::Caret}};
        Tok binOp = shiftAssign != Tok::Eof ? shiftAssign : Tok::Plus;
        for (auto& [compound, plain] : ops)
            if (op.kind == compound) binOp = plain;
        SourceLoc loc = op.loc;
        std::string spelling = op.text;
        if (shiftAssign != Tok::Eof) {
            advance(); // the <= or >=
            spelling = shiftAssign == Tok::Shl ? "<<=" : ">>=";
        }
        ExprPtr rhs = parseExpr();
        expect(Tok::Semi, "after assignment");
        auto value = std::make_unique<BinaryExpr>(loc, binOp, std::make_unique<CompoundTargetExpr>(e->loc), std::move(rhs));
        auto a = std::make_unique<AssignStmt>(loc, std::move(e), std::move(value));
        a->compound = spelling;
        return a;
    }
    if (check(Tok::Assign) || check(Tok::Bind)) {
        const Token& op = advance();
        bool isBind = op.kind == Tok::Bind;
        SourceLoc loc = op.loc;
        ExprPtr value = parseExpr();
        expect(Tok::Semi, "after assignment");
        auto a = std::make_unique<AssignStmt>(loc, std::move(e), std::move(value));
        a->isBind = isBind;
        return a;
    }
    expect(Tok::Semi, "after expression");
    SourceLoc loc = e->loc;
    return std::make_unique<ExprStmt>(loc, std::move(e));
}


// if (cond) { ... } elif (cond) { ... } else { ... };
StmtPtr Parser::parseIf() {
    const Token& kw = expect(Tok::KwIf, "");
    auto s = std::make_unique<IfStmt>(kw.loc);
    do {
        IfStmt::Branch b;
        expect(Tok::LParen, "after 'if'/'elif', as in if (x > 0)");
        b.cond = parseExpr();
        expect(Tok::RParen, "to close the condition");
        b.body = parseBlock();
        s->branches.push_back(std::move(b));
    } while (match(Tok::KwElif));
    if (match(Tok::KwElse)) s->elseBody = parseBlock();
    expect(Tok::Semi, "after if statement (it ends with '};')");
    return s;
}

// iterate<index, item> arr { ... };  or  iterate<index, item&> arr { ... };  or  iterate arr fn;
StmtPtr Parser::parseIterate() {
    const Token& kw = expect(Tok::KwIterate, "");
    auto s = std::make_unique<IterateStmt>(kw.loc);
    if (!check(Tok::Less)) { // iterate arr fn;
        s->array = parseExpr();
        if (check(Tok::Semi) || check(Tok::LBrace))
            fail(peek().loc, "expected a function value after the array (iterate myArray visit;), or write "
                             "iterate<index, item> myArray { ... };");
        s->callback = parseExpr();
        s->body = std::make_unique<BlockStmt>(s->callback->loc);
        expect(Tok::Semi, "after iterate statement, as in iterate myArray visit;");
        return s;
    }
    expect(Tok::Less, "after 'iterate', as in iterate<index, item> myArray { ... };");
    const Token& idx = expect(Tok::Ident, "for the index name (iterate<index, item>)");
    s->indexName = idx.text;
    s->indexLoc = idx.loc;
    expect(Tok::Comma, "between the index and item names (iterate<index, item>)");
    const Token& item = expect(Tok::Ident, "for the item name (iterate<index, item>)");
    s->itemName = item.text;
    s->itemLoc = item.loc;
    s->itemIsRef = match(Tok::Amp);
    expect(Tok::Greater, "to close iterate<index, item>");
    s->array = parseExpr();
    s->body = parseBlock();
    expect(Tok::Semi, "after iterate statement (it ends with '};')");
    return s;
}

// countup<index> first..last { ... };  countdown<index> first..last step n { ... };  (step is optional)
// countup<T index> gives the index's type: countup<u8 i> 0..7 { ... };
StmtPtr Parser::parseLoop() {
    const Token& kw = advance();
    auto s = std::make_unique<LoopStmt>(kw.loc);
    s->down = kw.kind == Tok::KwCountDown;
    std::string word = s->down ? "countdown" : "countup";
    std::string example = s->down ? "countdown<index> 10..1" : "countup<index> 1..10";
    expect(Tok::Less, ("after '" + word + "', as in " + example + " { ... };").c_str());
    if (atTypeStart() && !(check(Tok::Ident) && peek(1).kind == Tok::Greater)) {
        s->hasIndexType = true;
        s->indexType = parseType();
    }
    const Token& idx = expect(Tok::Ident, ("for the index name (" + word + "<index> or " + word + "<i32 index>)").c_str());
    s->indexName = idx.text;
    s->indexLoc = idx.loc;
    expect(Tok::Greater, ("to close " + word + "<index>").c_str());
    s->first = parseExpr();
    expect(Tok::DotDot, ("between the first and last values, as in " + example).c_str());
    s->last = parseExpr();
    if (check(Tok::Ident) && peek().text == "step") {
        advance();
        s->step = parseExpr();
    }
    if (!check(Tok::LBrace)) fail(peek().loc, "expected 'step' or '{' after the " + word + " range, found '" + peek().text + "'");
    s->body = parseBlock();
    expect(Tok::Semi, ("after " + word + " statement (it ends with '};')").c_str());
    return s;
}

// while (cond) { ... };
StmtPtr Parser::parseWhile() {
    const Token& kw = expect(Tok::KwWhile, "");
    auto s = std::make_unique<WhileStmt>(kw.loc);
    expect(Tok::LParen, "after 'while', as in while (x > 0)");
    s->cond = parseExpr();
    expect(Tok::RParen, "to close the condition");
    s->body = parseBlock();
    expect(Tok::Semi, "after while statement (it ends with '};')");
    return s;
}

// switch (value) { case a: ... case b, c: ... default: ... };
// Labels with nothing between them share the body that follows: case a: case b: ...
StmtPtr Parser::parseSwitch() {
    const Token& kw = expect(Tok::KwSwitch, "");
    auto s = std::make_unique<SwitchStmt>(kw.loc);
    expect(Tok::LParen, "after 'switch', as in switch (x)");
    s->value = parseExpr();
    expect(Tok::RParen, "to close switch (...)");
    expect(Tok::LBrace, "to open the switch's cases");
    SwitchStmt::Case pending; // labels waiting for a body
    bool havePending = false;
    while (!check(Tok::RBrace) && !check(Tok::Eof)) {
        if (check(Tok::KwCase) || check(Tok::KwDefault)) {
            const Token& label = advance();
            if (!havePending) {
                pending = SwitchStmt::Case();
                pending.loc = label.loc;
                havePending = true;
            }
            if (label.kind == Tok::KwDefault) {
                pending.isDefault = true;
            } else {
                do pending.values.push_back(parseExpr());
                while (match(Tok::Comma));
            }
            expect(Tok::Colon, label.kind == Tok::KwDefault ? "after 'default'" : "after the case value, as in case 1:");
            if (check(Tok::KwCase) || check(Tok::KwDefault)) continue; // stacked labels share the next body
            pending.body = std::make_unique<BlockStmt>(peek().loc);
            while (!check(Tok::KwCase) && !check(Tok::KwDefault) && !check(Tok::RBrace) && !check(Tok::Eof))
                pending.body->stmts.push_back(parseStmt());
            s->cases.push_back(std::move(pending));
            havePending = false;
            continue;
        }
        fail(peek().loc, "expected 'case' or 'default' in the switch, found '" + peek().text + "'");
    }
    if (havePending) { // labels at the very end: they do nothing
        pending.body = std::make_unique<BlockStmt>(peek().loc);
        s->cases.push_back(std::move(pending));
    }
    expect(Tok::RBrace, "to close the switch");
    expect(Tok::Semi, "after switch statement (it ends with '};')");
    return s;
}

// Precedence, lowest first (matches C):
//   ||   &&   |   ^   &   == !=   < > <= >=   + -   * / %   unary (- !)   postfix
ExprPtr Parser::parseExpr() { return parseLogicalOr(); }

ExprPtr Parser::parseLogicalOr() {
    ExprPtr e = parseLogicalAnd();
    while (check(Tok::OrOr)) {
        const Token& op = advance();
        e = std::make_unique<BinaryExpr>(op.loc, op.kind, std::move(e), parseLogicalAnd());
    }
    return e;
}

ExprPtr Parser::parseLogicalAnd() {
    ExprPtr e = parseOr();
    while (check(Tok::AndAnd)) {
        const Token& op = advance();
        e = std::make_unique<BinaryExpr>(op.loc, op.kind, std::move(e), parseOr());
    }
    return e;
}

ExprPtr Parser::parseEquality() {
    ExprPtr e = parseRelational();
    while (check(Tok::EqEq) || check(Tok::NotEq)) {
        const Token& op = advance();
        e = std::make_unique<BinaryExpr>(op.loc, op.kind, std::move(e), parseRelational());
    }
    return e;
}

ExprPtr Parser::parseRelational() {
    ExprPtr e = parseShift();
    while (check(Tok::Less) || check(Tok::Greater) || check(Tok::LessEq) || check(Tok::GreaterEq)) {
        // A < or > touching another < <= or > >= starts <<= or >>=, which the statement handles.
        const Token& a = peek();
        const Token& b = peek(1);
        if ((a.kind == Tok::Less || a.kind == Tok::Greater) && b.loc.line == a.loc.line && b.loc.col == a.loc.col + 1 &&
            (b.kind == a.kind || b.kind == (a.kind == Tok::Less ? Tok::LessEq : Tok::GreaterEq)))
            break;
        const Token& op = advance();
        e = std::make_unique<BinaryExpr>(op.loc, op.kind, std::move(e), parseShift());
    }
    return e;
}

Tok Parser::shiftAt(int at) {
    const Token& a = peek(at);
    const Token& b = peek(at + 1);
    if ((a.kind != Tok::Less && a.kind != Tok::Greater) || b.kind != a.kind || b.loc.line != a.loc.line ||
        b.loc.col != a.loc.col + 1)
        return Tok::Eof;
    return a.kind == Tok::Less ? Tok::Shl : Tok::Shr;
}

// value << shift and value >> shift, between + - and the comparisons, as in C.
ExprPtr Parser::parseShift() {
    ExprPtr e = parseAdditive();
    for (Tok op = shiftAt(); op != Tok::Eof; op = shiftAt()) {
        SourceLoc loc = peek().loc;
        advance();
        advance();
        e = std::make_unique<BinaryExpr>(loc, op, std::move(e), parseAdditive());
    }
    return e;
}

ExprPtr Parser::parseOr() {
    ExprPtr e = parseXor();
    while (check(Tok::Pipe)) {
        const Token& op = advance();
        e = std::make_unique<BinaryExpr>(op.loc, op.kind, std::move(e), parseXor());
    }
    return e;
}

ExprPtr Parser::parseXor() {
    ExprPtr e = parseAnd();
    while (check(Tok::Caret)) {
        const Token& op = advance();
        e = std::make_unique<BinaryExpr>(op.loc, op.kind, std::move(e), parseAnd());
    }
    return e;
}

ExprPtr Parser::parseAnd() {
    ExprPtr e = parseEquality();
    while (check(Tok::Amp)) {
        const Token& op = advance();
        e = std::make_unique<BinaryExpr>(op.loc, op.kind, std::move(e), parseEquality());
    }
    return e;
}

ExprPtr Parser::parseAdditive() {
    ExprPtr e = parseMultiplicative();
    while (check(Tok::Plus) || check(Tok::Minus)) {
        const Token& op = advance();
        e = std::make_unique<BinaryExpr>(op.loc, op.kind, std::move(e), parseMultiplicative());
    }
    return e;
}

ExprPtr Parser::parseMultiplicative() {
    ExprPtr e = parseUnary();
    while (check(Tok::Star) || check(Tok::Slash) || check(Tok::Percent)) {
        const Token& op = advance();
        e = std::make_unique<BinaryExpr>(op.loc, op.kind, std::move(e), parseUnary());
    }
    return e;
}

ExprPtr Parser::parseUnary() {
    const Token& t = peek();
    if (t.kind == Tok::Tilde) { // ~x: every bit flipped
        advance();
        return std::make_unique<UnaryExpr>(t.loc, Tok::Tilde, parseUnary());
    }
    if (t.kind == Tok::Minus) {
        advance();
        // Fold "-literal" so that e.g. -2147483648 is a valid i32 literal.
        if (check(Tok::IntLit)) {
            const Token& lit = advance();
            if (lit.intValue > static_cast<uint64_t>(std::numeric_limits<int64_t>::max()) + 1)
                fail(lit.loc, "integer literal '" + lit.text + "' is too large");
            int64_t v = static_cast<int64_t>(0 - lit.intValue);
            return std::make_unique<IntLitExpr>(t.loc, v);
        }
        if (check(Tok::FloatLit)) {
            const Token& lit = advance();
            return std::make_unique<FloatLitExpr>(t.loc, -lit.floatValue);
        }
        return std::make_unique<UnaryExpr>(t.loc, Tok::Minus, parseUnary());
    }
    if (t.kind == Tok::Plus) {
        advance();
        return parseUnary();
    }
    if (t.kind == Tok::Bang) {
        advance();
        return std::make_unique<UnaryExpr>(t.loc, Tok::Bang, parseUnary());
    }
    // The old C-style cast, (u8)x, is gone: every conversion is written cast<u8>(x).
    if (t.kind == Tok::LParen && isBuiltinTypeTok(peek(1).kind) && peek(2).kind == Tok::RParen)
        fail(t.loc, "C-style casts are not supported; write cast<" + peek(1).text + ">(value)");
    return parsePostfix();
}

std::vector<ExprPtr> Parser::parseArgs() {
    std::vector<ExprPtr> args;
    expect(Tok::LParen, "to open argument list");
    if (!check(Tok::RParen)) {
        do {
            args.push_back(parseExpr());
        } while (match(Tok::Comma));
    }
    expect(Tok::RParen, "to close argument list");
    return args;
}

ExprPtr Parser::parsePostfix() {
    ExprPtr e = parsePrimary();
    while (check(Tok::Dot) || check(Tok::LParen) || check(Tok::LBracket)) {
        if (check(Tok::LBracket)) { // a[i]
            SourceLoc loc = advance().loc;
            ExprPtr index = parseExpr();
            expect(Tok::RBracket, "to close the index");
            e = std::make_unique<IndexExpr>(loc, std::move(e), std::move(index));
            continue;
        }
        if (check(Tok::LParen)) {
            // expr(args): calls a function value; Sema reports anything else that isn't callable
            SourceLoc loc = peek().loc;
            auto call = std::make_unique<MethodCallExpr>(loc, std::move(e), "");
            call->args = parseArgs();
            e = std::move(call);
            continue;
        }
        advance();
        // A member name can also be a keyword, as in ReflectionType.struct or ReflectionType.i32.
        const Token& member = (!check(Tok::Ident) && !peek().text.empty() &&
                               std::isalpha(static_cast<unsigned char>(peek().text[0])))
                                  ? advance()
                                  : expect(Tok::Ident, "after '.'");
        if (check(Tok::LParen)) {
            auto call = std::make_unique<MethodCallExpr>(member.loc, std::move(e), member.text);
            call->args = parseArgs();
            e = std::move(call);
        } else {
            e = std::make_unique<MemberExpr>(member.loc, std::move(e), member.text);
        }
    }
    return e;
}

ExprPtr Parser::parsePrimary() {
    const Token& t = peek();
    switch (t.kind) {
    case Tok::IntLit: {
        advance();
        auto lit = std::make_unique<IntLitExpr>(t.loc, static_cast<int64_t>(t.intValue));
        lit->isU64Bits = t.intValue > static_cast<uint64_t>(std::numeric_limits<int64_t>::max()); // only fits u64
        return lit;
    }
    case Tok::FloatLit:
        advance();
        return std::make_unique<FloatLitExpr>(t.loc, t.floatValue);
    case Tok::KwThis:
        advance();
        return std::make_unique<ThisExpr>(t.loc);
    case Tok::LBrace: { // { a, b, c }: an array initialiser
        advance();
        auto list = std::make_unique<InitListExpr>(t.loc);
        if (!check(Tok::RBrace)) {
            do {
                if (check(Tok::RBrace)) break; // allow a trailing comma
                list->items.push_back(parseExpr());
            } while (match(Tok::Comma));
        }
        expect(Tok::RBrace, "to close the { ... } list");
        return list;
    }
    case Tok::KwNullptr:
        advance();
        return std::make_unique<NullPtrExpr>(t.loc);
    case Tok::KwNew: { // new T, or new T { ... }; new(type) with a reflect_type&
        advance();
        if (check(Tok::LParen)) {
            advance();
            auto n = std::make_unique<NewExpr>(t.loc, TypeRef{}, nullptr);
            n->typeExpr = parseExpr();
            expect(Tok::RParen, "to close new(type)");
            return n;
        }
        TypeRef target = parseType();
        if (target.isVolatile) fail(target.loc, "new can't make a volatile object; put volatile on its fields or on the reference");
        ExprPtr init;
        if (check(Tok::LBrace)) init = parsePrimary();
        return std::make_unique<NewExpr>(t.loc, std::move(target), std::move(init));
    }
    case Tok::KwTrue:
    case Tok::KwFalse:
        advance();
        return std::make_unique<BoolLitExpr>(t.loc, t.kind == Tok::KwTrue);
    case Tok::StringLit:
        advance();
        return std::make_unique<StringLitExpr>(t.loc, t.strValue);
    case Tok::KwString: // string.format(fmt, args...)
        if (peek(1).kind == Tok::Dot && peek(2).kind == Tok::Ident && peek(2).text == "format" &&
            peek(3).kind == Tok::LParen) {
            advance();
            advance();
            advance();
            auto call = std::make_unique<CallExpr>(t.loc, "string.format");
            call->args = parseArgs();
            return call;
        }
        fail(t.loc, "expected an expression, found 'string' (did you mean string.format(...)?)");
    case Tok::LBracket:
        return parseLambda();
    case Tok::KwCast: { // cast<T>(value): the only way to convert a value to another type
        advance();
        expect(Tok::Less, "after 'cast', as in cast<u32>(value)");
        TypeRef target = parseType();
        if (target.isVolatile) fail(target.loc, "a cast gives a value, which can't be volatile");
        expect(Tok::Greater, "to close the type in cast<...>");
        expect(Tok::LParen, "after cast<...>, as in cast<u32>(value)");
        ExprPtr operand = parseExpr();
        expect(Tok::RParen, "to close cast<...>(value)");
        return std::make_unique<CastExpr>(t.loc, std::move(target), std::move(operand), false);
    }
    case Tok::Ident: {
        advance();
        if (check(Tok::LParen)) {
            auto call = std::make_unique<CallExpr>(t.loc, t.text);
            call->args = parseArgs();
            return call;
        }
        return std::make_unique<VarRefExpr>(t.loc, t.text);
    }
    case Tok::LParen: {
        advance();
        ExprPtr e = parseExpr();
        expect(Tok::RParen, "to close parenthesised expression");
        return e;
    }
    default: {
        std::string got = t.kind == Tok::Eof ? "end of file" : "'" + t.text + "'";
        fail(t.loc, "expected an expression, found " + got);
    }
    }
}

} // namespace viz

