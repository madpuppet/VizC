#include "Sema.h"
#include <cmath>
#include <functional>
#include <limits>

namespace viz {

static bool isLiteral(const Expr& e) { return e.kind == ExprKind::IntLit || e.kind == ExprKind::FloatLit; }

static const char* opSpelling(Tok op) {
    switch (op) {
    case Tok::Plus: return "+";
    case Tok::Minus: return "-";
    case Tok::Star: return "*";
    case Tok::Slash: return "/";
    case Tok::Percent: return "%";
    case Tok::Pipe: return "|";
    case Tok::Amp: return "&";
    case Tok::Caret: return "^";
    default: return "?";
    }
}

std::string displayName(const FuncDecl& fn) {
    if (!fn.owner) return fn.name;
    return fn.name.empty() ? fn.owner->name + "()" : fn.owner->name + "." + fn.name;
}

// ------------------------------------------------------------------ top level

void Sema::run(Module& m) {
    collect(m);
    checkStructCycles(m);
    for (auto& g : m.globals) checkGlobal(*g);
    for (auto& fn : m.funcs)
        if (!fn->isExtern) checkFunction(*fn);
    for (auto& s : m.structs)
        for (auto& meth : s->methods) checkFunction(*meth);
}

bool Sema::resolveType(TypeRef& t, const char* context, bool allowVoid, bool allowStruct) {
    if (!t.type) {
        auto it = structs_.find(t.name);
        if (it == structs_.end()) {
            diag_.error(t.loc, "unknown type '" + t.name + "'");
            return false;
        }
        t.type = &it->second->type;
    }
    if (t.isRef && t.type->isVoid()) {
        diag_.error(t.loc, "there are no references to void");
        return false;
    }
    if (t.type->isVoid() && !allowVoid) {
        diag_.error(t.loc, std::string("'void' is not allowed as ") + context);
        return false;
    }
    if (t.type->isStruct() && !allowStruct) {
        diag_.error(t.loc, "struct type '" + t.name + "' is not supported as " + context +
                               " yet (pass a struct to a method instead)");
        return false;
    }
    return true;
}

void Sema::collect(Module& m) {
    auto claimIrName = [&](const std::string& ir, SourceLoc loc, const std::string& what) {
        auto [it, inserted] = irNames_.emplace(ir, loc);
        if (!inserted) {
            diag_.error(loc, what + " clashes with an earlier declaration at line " +
                                 std::to_string(it->second.line));
            return false;
        }
        return true;
    };

    for (auto& s : m.structs) {
        if (!structs_.emplace(s->name, s.get()).second) {
            diag_.error(s->loc, "struct '" + s->name + "' is already declared");
            continue;
        }
        s->type.kind = TypeKind::Struct;
        s->type.name = s->name;
        s->type.llvmName = "%" + s->name;
        s->type.structDecl = s.get();
    }

    for (auto& s : m.structs) {
        for (size_t i = 0; i < s->fields.size(); ++i) {
            auto& f = s->fields[i];
            resolveType(f.type, "a field type", false, true);
            if (f.type.isRef) diag_.error(f.loc, "struct fields can't be references");
            for (size_t j = 0; j < i; ++j)
                if (s->fields[j].name == f.name) diag_.error(f.loc, "duplicate field '" + f.name + "'");
        }
        for (auto& meth : s->methods) {
            if (s->findField(meth->name) >= 0)
                diag_.error(meth->loc, "method '" + meth->name + "' has the same name as a field");
            if (s->findMethod(meth->name) != meth.get())
                diag_.error(meth->loc, "duplicate method '" + meth->name + "' (overloading is not supported)");
            meth->irName = "@" + s->name + "_" + (meth->name.empty() ? "call" : meth->name);
            claimIrName(meth->irName.substr(1), meth->loc,
                        "method '" + displayName(*meth) + "' (C name '" + meth->irName.substr(1) + "')");
            declareFunction(*meth);
        }
    }

    // Default field values must be constants, e.g. "i32 count = 5;".
    for (auto& s : m.structs) {
        for (auto& f : s->fields) {
            if (!f.init || !f.type.type) continue;
            if (f.type.type->isStruct()) {
                diag_.error(f.init->loc, "struct fields can't have a default value yet; set the inner struct's own field defaults");
                continue;
            }
            checkExpr(f.init);
            if (!coerce(f.init, f.type.type, "default value of '" + s->name + "." + f.name + "'")) continue;
            ConstValue cv;
            evalConstant(*f.init, cv, &diag_);
        }
    }

    for (auto& fn : m.funcs) {
        fn->irName = "@" + fn->name;
        if (structs_.count(fn->name)) diag_.error(fn->loc, "'" + fn->name + "' is already a struct name");
        if (claimIrName(fn->name, fn->loc, "function '" + fn->name + "'")) funcs_[fn->name] = fn.get();
        declareFunction(*fn);
    }

    // main is the program's entry point, called by the mainCRTStartup that IrGen emits.
    for (auto& fn : m.funcs) {
        if (fn->name != "main" || fn->isExtern) continue;
        if (!fn->params.empty() || (fn->ret.type && fn->ret.type != Type::i32()))
            diag_.error(fn->loc, "main must be declared as 'i32 main()'");
    }

    // The VIZC runtime (vizrt) functions are available without 'extern',
    // unless the program declares something with the same name.
    struct RuntimeFn {
        const char* name;
        const Type* ret;
        std::vector<std::pair<const Type*, const char*>> params;
    };
    const RuntimeFn runtimeFns[] = {
        {"printI32", Type::voidTy(), {{Type::i32(), "value"}}},
        {"printU8", Type::voidTy(), {{Type::u8(), "value"}}},
        {"printF64", Type::voidTy(), {{Type::f64(), "value"}}},
        {"printChar", Type::voidTy(), {{Type::i32(), "c"}}},
        {"printNewline", Type::voidTy(), {}},
        {"exitProcess", Type::voidTy(), {{Type::i32(), "code"}}},
    };
    for (const RuntimeFn& r : runtimeFns) {
        if (irNames_.count(r.name) || structs_.count(r.name)) continue;
        bool isGlobal = false;
        for (auto& g : m.globals) isGlobal |= g->name == r.name;
        if (isGlobal) continue;
        auto fn = std::make_unique<FuncDecl>();
        fn->name = r.name;
        fn->irName = std::string("@") + r.name;
        fn->ret = TypeRef{r.ret->name, {}, r.ret};
        for (auto& [t, n] : r.params) {
            Param p;
            p.type = TypeRef{t->name, {}, t};
            p.name = n;
            fn->params.push_back(std::move(p));
        }
        fn->isExtern = true;
        fn->isRuntime = true;
        funcs_[fn->name] = fn.get();
        m.funcs.push_back(std::move(fn));
    }

    for (auto& g : m.globals) {
        resolveType(g->type, "a variable type", false, true);
        g->sym.name = g->name;
        g->sym.type = g->type.type;
        g->sym.isRef = g->type.isRef;
        g->sym.storage = VarSymbol::Storage::Global;
        g->sym.irName = "@" + g->name;
        if (structs_.count(g->name)) diag_.error(g->loc, "'" + g->name + "' is already a struct name");
        if (claimIrName(g->name, g->loc, "global '" + g->name + "'")) globals_[g->name] = &g->sym;
    }
}

void Sema::declareFunction(FuncDecl& fn) {
    resolveType(fn.ret, "a return type", true, false);
    if (fn.ret.isRef) diag_.error(fn.ret.loc, "functions can't return references yet");
    for (size_t i = 0; i < fn.params.size(); ++i) {
        auto& p = fn.params[i];
        // Structs can't be passed by value yet, but can be passed by reference: "Counter &c".
        resolveType(p.type, "a parameter type", false, p.type.isRef);
        for (size_t j = 0; j < i; ++j)
            if (fn.params[j].name == p.name) diag_.error(p.loc, "duplicate parameter '" + p.name + "'");
    }
}

// A struct may not contain itself by value, directly or through other structs.
void Sema::checkStructCycles(Module& m) {
    enum class Mark { None, Visiting, Done };
    std::unordered_map<StructDecl*, Mark> marks;
    std::function<bool(StructDecl*)> visit = [&](StructDecl* s) -> bool {
        Mark& mk = marks[s];
        if (mk == Mark::Done) return true;
        if (mk == Mark::Visiting) return false;
        mk = Mark::Visiting;
        for (auto& f : s->fields) {
            if (f.type.type && f.type.type->isStruct() && !visit(f.type.type->structDecl)) {
                diag_.error(f.loc, "struct '" + s->name + "' contains itself through field '" + f.name + "'");
                marks[s] = Mark::Done;
                return true; // report once
            }
        }
        marks[s] = Mark::Done;
        return true;
    };
    for (auto& s : m.structs) visit(s.get());
}

void Sema::checkGlobal(GlobalVarDecl& g) {
    if (g.init && g.initIsBind && !g.type.isRef) {
        diag_.error(g.init->loc, "':=' binds references, and '" + g.name + "' is not a reference; use '='");
        return;
    }
    if (g.type.isRef) {
        // A global reference must refer to another global, whose address is fixed.
        if (!g.init) {
            diag_.error(g.loc, "reference '" + g.name + "' must be bound to an object with ':='");
            return;
        }
        if (!g.initIsBind) {
            diag_.error(g.init->loc, "bind reference '" + g.name + "' with ':=', not '='");
            return;
        }
        auto* v = g.init->kind == ExprKind::VarRef ? static_cast<VarRefExpr*>(g.init.get()) : nullptr;
        auto it = v ? globals_.find(v->name) : globals_.end();
        if (it == globals_.end()) {
            diag_.error(g.init->loc, "global reference '" + g.name + "' must refer to a global variable");
            return;
        }
        v->sym = it->second;
        v->type = it->second->type;
        if (g.type.type && v->type != g.type.type)
            diag_.error(g.init->loc, "reference of type " + g.type.type->name + "& can't refer to '" + v->name +
                                         "' of type " + v->type->name);
        return;
    }
    if (!g.init || !g.type.type) return;
    if (g.type.type->isStruct()) {
        diag_.error(g.init->loc, "struct globals can't have an initialiser yet; they start zeroed");
        return;
    }
    checkExpr(g.init);
    if (!coerce(g.init, g.type.type, "initialiser of '" + g.name + "'")) return;
    ConstValue cv;
    evalConstant(*g.init, cv, &diag_);
}

void Sema::checkFunction(FuncDecl& fn) {
    curFn_ = &fn;
    afterReturn_ = false;
    warnedUnreachable_ = false;
    localNameCounts_.clear();
    localNameCounts_["this"] = 1;
    scopes_.clear();
    scopes_.emplace_back();
    for (auto& p : fn.params) {
        p.sym.name = p.name;
        p.sym.type = p.type.type;
        p.sym.isRef = p.type.isRef;
        p.sym.storage = VarSymbol::Storage::Param;
        p.sym.irName = uniqueLocalName(p.name);
        scopes_.back()[p.name] = &p.sym;
    }
    checkBlock(*fn.body, false);
    if (fn.ret.type && !fn.ret.type->isVoid() && !afterReturn_)
        diag_.error(fn.loc, "function '" + fn.name + "' must end with a return statement");
    scopes_.clear();
    curFn_ = nullptr;
}

std::string Sema::uniqueLocalName(const std::string& name) {
    int n = localNameCounts_[name]++;
    return n == 0 ? "%" + name : "%" + name + "." + std::to_string(n);
}

VarSymbol* Sema::lookupVar(const std::string& name) {
    for (auto it = scopes_.rbegin(); it != scopes_.rend(); ++it) {
        auto f = it->find(name);
        if (f != it->end()) return f->second;
    }
    return nullptr;
}

// ----------------------------------------------------------------- statements

void Sema::checkBlock(BlockStmt& b, bool newScope) {
    if (newScope) scopes_.emplace_back();
    for (auto& s : b.stmts) checkStmt(*s);
    if (newScope) scopes_.pop_back();
}

void Sema::checkStmt(Stmt& s) {
    if (afterReturn_ && !warnedUnreachable_ && !(s.kind == StmtKind::Block && static_cast<BlockStmt&>(s).stmts.empty())) {
        diag_.warning(s.loc, "unreachable code after return");
        warnedUnreachable_ = true;
    }
    switch (s.kind) {
    case StmtKind::Block:
        checkBlock(static_cast<BlockStmt&>(s), true);
        break;
    case StmtKind::VarDecl: {
        auto& d = static_cast<VarDeclStmt&>(s);
        if (scopes_.back().count(d.name)) diag_.error(d.loc, "'" + d.name + "' is already declared in this scope");
        bool typeOk = resolveType(d.type, "a variable type", false, true);
        if (d.type.isRef) {
            // A reference is bound with ':=' and can be re-pointed later with ':='.
            // '=' always copies a value into the object it refers to.
            if (!d.init)
                diag_.error(d.loc, "reference '" + d.name + "' must be bound to an object with ':='");
            else if (!d.initIsBind)
                diag_.error(d.init->loc, "bind reference '" + d.name + "' with ':=', not '='");
            else {
                checkExpr(d.init);
                if (typeOk) bindReference(d.init, d.type.type, "reference '" + d.name + "'");
            }
        } else if (d.init && d.initIsBind) {
            diag_.error(d.init->loc, "':=' binds references, and '" + d.name + "' is not a reference; use '='");
        } else if (d.init) {
            checkExpr(d.init);
            if (typeOk) coerce(d.init, d.type.type, "initialiser of '" + d.name + "'");
        }
        d.sym.name = d.name;
        d.sym.isRef = d.type.isRef;
        d.sym.type = typeOk ? d.type.type : Type::i32();
        d.sym.storage = VarSymbol::Storage::Local;
        d.sym.irName = uniqueLocalName(d.name);
        scopes_.back()[d.name] = &d.sym; // declared after the initialiser, so "i32 x = x;" is an error
        break;
    }
    case StmtKind::Assign: {
        auto& a = static_cast<AssignStmt&>(s);
        checkExpr(a.target);
        checkExpr(a.value);
        if (!a.target->type) break;
        if (a.isBind) {
            // ref := object; re-points a reference variable.
            auto* v = a.target->kind == ExprKind::VarRef ? static_cast<VarRefExpr*>(a.target.get()) : nullptr;
            if (!v || !v->sym || !v->sym->isRef) {
                diag_.error(a.loc, "':=' re-points a reference, and the left side is not a reference variable; use '='");
                break;
            }
            bindReference(a.value, a.target->type, "reference '" + v->name + "'");
            break;
        }
        if (!isLValue(*a.target)) {
            diag_.error(a.loc, "left side of '=' is not assignable");
            break;
        }
        if (a.target->kind == ExprKind::This) {
            diag_.error(a.loc, "cannot assign to 'this'");
            break;
        }
        coerce(a.value, a.target->type, "assignment");
        break;
    }
    case StmtKind::Return: {
        auto& r = static_cast<ReturnStmt&>(s);
        const Type* rt = curFn_->ret.type;
        if (r.value) {
            checkExpr(r.value);
            if (rt && rt->isVoid())
                diag_.error(r.loc, "void function '" + curFn_->name + "' cannot return a value");
            else if (rt)
                coerce(r.value, rt, "return value");
        } else if (rt && !rt->isVoid()) {
            diag_.error(r.loc, "function '" + curFn_->name + "' must return a value of type " + rt->name);
        }
        afterReturn_ = true;
        break;
    }
    case StmtKind::Expr: {
        auto& e = static_cast<ExprStmt&>(s);
        checkExpr(e.expr);
        if (e.expr->kind != ExprKind::Call && e.expr->kind != ExprKind::MethodCall)
            diag_.warning(e.loc, "expression result is unused");
        break;
    }
    }
}

// ---------------------------------------------------------------- expressions

bool Sema::isLValue(const Expr& e) const {
    switch (e.kind) {
    case ExprKind::VarRef:
    case ExprKind::This: return true;
    case ExprKind::Member: return isLValue(*static_cast<const MemberExpr&>(e).object);
    default: return false;
    }
}

// Numeric operators and calls need a plain value, not a struct or void.
bool Sema::requireValue(Expr& e, const char* what) {
    if (!e.type) return false;
    if (e.type->isVoid()) {
        diag_.error(e.loc, std::string("a void call cannot be used as ") + what);
        return false;
    }
    if (e.type->isStruct()) {
        diag_.error(e.loc, "struct value of type '" + e.type->name + "' cannot be used as " + what);
        return false;
    }
    return true;
}

// Converts `e` to `to`, inserting an implicit cast when the conversion is lossless.
// Integer literals adapt to the target type if they fit; narrowing needs an explicit cast.
bool Sema::coerce(ExprPtr& e, const Type* to, const std::string& context) {
    if (!e->type || !to) return false;
    if (e->type == to) return true;

    if (e->type->isVoid()) {
        diag_.error(e->loc, "a void call has no value to use in " + context);
        return false;
    }
    if (e->type->isStruct() || to->isStruct()) {
        diag_.error(e->loc, "cannot convert " + e->type->name + " to " + to->name + " in " + context);
        return false;
    }

    if (e->kind == ExprKind::IntLit) {
        auto& lit = static_cast<IntLitExpr&>(*e);
        if (to->isFloat()) {
            auto f = std::make_unique<FloatLitExpr>(lit.loc, static_cast<double>(lit.value));
            f->type = to;
            e = std::move(f);
            return true;
        }
        int64_t lo = to->kind == TypeKind::U8 ? 0 : std::numeric_limits<int32_t>::min();
        int64_t hi = to->kind == TypeKind::U8 ? 255 : std::numeric_limits<int32_t>::max();
        if (lit.value < lo || lit.value > hi) {
            diag_.error(lit.loc, "integer literal " + std::to_string(lit.value) + " does not fit in " + to->name +
                                     " (range " + std::to_string(lo) + " to " + std::to_string(hi) + ")");
            return false;
        }
        lit.type = to;
        return true;
    }
    if (e->kind == ExprKind::FloatLit && to->isInteger()) {
        diag_.error(e->loc, "floating literal cannot be implicitly converted to " + to->name +
                                " in " + context + "; use an explicit cast like (" + to->name + ")");
        return false;
    }
    // A constant integer expression may narrow if its value fits, e.g. u8 m = 0xF0 | 0x0F;
    ConstValue cv;
    bool narrowConstant = e->type->isInteger() && to->isInteger() && evalConstant(*e, cv, nullptr) &&
                          cv.i >= (to->kind == TypeKind::U8 ? 0 : std::numeric_limits<int32_t>::min()) &&
                          cv.i <= (to->kind == TypeKind::U8 ? 255 : std::numeric_limits<int32_t>::max());
    if (narrowConstant || isWidening(e->type, to)) {
        SourceLoc loc = e->loc;
        TypeRef tr{to->name, loc, to};
        auto cast = std::make_unique<CastExpr>(loc, tr, std::move(e), true);
        cast->type = to;
        e = std::move(cast);
        return true;
    }
    diag_.error(e->loc, "cannot implicitly convert " + e->type->name + " to " + to->name + " in " + context +
                            " (possible loss of data); use an explicit cast like (" + to->name + ")");
    return false;
}

// A reference binds to an existing object of exactly its type: a variable, a field, 'this',
// or another reference (which binds to the same object). No conversions happen.
bool Sema::bindReference(ExprPtr& e, const Type* to, const std::string& context) {
    if (!e->type) return false;
    if (!isLValue(*e)) {
        diag_.error(e->loc, context + " must refer to a variable or field, not a temporary value");
        return false;
    }
    if (e->type != to) {
        diag_.error(e->loc, context + " has type " + to->name + "& and can't refer to a value of type " +
                                e->type->name);
        return false;
    }
    return true;
}

void Sema::checkArgs(std::vector<ExprPtr>& args, FuncDecl& fn, SourceLoc loc) {
    std::string display = displayName(fn);
    if (args.size() != fn.params.size()) {
        diag_.error(loc, "'" + display + "' expects " + std::to_string(fn.params.size()) + " argument(s), got " +
                             std::to_string(args.size()));
    }
    for (size_t i = 0; i < args.size(); ++i) {
        checkExpr(args[i]);
        if (i >= fn.params.size() || !fn.params[i].type.type) continue;
        std::string what = "argument " + std::to_string(i + 1) + " of '" + display + "'";
        if (fn.params[i].type.isRef) bindReference(args[i], fn.params[i].type.type, what);
        else coerce(args[i], fn.params[i].type.type, what);
    }
}

void Sema::checkExpr(ExprPtr& e) {
    switch (e->kind) {
    case ExprKind::IntLit: {
        auto& lit = static_cast<IntLitExpr&>(*e);
        if (lit.value < std::numeric_limits<int32_t>::min() || lit.value > std::numeric_limits<int32_t>::max()) {
            diag_.error(lit.loc, "integer literal " + std::to_string(lit.value) + " does not fit in i32");
        }
        lit.type = Type::i32();
        break;
    }
    case ExprKind::FloatLit:
        e->type = Type::f64();
        break;

    case ExprKind::VarRef: {
        auto& v = static_cast<VarRefExpr&>(*e);
        if (VarSymbol* sym = lookupVar(v.name)) {
            v.sym = sym;
            v.type = sym->type;
            break;
        }
        // Inside a method, a bare field name means this.field.
        if (curFn_ && curFn_->owner && curFn_->owner->findField(v.name) >= 0) {
            SourceLoc loc = v.loc;
            std::string name = v.name;
            e = std::make_unique<MemberExpr>(loc, std::make_unique<ThisExpr>(loc), name);
            checkExpr(e);
            break;
        }
        auto g = globals_.find(v.name);
        if (g != globals_.end()) {
            v.sym = g->second;
            v.type = g->second->type;
            break;
        }
        if (!curFn_) {
            diag_.error(v.loc, "initialisers outside functions must be constants; '" + v.name + "' is not allowed here");
            break;
        }
        diag_.error(v.loc, "unknown variable '" + v.name + "'");
        break;
    }

    case ExprKind::This:
        if (!curFn_ || !curFn_->owner) {
            diag_.error(e->loc, "'this' can only be used inside a struct method");
            break;
        }
        e->type = &curFn_->owner->type;
        break;

    case ExprKind::Member: {
        auto& m = static_cast<MemberExpr&>(*e);
        checkExpr(m.object);
        if (!m.object->type) break;
        if (!m.object->type->isStruct()) {
            diag_.error(m.loc, "'." + m.member + "' used on a value of type " + m.object->type->name +
                                   ", which is not a struct");
            break;
        }
        StructDecl* sd = m.object->type->structDecl;
        int idx = sd->findField(m.member);
        if (idx < 0) {
            if (sd->findMethod(m.member))
                diag_.error(m.loc, "'" + m.member + "' is a method of '" + sd->name + "'; call it with ()");
            else
                diag_.error(m.loc, "struct '" + sd->name + "' has no field '" + m.member + "'");
            break;
        }
        m.fieldIndex = static_cast<unsigned>(idx);
        m.type = sd->fields[idx].type.type;
        break;
    }

    case ExprKind::Unary: {
        auto& u = static_cast<UnaryExpr&>(*e);
        checkExpr(u.operand);
        if (!requireValue(*u.operand, "an operand of unary '-'")) break;
        u.type = u.operand->type;
        break;
    }

    case ExprKind::Binary: {
        auto& b = static_cast<BinaryExpr&>(*e);
        checkExpr(b.lhs);
        checkExpr(b.rhs);
        std::string what = std::string("an operand of '") + opSpelling(b.op) + "'";
        bool lok = requireValue(*b.lhs, what.c_str());
        bool rok = requireValue(*b.rhs, what.c_str());
        if (!lok || !rok) break;

        // A literal adapts to the other side's type (so "myByte + 1" stays u8);
        // otherwise both sides widen to the larger type (u8 < i32 < f64).
        const Type* common;
        if (isLiteral(*b.rhs) && !isLiteral(*b.lhs) &&
            !(b.lhs->type->isInteger() && b.rhs->kind == ExprKind::FloatLit))
            common = b.lhs->type;
        else if (isLiteral(*b.lhs) && !isLiteral(*b.rhs) &&
                 !(b.rhs->type->isInteger() && b.lhs->kind == ExprKind::FloatLit))
            common = b.rhs->type;
        else
            common = b.lhs->type->rank >= b.rhs->type->rank ? b.lhs->type : b.rhs->type;

        std::string ctx = std::string("operator '") + opSpelling(b.op) + "'";
        if (!coerce(b.lhs, common, ctx) || !coerce(b.rhs, common, ctx)) break;
        if ((b.op == Tok::Pipe || b.op == Tok::Amp || b.op == Tok::Caret) && !common->isInteger()) {
            diag_.error(b.loc, std::string("operator '") + opSpelling(b.op) + "' needs integer operands, not " +
                                   common->name);
            break;
        }
        b.type = common;
        break;
    }

    case ExprKind::Cast: {
        auto& c = static_cast<CastExpr&>(*e);
        checkExpr(c.operand);
        if (!requireValue(*c.operand, "the operand of a cast")) break;
        if (!c.target.type->isNumeric()) {
            diag_.error(c.loc, "cannot cast to " + c.target.name);
            break;
        }
        c.type = c.target.type;
        break;
    }

    case ExprKind::Call: {
        auto& c = static_cast<CallExpr&>(*e);
        // name(args) where name is a struct variable or field calls its nameless method.
        auto callNameless = [&](ExprPtr object) {
            auto mc = std::make_unique<MethodCallExpr>(c.loc, std::move(object), "");
            mc->args = std::move(c.args);
            e = std::move(mc);
            checkExpr(e);
        };
        StructDecl* owner = curFn_ ? curFn_->owner : nullptr;
        if (lookupVar(c.callee)) {
            auto ref = std::make_unique<VarRefExpr>(c.loc, c.callee);
            callNameless(std::move(ref));
            break;
        }
        if (owner && owner->findField(c.callee) >= 0) {
            callNameless(std::make_unique<MemberExpr>(c.loc, std::make_unique<ThisExpr>(c.loc), c.callee));
            break;
        }
        // Inside a method, a bare method name means this.method(...).
        if (owner && owner->findMethod(c.callee)) {
            auto mc = std::make_unique<MethodCallExpr>(c.loc, std::make_unique<ThisExpr>(c.loc), c.callee);
            mc->args = std::move(c.args);
            e = std::move(mc);
            checkExpr(e);
            break;
        }
        if (globals_.count(c.callee)) {
            callNameless(std::make_unique<VarRefExpr>(c.loc, c.callee));
            break;
        }
        auto it = funcs_.find(c.callee);
        if (it == funcs_.end()) {
            if (!curFn_)
                diag_.error(c.loc, "initialisers outside functions must be constants; calls are not allowed here");
            else
                diag_.error(c.loc, "unknown function '" + c.callee + "'");
            for (auto& a : c.args) checkExpr(a);
            break;
        }
        c.fn = it->second;
        checkArgs(c.args, *c.fn, c.loc);
        c.type = c.fn->ret.type ? c.fn->ret.type : Type::i32();
        break;
    }

    case ExprKind::MethodCall: {
        auto& c = static_cast<MethodCallExpr&>(*e);
        checkExpr(c.object);
        if (!c.object->type) {
            for (auto& a : c.args) checkExpr(a);
            break;
        }
        if (!c.object->type->isStruct()) {
            if (c.method.empty())
                diag_.error(c.loc, "a value of type " + c.object->type->name + " can't be called like a function");
            else
                diag_.error(c.loc, "'." + c.method + "()' called on a value of type " + c.object->type->name +
                                       ", which is not a struct");
            break;
        }
        if (!isLValue(*c.object)) {
            diag_.error(c.loc, "methods can only be called on variables or fields for now");
            break;
        }
        StructDecl* sd = c.object->type->structDecl;
        c.fn = sd->findMethod(c.method);
        if (!c.fn && !c.method.empty() && sd->findField(c.method) >= 0) {
            // obj.field(args): the field is a struct, so call its nameless method.
            SourceLoc loc = c.loc;
            c.object = std::make_unique<MemberExpr>(loc, std::move(c.object), c.method);
            c.method.clear();
            checkExpr(c.object);
            if (!c.object->type) break;
            if (!c.object->type->isStruct()) {
                diag_.error(loc, "'" + static_cast<MemberExpr&>(*c.object).member + "' is a field of type " +
                                     c.object->type->name + ", not something that can be called");
                break;
            }
            sd = c.object->type->structDecl;
            c.fn = sd->findMethod("");
        }
        if (!c.fn) {
            if (c.method.empty())
                diag_.error(c.loc, "struct '" + sd->name + "' has no nameless method, so it can't be called like a function");
            else
                diag_.error(c.loc, "struct '" + sd->name + "' has no method '" + c.method + "'");
            for (auto& a : c.args) checkExpr(a);
            break;
        }
        checkArgs(c.args, *c.fn, c.loc);
        c.type = c.fn->ret.type ? c.fn->ret.type : Type::i32();
        break;
    }
    }
}

// ----------------------------------------------------------- constant folding

static void wrapTo(ConstValue& v, const Type* t) {
    if (t->kind == TypeKind::U8) v.i = static_cast<uint8_t>(v.i);
    else if (t->kind == TypeKind::I32) v.i = static_cast<int32_t>(static_cast<uint32_t>(v.i));
}

bool evalConstant(const Expr& e, ConstValue& out, Diagnostics* diag) {
    switch (e.kind) {
    case ExprKind::IntLit:
        out = {false, static_cast<const IntLitExpr&>(e).value, 0.0};
        return true;
    case ExprKind::FloatLit:
        out = {true, 0, static_cast<const FloatLitExpr&>(e).value};
        return true;
    case ExprKind::Unary: {
        if (!evalConstant(*static_cast<const UnaryExpr&>(e).operand, out, diag)) return false;
        if (out.isFloat) out.f = -out.f;
        else {
            out.i = static_cast<int64_t>(0ull - static_cast<uint64_t>(out.i));
            wrapTo(out, e.type);
        }
        return true;
    }
    case ExprKind::Cast: {
        const auto& c = static_cast<const CastExpr&>(e);
        ConstValue v;
        if (!evalConstant(*c.operand, v, diag)) return false;
        const Type* t = c.type;
        if (t->isFloat()) {
            out = {true, 0, v.isFloat ? v.f : static_cast<double>(v.i)};
        } else if (v.isFloat) {
            double lo = t->kind == TypeKind::U8 ? 0.0 : -2147483648.0;
            double hi = t->kind == TypeKind::U8 ? 255.0 : 2147483647.0;
            if (std::isnan(v.f) || std::trunc(v.f) < lo || std::trunc(v.f) > hi) {
                if (diag) diag->error(e.loc, "constant " + std::to_string(v.f) + " is out of range for " + t->name);
                return false;
            }
            out = {false, static_cast<int64_t>(v.f), 0.0};
        } else {
            out = v;
            wrapTo(out, t);
        }
        return true;
    }
    case ExprKind::Binary: {
        const auto& b = static_cast<const BinaryExpr&>(e);
        ConstValue l, r;
        if (!evalConstant(*b.lhs, l, diag) || !evalConstant(*b.rhs, r, diag)) return false;
        if (l.isFloat) {
            out.isFloat = true;
            switch (b.op) {
            case Tok::Plus: out.f = l.f + r.f; break;
            case Tok::Minus: out.f = l.f - r.f; break;
            case Tok::Star: out.f = l.f * r.f; break;
            case Tok::Slash: out.f = l.f / r.f; break;
            case Tok::Percent: out.f = std::fmod(l.f, r.f); break;
            default: return false;
            }
            return true;
        }
        out.isFloat = false;
        bool isUnsigned = !e.type->isSigned;
        if ((b.op == Tok::Slash || b.op == Tok::Percent) && r.i == 0) {
            if (diag) diag->error(b.loc, "division by zero in constant expression");
            return false;
        }
        uint64_t lu = static_cast<uint64_t>(l.i), ru = static_cast<uint64_t>(r.i);
        switch (b.op) {
        case Tok::Plus: out.i = static_cast<int64_t>(lu + ru); break;
        case Tok::Minus: out.i = static_cast<int64_t>(lu - ru); break;
        case Tok::Star: out.i = static_cast<int64_t>(lu * ru); break;
        case Tok::Slash: out.i = isUnsigned ? static_cast<int64_t>(lu / ru) : l.i / r.i; break;
        case Tok::Percent: out.i = isUnsigned ? static_cast<int64_t>(lu % ru) : l.i % r.i; break;
        case Tok::Pipe: out.i = l.i | r.i; break;
        case Tok::Amp: out.i = l.i & r.i; break;
        case Tok::Caret: out.i = l.i ^ r.i; break;
        default: return false;
        }
        wrapTo(out, e.type);
        return true;
    }
    default:
        if (diag) diag->error(e.loc, "initialisers outside functions must be constant expressions");
        return false;
    }
}

} // namespace viz
