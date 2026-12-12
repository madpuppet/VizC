#pragma once
#include "Ast.h"
#include <vector>

namespace viz {

class Parser {
public:
    Parser(std::vector<Token> toks, Diagnostics& diag) : toks_(std::move(toks)), diag_(diag) {}
    Module parseModule();

private:
    struct ParseError {};

    const Token& peek(size_t ahead = 0) const;
    const Token& advance();
    bool check(Tok k) const { return peek().kind == k; }
    bool match(Tok k);
    const Token& expect(Tok k, const char* context);
    [[noreturn]] void fail(SourceLoc loc, const std::string& msg);
    void syncTopLevel(size_t start);

    bool atTypeStart() const;
    TypeRef parseType();
    void parseTopLevel(Module& m);
    std::unique_ptr<StructDecl> parseStruct();
    std::unique_ptr<StructDecl> parseInterface();
    std::unique_ptr<EnumDecl> parseEnum();
    std::string operatorName();
    std::unique_ptr<FuncDecl> parseFunctionRest(TypeRef ret, std::string name, SourceLoc loc, bool isExtern);
    std::vector<Param> parseParams(bool namesOptional = false);
    std::unique_ptr<FuncTypeDecl> parseFuncType();
    ExprPtr parseLambda();

    std::unique_ptr<BlockStmt> parseBlock();
    StmtPtr parseStmt();
    std::unique_ptr<VarDeclStmt> parseVarDecl();

    ExprPtr parseExpr();
    ExprPtr parseLogicalOr();
    ExprPtr parseLogicalAnd();
    ExprPtr parseEquality();
    ExprPtr parseRelational();
    StmtPtr parseIf();
    StmtPtr parseIterate();
    StmtPtr parseLoop();
    StmtPtr parseWhile();
    StmtPtr parseSwitch();
    ExprPtr parseOr();
    ExprPtr parseXor();
    ExprPtr parseAnd();
    ExprPtr parseShift();
    ExprPtr parseAdditive();
    // << or >> (two touching < or >) at the current token, but not <<= or >>=: Shl, Shr or Eof.
    Tok shiftAt(int at = 0);
    ExprPtr parseMultiplicative();
    ExprPtr parseUnary();
    ExprPtr parsePostfix();
    ExprPtr parsePrimary();
    std::vector<ExprPtr> parseArgs();

    std::vector<Token> toks_;
    Diagnostics& diag_;
    size_t pos_ = 0;
};

} // namespace viz
