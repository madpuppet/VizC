#pragma once
#include "Diagnostics.h"
#include "Token.h"
#include "Types.h"
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace viz {

struct FuncDecl;
struct StructDecl;

// A type as written in source. Built-in types are resolved by the parser,
// struct names are resolved by Sema (so structs can be used before they are declared).
struct TypeRef {
    std::string name;
    SourceLoc loc;
    const Type* type = nullptr;
    bool isRef = false; // written "Type &name": a reference to an existing object
};

struct VarSymbol {
    enum class Storage { Global, Local, Param };
    std::string name;
    const Type* type = nullptr;
    Storage storage = Storage::Local;
    bool isRef = false; // a reference: its storage holds the address of the object it refers to
    std::string irName; // "@name" for globals, "%name" / "%name.N" for locals
};

// ---------------------------------------------------------------- expressions

enum class ExprKind { IntLit, FloatLit, VarRef, This, Member, Unary, Binary, Call, MethodCall, Cast };

struct Expr {
    ExprKind kind;
    SourceLoc loc;
    const Type* type = nullptr; // set by Sema
    Expr(ExprKind k, SourceLoc l) : kind(k), loc(l) {}
    virtual ~Expr() = default;
};
using ExprPtr = std::unique_ptr<Expr>;

struct IntLitExpr : Expr {
    int64_t value;
    IntLitExpr(SourceLoc l, int64_t v) : Expr(ExprKind::IntLit, l), value(v) {}
};

struct FloatLitExpr : Expr {
    double value;
    FloatLitExpr(SourceLoc l, double v) : Expr(ExprKind::FloatLit, l), value(v) {}
};

struct VarRefExpr : Expr {
    std::string name;
    VarSymbol* sym = nullptr;
    VarRefExpr(SourceLoc l, std::string n) : Expr(ExprKind::VarRef, l), name(std::move(n)) {}
};

// `this`, written explicitly or implied by a bare field/method name inside a method.
struct ThisExpr : Expr {
    explicit ThisExpr(SourceLoc l) : Expr(ExprKind::This, l) {}
};

struct MemberExpr : Expr {
    ExprPtr object;
    std::string member;
    unsigned fieldIndex = 0; // set by Sema
    MemberExpr(SourceLoc l, ExprPtr o, std::string m)
        : Expr(ExprKind::Member, l), object(std::move(o)), member(std::move(m)) {}
};

struct UnaryExpr : Expr {
    Tok op;
    ExprPtr operand;
    UnaryExpr(SourceLoc l, Tok o, ExprPtr e) : Expr(ExprKind::Unary, l), op(o), operand(std::move(e)) {}
};

struct BinaryExpr : Expr {
    Tok op;
    ExprPtr lhs, rhs;
    BinaryExpr(SourceLoc l, Tok o, ExprPtr a, ExprPtr b)
        : Expr(ExprKind::Binary, l), op(o), lhs(std::move(a)), rhs(std::move(b)) {}
};

struct CallExpr : Expr {
    std::string callee;
    std::vector<ExprPtr> args;
    FuncDecl* fn = nullptr;
    CallExpr(SourceLoc l, std::string c) : Expr(ExprKind::Call, l), callee(std::move(c)) {}
};

struct MethodCallExpr : Expr {
    ExprPtr object;
    std::string method; // "" calls the struct's nameless method: obj(args)
    std::vector<ExprPtr> args;
    FuncDecl* fn = nullptr;
    MethodCallExpr(SourceLoc l, ExprPtr o, std::string m)
        : Expr(ExprKind::MethodCall, l), object(std::move(o)), method(std::move(m)) {}
};

struct CastExpr : Expr {
    TypeRef target;
    ExprPtr operand;
    bool isImplicit;
    CastExpr(SourceLoc l, TypeRef t, ExprPtr e, bool implicit)
        : Expr(ExprKind::Cast, l), target(std::move(t)), operand(std::move(e)), isImplicit(implicit) {}
};

// ----------------------------------------------------------------- statements

enum class StmtKind { VarDecl, Assign, Return, Expr, Block };

struct Stmt {
    StmtKind kind;
    SourceLoc loc;
    Stmt(StmtKind k, SourceLoc l) : kind(k), loc(l) {}
    virtual ~Stmt() = default;
};
using StmtPtr = std::unique_ptr<Stmt>;

struct VarDeclStmt : Stmt {
    TypeRef type;
    std::string name;
    ExprPtr init; // may be null: zero-initialised
    bool initIsBind = false; // written with ':=' (how references are initialised)
    VarSymbol sym;
    VarDeclStmt(SourceLoc l) : Stmt(StmtKind::VarDecl, l) {}
};

// "target = value;" copies a value. "ref := object;" (isBind) points a reference at an object.
struct AssignStmt : Stmt {
    ExprPtr target;
    ExprPtr value;
    bool isBind = false;
    AssignStmt(SourceLoc l, ExprPtr t, ExprPtr v)
        : Stmt(StmtKind::Assign, l), target(std::move(t)), value(std::move(v)) {}
};

struct ReturnStmt : Stmt {
    ExprPtr value; // may be null
    ReturnStmt(SourceLoc l, ExprPtr v) : Stmt(StmtKind::Return, l), value(std::move(v)) {}
};

struct ExprStmt : Stmt {
    ExprPtr expr;
    ExprStmt(SourceLoc l, ExprPtr e) : Stmt(StmtKind::Expr, l), expr(std::move(e)) {}
};

struct BlockStmt : Stmt {
    std::vector<StmtPtr> stmts;
    explicit BlockStmt(SourceLoc l) : Stmt(StmtKind::Block, l) {}
};

// --------------------------------------------------------------- declarations

struct Param {
    TypeRef type;
    std::string name;
    SourceLoc loc;
    VarSymbol sym;
};

struct FuncDecl {
    TypeRef ret;
    std::string name;
    SourceLoc loc;
    std::vector<Param> params;
    std::unique_ptr<BlockStmt> body; // null for extern declarations
    bool isExtern = false;
    bool isRuntime = false;          // declared automatically: a vizrt function
    StructDecl* owner = nullptr;     // set for methods
    std::string irName;              // "@name", "@Struct_method", or "@Struct_call" for a nameless method
};

struct FieldDecl {
    TypeRef type;
    std::string name;
    SourceLoc loc;
    ExprPtr init; // optional constant default value
};

struct StructDecl {
    std::string name;
    SourceLoc loc;
    std::vector<FieldDecl> fields;
    std::vector<std::unique_ptr<FuncDecl>> methods;
    Type type;

    int findField(const std::string& n) const {
        for (size_t i = 0; i < fields.size(); ++i)
            if (fields[i].name == n) return static_cast<int>(i);
        return -1;
    }
    FuncDecl* findMethod(const std::string& n) const {
        for (auto& m : methods)
            if (m->name == n) return m.get();
        return nullptr;
    }
};

struct GlobalVarDecl {
    TypeRef type;
    std::string name;
    SourceLoc loc;
    ExprPtr init;
    bool initIsBind = false; // written with ':='
    VarSymbol sym;
};

struct Module {
    std::vector<std::unique_ptr<StructDecl>> structs;
    std::vector<std::unique_ptr<GlobalVarDecl>> globals;
    std::vector<std::unique_ptr<FuncDecl>> funcs;
};

} // namespace viz
