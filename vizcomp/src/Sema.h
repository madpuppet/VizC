#pragma once
#include "Ast.h"
#include <unordered_map>
#include <vector>

namespace viz {

bool isRefCall(const Expr& e);  // a call of a function that returns a reference (T& f())
bool isRefField(const Expr& e); // node.next: a struct's reference field
bool isVolatile(const Expr& e); // storage declared volatile: each read and write of it must happen, in order

// Resolves names and types and checks the rules. There are no implicit conversions: only literals adapt.
// All top-level names (structs, globals, functions, methods) are collected first,
// so declaration order never matters: there are no headers or forward declarations.
class Sema {
public:
    explicit Sema(Diagnostics& diag) : diag_(diag) {}
    // --profile: the program serves the live inspector, which reads its globals and new objects through reflection.
    void setProfile(bool on) { profile_ = on; }
    void run(Module& m);

private:
    void collect(Module& m);
    // allowStructValue: a by-value struct or union (parameters), though not other aggregates.
    bool resolveType(TypeRef& t, const char* context, bool allowVoid, bool allowStruct, bool allowStructValue = false);
    void checkByValueParams(FuncDecl& fn);
    void checkStructCycles(Module& m);
    void checkEnum(EnumDecl& e);
    bool typeMember(ExprPtr& e);
    bool enumFunction(MethodCallExpr& c);
    bool checkFormat(ExprPtr& e);
    bool checkDebugBuiltin(CallExpr& c);
    void checkSyncMethod(ExprPtr& e); // a method of atomic<T>, atomic_flag, mutex, semaphore or thread
    void addThreadTypes(Module& m);   // thread_context, thread_function and thread_context.current()
    StructDecl* threadContext_ = nullptr;
    bool profile_ = false;
    void makeReflectionTypes(Module& m);
    void assignReflectIds(Module& m);
    bool isReflectionPart(const Expr& e) const;
    void seeType(const Type* t);
    void declareFunction(FuncDecl& fn);
    void checkFunction(FuncDecl& fn, std::vector<Capture>* captures = nullptr);
    void checkLambda(LambdaExpr& l, const Type* fnType);
    bool checkInitList(ExprPtr& e, const Type* to, const std::string& target);
    void requireConst(const Expr& x);
    bool checkSortCompare(ExprPtr& e, const Type* elem);
    bool storeLambda(ExprPtr& e, const Type* to, const std::string& target);
    bool capturable(const std::string& name) const;
    void checkGlobal(GlobalVarDecl& g);

    void checkBlock(BlockStmt& b, bool newScope);
    void checkStmt(Stmt& s);
    void checkSwitch(SwitchStmt& sw);
    void checkExpr(ExprPtr& e); // checks e, then sets its value category
    void checkExprKind(ExprPtr& e);
    ValueCat category(const Expr& e) const;
    bool coerce(ExprPtr& e, const Type* to, const std::string& context);
    bool bindReference(ExprPtr& e, const Type* to, const std::string& context, bool toVolatile = false);
    bool volatileCopy(const Expr& e, const std::string& context); // reports copying a whole volatile struct or array
    void checkOutlives(const Expr& e, const std::string& context);
    bool bindPointer(ExprPtr& e, const std::string& context, bool raw = false, const Type* target = nullptr);
    // Shape s := circle; (and a Shape argument, element or return value): a struct whose declaration lists the
    // interface becomes an interface value referring to it. Also nullptr (empty) and another Shape (a copy).
    bool bindInterface(ExprPtr& e, const Type* iface, const std::string& context);
    void checkInterfaces(Module& m); // each struct's ': Shape, Named' list against the interfaces' methods
    bool requireValue(Expr& e, const char* what);
    bool isLValue(const Expr& e) const { return e.cat != ValueCat::Value; } // can be referred to (maybe read-only)
    void stringCall(ExprPtr& e, const std::string& name, SourceLoc loc, std::vector<ExprPtr> args);
    void checkStringCall(ExprPtr& e);
    void checkArgs(std::vector<ExprPtr>& args, FuncDecl& fn, SourceLoc loc);

    VarSymbol* lookupVar(const std::string& name);
    std::string uniqueLocalName(const std::string& name);

    Diagnostics& diag_;
    std::unordered_map<std::string, StructDecl*> structs_;
    std::unordered_map<std::string, StructDecl*> interfaces_; // interface Name { ... };
    std::unordered_map<std::string, FuncTypeDecl*> funcTypes_;
    std::unordered_map<std::string, EnumDecl*> enums_;
    std::unordered_map<std::string, TypedefDecl*> typedefs_;
    const Type* reflectType_ = nullptr;   // reflect_type
    const Type* reflectMember_ = nullptr; // reflect_member
    // The compiler's other read-only data: reflect_types(), globals and heat_map (see ReflectExpr).
    bool builtinData(ExprPtr& e, const std::string& name, bool isCall);
    const Type* makeGlobalsStruct();
    const Type* compoundTarget_ = nullptr; // while checking x op= v: x's type
    const Type* fileErrorType_ = nullptr; // file_error_code, which fprint gives
    bool bindingForRuntime_ = false;      // checking the arguments of a runtime function (e.g. file_open)
    std::vector<const Type*> seenTypes_;  // arrays and other types met while checking, for reflection ids
    std::unordered_map<std::string, VarSymbol*> globals_;
    std::unordered_map<std::string, FuncDecl*> funcs_;
    std::unordered_map<std::string, std::vector<FuncDecl*>> operators_; // by name ("operator+"), told apart by parameters
    void declareOperator(FuncDecl& fn);
    bool callOperator(ExprPtr& e, const std::string& op, std::vector<ExprPtr*> operands);
    std::unordered_map<std::string, SourceLoc> irNames_; // every top-level IR symbol

    std::vector<std::unordered_map<std::string, VarSymbol*>> scopes_;
    std::unordered_map<std::string, int> localNameCounts_;
    FuncDecl* curFn_ = nullptr;
    bool afterReturn_ = false; // control can't reach here (after return or break)
    const char* stopWord_ = "return"; // what made it so, for the unreachable-code warning
    bool warnedUnreachable_ = false;
    // The open switches and loops that break; can leave, innermost last; broken: a break left this one.
    struct BreakTarget { bool broken = false; bool isLoop = false; };
    std::vector<BreakTarget> breakTargets_;

    // While a lambda body is checked, the enclosing functions' state waits here.
    struct FnState {
        std::vector<std::unordered_map<std::string, VarSymbol*>> scopes;
        std::unordered_map<std::string, int> localNameCounts;
        FuncDecl* fn;
        bool afterReturn, warnedUnreachable;
        std::vector<BreakTarget> breakTargets;
    };
    std::vector<FnState> outer_;
    Module* module_ = nullptr;
    int lambdaCount_ = 0;
};

// Container methods (arrays and hashtables): argument count, or -1; and the list, for messages.
int containerMethodArgs(const Type* t, const std::string& name);
std::string containerMethodList(const Type* t);

// "add" or "Vec2.dot"; used in messages.
std::string displayName(const FuncDecl& fn);

// Constant folding used for global initialisers and default field values.
struct ConstValue {
    bool isFloat = false;
    int64_t i = 0;
    double f = 0.0;
};
// Pass diag = nullptr to test silently whether an expression is constant.
bool evalConstant(const Expr& e, ConstValue& out, Diagnostics* diag);

} // namespace viz
