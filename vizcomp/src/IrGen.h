#pragma once
#include "Ast.h"
#include <sstream>
#include <string>

namespace viz {

// Emits textual LLVM IR (.ll). Writing text keeps vizcomp free of any LLVM
// library dependency; clang/llc turn the .ll into object code.
//
// C interop: globals and functions use their plain names, and a method
// `S.m(args)` becomes the C function `S_m(S* this, args)`.
class IrGen {
public:
    IrGen(Diagnostics& diag) : diag_(diag) {}
    // A module that defines main also gets the exe's entry point, mainCRTStartup,
    // which calls main and passes its result to ExitProcess (VIZC never uses the C runtime).
    std::string generate(const Module& m, const std::string& sourceName, const std::string& triple);

private:
    void emitStructType(const StructDecl& s);
    void emitGlobal(const GlobalVarDecl& g);
    void emitFunction(const FuncDecl& fn);
    void emitDeclaration(const FuncDecl& fn);
    void emitEntryPoint();
    std::string signature(const FuncDecl& fn, bool withNames);

    void emitStmt(const Stmt& s);
    std::string emitExpr(const Expr& e);   // returns an operand: constant or %temp
    std::string emitAddr(const Expr& e);   // returns a ptr operand for an lvalue
    std::string emitCast(const std::string& v, const Type* from, const Type* to);
    std::string emitCall(const FuncDecl& fn, const std::string* thisPtr, const std::vector<ExprPtr>& args);
    std::string tmp();
    std::string alignSuffix(const Type* t) const;

    Diagnostics& diag_;
    std::ostringstream out_;
    std::ostringstream allocas_; // hoisted into the entry block
    std::ostringstream body_;
    int tmpCounter_ = 0;
    bool terminated_ = false;
};

std::string llvmDouble(double d);

} // namespace viz
