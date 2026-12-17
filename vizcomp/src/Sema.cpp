#include "Sema.h"
#include <map>
#include <set>
#include <algorithm>
#include <cmath>
#include <iterator>
#include <functional>
#include <limits>

namespace viz {

static bool isResultPart(const Expr& e);

static bool isComparison(Tok op) {
    return op == Tok::EqEq || op == Tok::NotEq || op == Tok::Less || op == Tok::Greater || op == Tok::LessEq ||
           op == Tok::GreaterEq;
}
static bool isLogical(Tok op) { return op == Tok::AndAnd || op == Tok::OrOr; }

// A literal, or arithmetic on nothing but literals (e.g. 0xF0 | 0x0F, or -1). These adapt to the type
// they're used with, if the value fits; every other conversion must be written cast<T>(value).
static bool isLiteral(const Expr& e) {
    switch (e.kind) {
    case ExprKind::IntLit:
    case ExprKind::FloatLit: return true;
    case ExprKind::Unary: {
        auto& u = static_cast<const UnaryExpr&>(e);
        return u.op == Tok::Minus && isLiteral(*u.operand);
    }
    case ExprKind::Binary: {
        auto& b = static_cast<const BinaryExpr&>(e);
        return !isComparison(b.op) && !isLogical(b.op) && isLiteral(*b.lhs) && isLiteral(*b.rhs);
    }
    case ExprKind::Cast: { // only the conversions Sema inserted while adapting literals
        auto& c = static_cast<const CastExpr&>(e);
        return c.isImplicit && isLiteral(*c.operand);
    }
    default: return false;
    }
}

// True if the integer constant v (of type `from`; a u64 above INT64_MAX is held as a negative int64) fits in `to`.
static bool constFits(int64_t v, const Type* from, const Type* to) {
    if (v < 0 && from && from->kind == TypeKind::U64) return to->kind == TypeKind::U64;
    if (v < 0) return v >= intMin(to);
    return static_cast<uint64_t>(v) <= intMax(to);
}

static std::string constText(int64_t v, const Type* from) {
    if (v < 0 && from && from->kind == TypeKind::U64) return std::to_string(static_cast<uint64_t>(v));
    return std::to_string(v);
}

static std::string rangeText(const Type* t) { return std::to_string(intMin(t)) + " to " + std::to_string(intMax(t)); }

static const char* opSpelling(Tok op) {
    switch (op) {
    case Tok::Plus: return "+";
    case Tok::Minus: return "-";
    case Tok::Star: return "*";
    case Tok::Slash: return "/";
    case Tok::Percent: return "%";
    case Tok::Pipe: return "|";
    case Tok::Shl: return "<<";
    case Tok::Shr: return ">>";
    case Tok::Amp: return "&";
    case Tok::Caret: return "^";
    case Tok::Tilde: return "~";
    case Tok::EqEq: return "==";
    case Tok::NotEq: return "!=";
    case Tok::Less: return "<";
    case Tok::Greater: return ">";
    case Tok::LessEq: return "<=";
    case Tok::GreaterEq: return ">=";
    case Tok::AndAnd: return "&&";
    case Tok::OrOr: return "||";
    default: return "?";
    }
}

std::string displayName(const FuncDecl& fn) {
    if (fn.isLambda) return "lambda";
    if (!fn.owner) return fn.name;
    return fn.owner->name + "." + fn.name;
}

// ------------------------------------------------------------------ top level

void Sema::run(Module& m) {
    module_ = &m;
    collect(m);
    checkStructCycles(m);
    for (auto& g : m.globals) checkGlobal(*g);
    for (auto& fn : m.funcs)
        if (!fn->isExtern) checkFunction(*fn);
    for (auto& s : m.structs)
        for (auto& meth : s->methods) checkFunction(*meth);
    // --profile: the inspector reads the globals through the globals struct, so a program's entry file has one.
    if (profile_)
        for (auto& fn : m.funcs)
            if (fn->name == "main" && !fn->isExtern) {
                seeType(makeGlobalsStruct());
                m.usesReflection = m.usesStrings = m.usesArrays = true;
            }
    if (gC64 && m.usesReflection && !diag_.errorCount())
        diag_.error({}, "this program uses reflection (dump, reflect_types, globals, ...), which isn't available with --target c64");
    if (m.usesReflection) assignReflectIds(m);
}

// allowStruct also covers function types: both are passed by reference, never by value.
// allowStructValue allows a struct or union by value (a parameter), but not other aggregates.
bool Sema::resolveType(TypeRef& t, const char* context, bool allowVoid, bool allowStruct, bool allowStructValue) {
    const bool named = !t.type; // written in the program (a built-in function's types are set already)
    if (!t.type && t.elem && t.isAtomic) { // atomic<T>: an integer, bool or rawptr
        if (!resolveType(*t.elem, "an atomic's type", false, false)) return false;
        const Type* et = t.elem->type;
        if (t.elem->isRef || !(et->isInteger() || et->isBool() || et->isRawPtr()) || et->typedefBase) {
            diag_.error(t.elem->loc, "atomic<T> holds an integer, a bool or a rawptr, not " + t.elem->name);
            return false;
        }
        t.type = Type::atomic(et);
        t.name = t.type->name;
    }
    if (!t.type && t.elem && t.isHashTable) { // hashtable<T> or hashtable<T&>
        if (!resolveType(*t.elem, "a hashtable item type", false, true)) return false;
        const Type* et = t.elem->type;
        if (!t.elem->isRef && noCopy(et)) {
            diag_.error(t.elem->loc, "a hashtable can't hold " + et->name + ", which can't be copied; hold references "
                                     "(hashtable<" + et->name + "&>)");
            return false;
        }
        if (!t.elem->isRef && (et->isDynArray() || et->isHashTable() || et->isFunction())) {
            diag_.error(t.elem->loc, "hashtables of " + et->name + " aren't supported yet; items can be numbers, bools, "
                                     "enums, strings, structs or static arrays, or references (hashtable<T&>)");
            return false;
        }
        t.type = Type::hashtable(et, t.elem->isRef);
        t.name = t.type->name;
        module_->usesArrays = true;
    }
    if (!t.type && t.elem) { // array<T,N> or array<T>
        // array<reflect_type> &all := reflect_types(); a reference to reflection data, which is read-only
        auto bt = t.elem->type || t.elem->elem ? structs_.end() : structs_.find(t.elem->name);
        if (t.isRef && t.arrayCount == 0 && !t.elem->isRef && bt != structs_.end() && bt->second->builtin)
            t.elem->type = &bt->second->type;
        else if (!resolveType(*t.elem, "an array element type", false, true)) return false;
        if (!t.countEnum.empty()) { // array<T, MyEnum.count>
            auto en = enums_.find(t.countEnum);
            if (en == enums_.end()) {
                diag_.error(t.loc, "unknown enum '" + t.countEnum + "' in the array size");
                return false;
            }
            int64_t n = t.countMember == "count" ? static_cast<int64_t>(en->second->entries.size())
                        : t.countMember == "max"  ? en->second->maxValue
                                                  : -1;
            if (t.countMember != "count" && t.countMember != "max") {
                diag_.error(t.loc, "an array size can use " + t.countEnum + ".count or " + t.countEnum + ".max, not ." +
                                       t.countMember);
                return false;
            }
            if (n <= 0) {
                diag_.error(t.loc, "array size " + t.countEnum + "." + t.countMember + " is " + std::to_string(n) +
                                       "; a static array needs at least 1 element");
                return false;
            }
            t.arrayCount = static_cast<uint64_t>(n);
        }
        const Type* et = t.elem->type;
        if (t.arrayCount == 0 && noCopy(et)) {
            diag_.error(t.elem->loc, "a dynamic array can't hold " + et->name + ": it moves its elements as it grows, "
                                     "and " + et->name + " can't be moved or copied; use a static array, array<" +
                                     et->name + ",N>");
            return false;
        }
        if (et->ownsHeap() && !et->isString()) {
            diag_.error(t.elem->loc, "arrays of " + et->name + " aren't supported yet; elements must be numbers, bools, "
                                     "strings, structs or static arrays");
            return false;
        }
        t.type = Type::array(et, t.arrayCount, t.arrayCount == 0);
        t.name = t.type->name;
        module_->usesArrays = true;
    }
    if (!t.type) {
        auto it = structs_.find(t.name);
        if (it != structs_.end()) {
            t.type = &it->second->type;
        } else if (auto in = interfaces_.find(t.name); in != interfaces_.end()) {
            t.type = &in->second->type;
        } else if (auto ft = funcTypes_.find(t.name); ft != funcTypes_.end()) {
            t.type = &ft->second->type;
        } else if (auto en = enums_.find(t.name); en != enums_.end()) {
            t.type = &en->second->type;
        } else if (auto td = typedefs_.find(t.name); td != typedefs_.end()) {
            t.type = &td->second->type;
        } else if (t.name == "file" || t.name == "dir") {
            t.type = t.name == "file" ? Type::file() : Type::dir();
        } else if (t.name == "rawptr") {
            t.type = Type::rawptr();
        } else if (t.name == "mutex" || t.name == "semaphore" || t.name == "thread" || t.name == "atomic_flag") {
            t.type = t.name == "mutex"       ? Type::mutex()
                     : t.name == "semaphore" ? Type::semaphore()
                     : t.name == "thread"    ? Type::thread()
                                             : Type::atomicFlag();
        } else {
            diag_.error(t.loc, "unknown type '" + t.name + "'");
            return false;
        }
    }
    const bool stringVar = t.type->isString() && !t.isRef && std::string(context) == "a variable type"; // string is preset
    if (gC64 && (named || stringVar)) { // what needs a heap, threads, files or reflection
        const Type* c = t.type;
        const char* why = c->isString() && !t.isRef ? "it needs a heap (a string& parameter that's given literals is fine)"
                          : c->isDynArray() || c->isHashTable() ? "it needs a heap; use a static array<T,N>"
                          : c->isFunction()                     ? "it needs a heap"
                          : c->isPointer() || c->isInterface()  ? "it needs reflection; use a reference or a rawptr"
                          : c->isSync()                         ? "there are no threads"
                          : c->isHandle()                       ? "there are no files"
                                                                : nullptr;
        // It keeps its type, so that what uses it isn't an error too.
        if (why) diag_.error(t.loc, c->name + " isn't available with --target c64: " + why);
    }
    if (t.type->isString()) module_->usesStrings = true;
    if (t.type->isSync()) module_->usesSync = true;
    if (t.type->kind == TypeKind::Thread) module_->usesStrings = true; // start takes a name
    if (t.type->isPointer() || t.type->isInterface()) { // a pointer holds a reflect_type, as an interface's vtable does
        module_->usesReflection = module_->usesStrings = module_->usesArrays = true;
        seeType(t.type);
    }
    if (t.type->isArray() || t.type->isDynArray() || t.type->isHashTable()) seeType(t.type);
    if (t.type->isStruct() && t.type->structDecl->builtin) {
        module_->usesReflection = module_->usesStrings = module_->usesArrays = true;
        if (!t.isRef) {
            diag_.error(t.loc, t.type->name + " is read-only reflection data and can only be used by reference, as in " +
                                   t.type->name + " &t := x.reflect;");
            return false;
        }
    }
    if (t.isVolatile) {
        const std::string where = context;
        if (where != "a variable type" && where != "a field type" && where != "a parameter type") {
            diag_.error(t.loc, "volatile isn't allowed on " + where + "; it goes on variables, fields and parameters");
            return false;
        }
        const Type* v = t.type;
        while (v->isArray()) v = v->elem;
        if (!(v->isNumeric() || v->isBool() || v->isEnum() || v->isRawPtr() || v->isStruct()) || needsDrop(v) || noCopy(v)) {
            diag_.error(t.loc, t.type->name + " can't be volatile: that's for numbers, bools, enums, rawptrs, and static "
                                              "arrays and structs of them" + (v->isSync() ? " (an atomic is never optimised away)" : ""));
            return false;
        }
    }
    // Functions return strings, array<T>s, hashtables and function values by value (only a return type can be void).
    bool returned = allowVoid && !t.type->isArray();
    if ((t.type->isString() || t.type->isDynArray() || t.type->isArray() || t.type->isHashTable()) && !allowStruct &&
        !returned && !t.isRef) {
        diag_.error(t.loc, t.type->name + " is not supported as " + context + " yet (pass it by reference: " +
                               t.type->name + " &name)");
        return false;
    }
    if (t.type->isFunction() && !allowStruct && !returned) {
        diag_.error(t.loc, "function type '" + t.name + "' is not supported as " + context +
                               " yet (pass it by reference: " + t.name + " &name)");
        return false;
    }
    if (t.isRef && t.type->isVoid()) {
        diag_.error(t.loc, "there are no references to void");
        return false;
    }
    if (t.type->isVoid() && !allowVoid) {
        diag_.error(t.loc, std::string("'void' is not allowed as ") + context);
        return false;
    }
    if (t.type->isStruct() && !allowStruct && !allowStructValue) {
        diag_.error(t.loc, "struct type '" + t.name + "' is not supported as " + context +
                               " yet (pass a struct to a method instead)");
        return false;
    }
    return true;
}

// Works out each entry's value: the one before plus 1 (0 for the first), or its "= value", which can use
// literals, earlier entries (by bare name) and arithmetic.
void Sema::checkEnum(EnumDecl& en) {
    if (en.entries.empty()) {
        diag_.error(en.loc, "enum '" + en.name + "' needs at least one entry");
        return;
    }
    const Type* base = en.type.elem ? en.type.elem : Type::i32();
    int64_t next = 0;
    bool first = true, nextOverflows = false;
    for (size_t i = 0; i < en.entries.size(); ++i) {
        auto& entry = en.entries[i];
        if (entry.name == "count" || entry.name == "max" || entry.name == "reflect")
            diag_.error(entry.loc, "an enum entry can't be called '" + entry.name + "': " + en.name + "." + entry.name +
                                       " is built in");
        for (size_t j = 0; j < i; ++j)
            if (en.entries[j].name == entry.name) diag_.error(entry.loc, "duplicate enum entry '" + entry.name + "'");
        int64_t value = next;
        if (entry.init) {
            // Replace each earlier entry's name with its value, then fold the expression.
            bool ok = true;
            std::function<void(ExprPtr&)> subst = [&](ExprPtr& x) {
                switch (x->kind) {
                case ExprKind::VarRef: {
                    auto& v = static_cast<VarRefExpr&>(*x);
                    for (size_t j = 0; j < i; ++j)
                        if (en.entries[j].name == v.name) {
                            x = std::make_unique<IntLitExpr>(v.loc, en.entries[j].value);
                            return;
                        }
                    bool later = false;
                    for (size_t j = i; j < en.entries.size(); ++j) later = later || en.entries[j].name == v.name;
                    diag_.error(v.loc, later ? "enum entry '" + v.name + "' is used before its value is known; only earlier entries can be used"
                                             : "'" + v.name + "' is not an earlier entry of enum '" + en.name + "'");
                    ok = false;
                    return;
                }
                case ExprKind::Unary: subst(static_cast<UnaryExpr&>(*x).operand); return;
                case ExprKind::Binary:
                    subst(static_cast<BinaryExpr&>(*x).lhs);
                    subst(static_cast<BinaryExpr&>(*x).rhs);
                    return;
                case ExprKind::IntLit: return;
                default:
                    diag_.error(x->loc, "an enum value must be an integer made of literals and earlier entries");
                    ok = false;
                    return;
                }
            };
            subst(entry.init);
            if (!ok) continue;
            checkExpr(entry.init);
            ConstValue cv;
            if (!entry.init->type) continue;
            if (!entry.init->type->isInteger() || !evalConstant(*entry.init, cv, &diag_) || cv.isFloat) {
                diag_.error(entry.init->loc, "an enum value must be an integer made of literals and earlier entries");
                continue;
            }
            // The value must fit the enum's integer type. A u64 literal above i64's range is held as its bit pattern.
            bool bigU64 = entry.init->type->kind == TypeKind::U64 && cv.i < 0;
            bool fits = base->isSigned ? !bigU64 && cv.i >= intMin(base) && cv.i <= static_cast<int64_t>(intMax(base))
                                       : (bigU64 ? base->kind == TypeKind::U64
                                                 : cv.i >= 0 && static_cast<uint64_t>(cv.i) <= intMax(base));
            if (!fits) {
                diag_.error(entry.init->loc, "enum value " + (bigU64 ? std::to_string(static_cast<uint64_t>(cv.i))
                                                                     : std::to_string(cv.i)) +
                                                 " is out of range for " + en.name + "'s type " + base->name + " (" +
                                                 std::to_string(intMin(base)) + " to " + std::to_string(intMax(base)) + ")");
                continue;
            }
            value = cv.i;
        } else if (!first && nextOverflows) {
            diag_.error(entry.loc, "enum entry '" + entry.name + "' would be one past " + std::to_string(intMax(base)) +
                                       ", which is out of range for " + en.name + "'s type " + base->name);
        }
        entry.value = value;
        next = static_cast<int64_t>(static_cast<uint64_t>(value) + 1);
        nextOverflows = base->isSigned ? value == static_cast<int64_t>(intMax(base)) : static_cast<uint64_t>(value) == intMax(base);
        bool larger = base->isSigned ? value > en.maxValue : static_cast<uint64_t>(value) > static_cast<uint64_t>(en.maxValue);
        if (first || larger) en.maxValue = value;
        first = false;
    }
}

// MyEnum.entry is a constant of type MyEnum; MyEnum.count (number of entries) and MyEnum.max (largest
// entry value) are i32 constants. A variable, global or field with the enum's name hides it.
// Also MyType.reflect for a struct, enum or function type name.
bool Sema::typeMember(ExprPtr& e) {
    auto& m = static_cast<MemberExpr&>(*e);
    if (m.object->kind != ExprKind::VarRef) return false;
    const std::string& name = static_cast<VarRefExpr&>(*m.object).name;
    if (lookupVar(name) || globals_.count(name) || (curFn_ && curFn_->owner && curFn_->owner->findField(name) >= 0))
        return false;
    SourceLoc loc = m.loc;
    if (m.member == "reflect") {
        const Type* t = nullptr;
        if (auto st = structs_.find(name); st != structs_.end()) t = &st->second->type;
        else if (auto in = interfaces_.find(name); in != interfaces_.end()) t = &in->second->type;
        else if (auto en = enums_.find(name); en != enums_.end()) t = &en->second->type;
        else if (auto ft = funcTypes_.find(name); ft != funcTypes_.end()) t = &ft->second->type;
        if (!t) return false;
        seeType(t);
        e = std::make_unique<ReflectExpr>(loc, t, reflectType_);
        module_->usesReflection = module_->usesStrings = module_->usesArrays = true;
        return true;
    }
    auto it = enums_.find(name);
    if (it == enums_.end()) return false;
    EnumDecl& en = *it->second;
    if (m.member == "count") {
        e = std::make_unique<EnumValueExpr>(loc, static_cast<int64_t>(en.entries.size()), Type::i32());
        return true;
    }
    if (m.member == "max") {
        e = std::make_unique<EnumValueExpr>(loc, en.maxValue, en.type.elem ? en.type.elem : Type::i32()); // the enum's integer type
        return true;
    }
    const EnumEntry* entry = en.find(m.member);
    if (!entry) {
        diag_.error(loc, "enum '" + en.name + "' has no entry '" + m.member + "'");
        return true; // leaves e untyped
    }
    e = std::make_unique<EnumValueExpr>(loc, entry->value, &en.type);
    return true;
}

// MyEnum.from_string(text, value): sets value to the entry called text and is true, or is false and leaves value alone if
// there isn't one. A variable, global or field with the enum's name hides it, as for typeMember.
bool Sema::enumFunction(MethodCallExpr& c) {
    if (c.object->kind != ExprKind::VarRef || c.method.empty()) return false;
    const std::string& name = static_cast<VarRefExpr&>(*c.object).name;
    auto it = enums_.find(name);
    if (it == enums_.end() || lookupVar(name) || globals_.count(name) ||
        (curFn_ && curFn_->owner && curFn_->owner->findField(name) >= 0))
        return false;
    const Type* en = &it->second->type;
    for (auto& a : c.args) checkExpr(a);
    if (c.method != "from_string") {
        diag_.error(c.loc, "enum '" + name + "' has no function '" + c.method + "'; it has from_string(text, value)");
        return true;
    }
    if (c.args.size() != 2) {
        diag_.error(c.loc, "'" + name + ".from_string()' expects 2 argument(s), got " + std::to_string(c.args.size()));
        return true;
    }
    if (!c.args[0]->type || !c.args[1]->type) return true;
    std::string what = "the value (argument 2) of '" + name + ".from_string()'";
    if (c.args[1]->kind == ExprKind::NullPtr) {
        diag_.error(c.args[1]->loc, what + " must refer to a variable or field, not nullptr");
        return true;
    }
    if (!coerce(c.args[0], Type::string(), "the text (argument 1) of '" + name + ".from_string()'")) return true;
    if (!bindReference(c.args[1], en, what)) return true;
    seeType(en);
    module_->usesReflection = module_->usesStrings = module_->usesArrays = true;
    c.object = std::move(c.args[0]);
    c.args.erase(c.args.begin());
    c.stringMethod = MethodCallExpr::StringMethod::ToEnum;
    c.type = Type::boolean();
    return true;
}

// ------------------------------------------------------------- container methods

// The built-in methods of each container type, in one place: their names and argument counts.
namespace {
struct ContainerMethod {
    const char* name;
    int args;
    bool staticArray, dynArray, string, hashTable; // which containers have it
};
// A string is an array<u8>, so it has every dynamic array method, plus its own.
const ContainerMethod kContainerMethods[] = {
    // name                args static dyn  string hashtable
    {"size",                0, true,  true,  true,  true},
    {"capacity",            0, false, true,  true,  true},
    {"set_size",             1, false, true,  true,  false},
    {"set_capacity",         1, false, true,  true,  false},
    {"insert",              2, false, true,  true,  true},
    {"append",              1, false, true,  true,  false},
    {"remove",              1, false, true,  true,  true},
    {"remove_unordered",    1, false, true,  true,  false},
    {"sort",                1, true,  true,  true,  false},
    {"find",                1, false, false, true,  true},
    {"contains",            1, false, false, true,  true},
    {"clear",               0, false, true,  true,  true},
    {"free",                0, false, true,  true,  true},
    {"hash",                0, false, false, true,  false},
    {"lower",               0, false, false, true,  false},
    {"upper",               0, false, false, true,  false},
    {"trim",                0, false, false, true,  false},
    {"starts_with",          1, false, false, true,  false},
    {"ends_with",            1, false, false, true,  false},
    {"equals_ignore_case",   1, false, false, true,  false},
    {"substring",           2, false, false, true,  false},
    {"replace",             2, false, false, true,  false},
    {"split",               1, false, false, true,  false},
    {"to_i32",              0, false, false, true,  false},
    {"to_i64",              0, false, false, true,  false},
    {"to_f32",              0, false, false, true,  false},
    {"to_f64",              0, false, false, true,  false},
    {"cstr",                0, false, false, true,  false},
};

// The string methods that become calls of runtime functions (see Sema::stringCall). In params, 's' is a string, 'c'
// one character (a u8), and 'i' an i32. A method with two rows takes either. '?' starts the ones that can be left out.
struct StringCallMethod {
    const char* name;
    const char* params;
    const char* fn;
};
const StringCallMethod kStringCalls[] = {
    {"find", "s?i", ".str_find"},
    {"find", "c?i", ".str_find_char"},
    {"contains", "s", ".str_contains"},
    {"contains", "c", ".str_contains_char"},
    {"starts_with", "s", ".str_starts_with"},
    {"equals_ignore_case", "s", ".str_equals_ignore_case"},
    {"upper", "", ".str_upper"},
    {"trim", "", ".str_trim"},
    {"substring", "i?i", ".str_substring"},
    {"replace", "ss", ".str_replace"},
    {"replace", "cc", ".str_replace_char"},
    {"split", "s", ".str_split"},
    {"split", "c", ".str_split_char"},
    {"to_i32", "", ".str_to_i32"},
    {"to_i64", "", ".str_to_i64"},
    {"to_f32", "", ".str_to_f32"},
    {"to_f64", "", ".str_to_f64"},
};
bool hasMethod(const ContainerMethod& m, const Type* t) {
    return t->isArray()       ? m.staticArray
           : t->isDynArray()  ? m.dynArray
           : t->isString()    ? m.string
           : t->isHashTable() && m.hashTable;
}
} // namespace

// The number of arguments container type t's method `name` takes, or -1 if it has no such method.
int containerMethodArgs(const Type* t, const std::string& name) {
    for (auto& m : kContainerMethods)
        if (name == m.name && hasMethod(m, t)) return m.args;
    return -1;
}

bool isStringCall(const std::string& name) {
    for (auto& m : kStringCalls)
        if (name == m.name) return true;
    return false;
}

// "size(), capacity(), ..." for messages.
std::string containerMethodList(const Type* t) {
    std::string s;
    for (auto& m : kContainerMethods)
        if (hasMethod(m, t)) s += (s.empty() ? "" : ", ") + std::string(m.name) + (m.args ? "(...)" : "()");
    return s;
}

// ------------------------------------------------------------------- reflection
//
// enum ReflectionType { i8, i16, i32, f32, f64, struct, enum, string, array, function,
//                       u8, u16, u32, i64, u64, bool, dynarray, void, hashtable, pointer, file, dir, rawptr,
//                       union, atomic, atomic_flag, mutex, semaphore, thread, interface };
// struct reflect_member     { string name; reflect_type &type; i32 offset; bool isRef; };
// struct reflect_enum_entry { string name; i64 value; };
// struct reflect_param      { string name; reflect_type &type; bool isRef; };
// struct reflect_method     { string name; i32 id; reflect_type &returnType; bool returnsRef; array<reflect_param> params;
//                             string file; i32 line; };
// struct reflect_type       { i32 id; string name; ReflectionType type; i32 size; i32 count;
//                             reflect_type &itemType; array<reflect_member> members;
//                             array<reflect_enum_entry> entries; reflect_type &returnType; array<reflect_param> params;
//                             bool itemIsRef; array<reflect_method> methods; };
// The compiler emits one constant reflect_type per known type; x.reflect refers to it. All of it is read-only.
void Sema::makeReflectionTypes(Module& m) {
    static const char* kinds[] = {"i8", "i16", "i32", "f32", "f64", "struct", "enum", "string", "array",
                                  "function", "u8", "u16", "u32", "i64", "u64", "bool", "dynarray", "void", "hashtable", "pointer", "file", "dir", "rawptr", "union",
                                  "atomic", "atomic_flag", "mutex", "semaphore", "thread", "interface"};
    auto en = std::make_unique<EnumDecl>();
    en->name = "ReflectionType";
    for (size_t i = 0; i < std::size(kinds); ++i) {
        EnumEntry e;
        e.name = kinds[i];
        e.value = static_cast<int64_t>(i);
        en->entries.push_back(std::move(e));
    }
    en->maxValue = static_cast<int64_t>(std::size(kinds)) - 1;
    en->type.kind = TypeKind::Enum;
    en->type.name = en->name;
    en->type.llvmName = "i32";
    en->type.bits = 32;
    en->type.align = 4;
    en->type.isSigned = true;
    en->type.elem = Type::i32();
    en->type.enumDecl = en.get();
    enums_[en->name] = en.get();
    const Type* kindType = &en->type;
    m.builtinEnums.push_back(std::move(en));

    auto makeStruct = [&](const char* name) {
        auto sd = std::make_unique<StructDecl>();
        sd->builtin = true;
        sd->name = name;
        sd->type.kind = TypeKind::Struct;
        sd->type.name = name;
        sd->type.llvmName = std::string("%") + name;
        sd->type.structDecl = sd.get();
        structs_[name] = sd.get();
        StructDecl* p = sd.get();
        m.builtinStructs.push_back(std::move(sd));
        return p;
    };
    StructDecl* rt = makeStruct("reflect_type");
    StructDecl* rm = makeStruct("reflect_member");
    StructDecl* re = makeStruct("reflect_enum_entry");
    StructDecl* rp = makeStruct("reflect_param");
    StructDecl* rf = makeStruct("reflect_method");
    reflectType_ = &rt->type;
    reflectMember_ = &rm->type;
    auto field = [](StructDecl* sd, const char* name, const Type* t, bool isRef = false) {
        FieldDecl f;
        f.name = name;
        f.type = typeRefOf(t, {}, isRef);
        sd->fields.push_back(std::move(f));
    };
    field(rm, "name", Type::string());
    field(rm, "type", reflectType_, true);
    field(rm, "offset", Type::i32());
    field(rm, "isRef", Type::boolean());
    field(re, "name", Type::string());
    field(re, "value", Type::i64());
    field(rp, "name", Type::string());
    field(rp, "type", reflectType_, true);
    field(rp, "isRef", Type::boolean());
    field(rt, "id", Type::i32());
    field(rt, "name", Type::string());
    field(rt, "type", kindType);
    field(rt, "size", Type::i32());
    field(rt, "count", Type::i32());
    field(rt, "itemType", reflectType_, true);
    field(rt, "members", Type::array(reflectMember_, 0, true));
    field(rt, "entries", Type::array(&re->type, 0, true));
    field(rt, "returnType", reflectType_, true);
    field(rt, "params", Type::array(&rp->type, 0, true));
    field(rt, "itemIsRef", Type::boolean());
    field(rt, "methods", Type::array(&rf->type, 0, true));
    // Hidden (no program can name a field that starts with '$', and reflection doesn't list them): the functions that
    // give a new object of the type its default value and free what one owns, for new(type) and delete through a pointer.
    // Null when there's nothing to do (or, for $init, when new(type) can't make one).
    field(rt, "$init", Type::rawptr());
    field(rt, "$drop", Type::rawptr());
    field(rf, "name", Type::string());
    field(rf, "id", Type::i32());
    field(rf, "returnType", reflectType_, true);
    field(rf, "returnsRef", Type::boolean());
    field(rf, "params", Type::array(&rp->type, 0, true));
    field(rf, "file", Type::string());
    field(rf, "line", Type::i32());
}

void Sema::seeType(const Type* t) {
    if (std::find(seenTypes_.begin(), seenTypes_.end(), t) == seenTypes_.end()) seenTypes_.push_back(t);
}

// Ids: void and the built-in types first, then the reflection types, then structs, enums and function
// types in declaration order, then every array type in the order it was met.
void Sema::assignReflectIds(Module& m) {
    std::vector<const Type*>& list = m.reflectTypes;
    auto add = [&](const Type* t) {
        if (std::find(list.begin(), list.end(), t) == list.end()) list.push_back(t);
    };
    for (const Type* t : {Type::voidTy(), Type::i8(), Type::u8(), Type::i16(), Type::u16(), Type::i32(), Type::u32(),
                          Type::i64(), Type::u64(), Type::f32(), Type::f64(), Type::boolean(), Type::string()})
        add(t);
    for (auto& e : m.builtinEnums) add(&e->type);
    for (auto& s : m.builtinStructs) add(&s->type);
    for (auto& s : m.structs) add(&s->type);
    for (auto& s : m.interfaces) add(&s->type);
    for (auto& e : m.enums) add(&e->type);
    for (auto& td : m.typedefs) add(&td->type);
    for (auto& f : m.funcTypes) add(&f->type);
    // Arrays met while checking, plus the element types they lead to (which may be arrays too).
    for (size_t i = 0; i < seenTypes_.size(); ++i) {
        const Type* t = seenTypes_[i];
        if (t->elem) seeType(t->elem);
        if (t->isStruct())
            for (auto& f : t->structDecl->fields) seeType(f.type.type);
    }
    for (auto& s : m.builtinStructs)
        for (auto& f : s->fields) seeType(f.type.type);
    for (const Type* t : seenTypes_) add(t);
}

// reflect_type and the other reflection structs, and an array of them (reflect_types()): read-only data.
static bool isReflectionType(const Type* t) {
    if (t->isDynArray() && t->elem) t = t->elem;
    return t->isStruct() && t->structDecl->builtin;
}

// True if e is reflection data or part of it: a reflect_type / reflect_member, or a field or element of one.
bool Sema::isReflectionPart(const Expr& e) const {
    if (e.type && isReflectionType(e.type)) return true;
    if (e.kind == ExprKind::Member) return isReflectionPart(*static_cast<const MemberExpr&>(e).object);
    if (e.kind == ExprKind::Index) return isReflectionPart(*static_cast<const IndexExpr&>(e).object);
    return false;
}

// ------------------------------------------------------------------- the compiler's data

// The implicit 'globals' struct: a reference field for every global this file knows (its own and imported ones),
// in declaration order. Reference globals are left out: a field can only hold a fixed address. In reflection, its
// methods are the file's functions.
const Type* Sema::makeGlobalsStruct() {
    Module& m = *module_;
    if (m.globalsStruct) return &m.globalsStruct->type;
    auto sd = std::make_unique<StructDecl>();
    sd->name = "globals";
    sd->type.kind = TypeKind::Struct;
    sd->type.name = "globals";
    sd->type.llvmName = "%vizc.globals";
    sd->type.structDecl = sd.get();
    for (auto& g : m.globals) {
        if (g->type.isRef || !g->sym.type) continue;
        FieldDecl f;
        f.name = g->name;
        f.type = typeRefOf(g->sym.type, g->loc, true);
        f.type.isVolatile = g->sym.isVolatile;
        sd->fields.push_back(std::move(f));
        m.globalsVars.push_back(g.get());
        seeType(g->sym.type);
    }
    m.globalsStruct = sd.get();
    m.builtinStructs.push_back(std::move(sd));
    return &m.globalsStruct->type;
}

// reflect_types(), globals and heat_map, when the program has nothing else by that name.
bool Sema::builtinData(ExprPtr& e, const std::string& name, bool isCall) {
    SourceLoc loc = e->loc;
    std::unique_ptr<ReflectExpr> r;
    if (isCall && name == "reflect_types") {
        const Type* t = Type::array(reflectType_, 0, true);
        seeType(t);
        r = std::make_unique<ReflectExpr>(loc, nullptr, t);
        r->symbol = "@vizc.reflect_types";
        module_->usesReflection = module_->usesStrings = module_->usesArrays = true;
    } else if (!isCall && name == "globals") {
        const Type* t = makeGlobalsStruct();
        seeType(t);
        r = std::make_unique<ReflectExpr>(loc, nullptr, t);
        r->symbol = "@vizc.globals";
        module_->usesReflection = module_->usesStrings = module_->usesArrays = true;
    } else if (!isCall && name == "heat_map") {
        const Type* t = Type::array(Type::u8(), 0, true);
        seeType(t);
        r = std::make_unique<ReflectExpr>(loc, nullptr, t);
        r->symbol = "@vizc_heat_map";
        module_->usesArrays = module_->usesHeatMap = true;
    } else if (!isCall && name == "profile_map") {
        const Type* t = Type::array(Type::i64(), 0, true);
        seeType(t);
        r = std::make_unique<ReflectExpr>(loc, nullptr, t);
        r->symbol = "@vizc_profile_map";
        module_->usesArrays = module_->usesProfileMap = true;
    } else if (!isCall && name == "call_map") { // --profile: calls per function in the last frame
        const Type* t = Type::array(Type::u32(), 0, true);
        seeType(t);
        r = std::make_unique<ReflectExpr>(loc, nullptr, t);
        r->symbol = "@vizc_call_map";
        module_->usesArrays = module_->usesCallMap = true;
    } else if (!isCall && name == "spike_map") { // --profile: each function's longest frame since clear_spikes()
        const Type* t = Type::array(Type::i64(), 0, true);
        seeType(t);
        r = std::make_unique<ReflectExpr>(loc, nullptr, t);
        r->symbol = "@vizc_spike_map";
        module_->usesArrays = module_->usesSpikeMap = true;
    } else
        return false;
    e = std::move(r);
    return true;
}

// ------------------------------------------------------------------- debugging built-ins

// x as written, for dump(x)'s heading: a variable, this, or a chain of fields of one. Empty for anything else.
static std::string exprLabel(const Expr& e) {
    if (e.kind == ExprKind::VarRef) return static_cast<const VarRefExpr&>(e).name;
    if (e.kind == ExprKind::This) return "this";
    if (e.kind == ExprKind::Member) {
        auto& m = static_cast<const MemberExpr&>(e);
        std::string o = exprLabel(*m.object);
        return o.empty() ? "" : o + "." + m.member;
    }
    return "";
}

// breakpoint(), assert(cond), assert(cond, msg), dump(x), stacktrace(). Returns false if c is none of them.
bool Sema::checkDebugBuiltin(CallExpr& c) {
    using B = CallExpr::Builtin;
    if (c.callee == "breakpoint") c.builtin = B::Breakpoint;
    else if (c.callee == "assert") c.builtin = B::Assert;
    else if (c.callee == "dump") c.builtin = B::Dump;
    else if (c.callee == "inspect") c.builtin = B::Inspect;
    else if (c.callee == "uninspect") c.builtin = B::Uninspect;
    else if (c.callee == "stacktrace") c.builtin = B::Stacktrace;
    else return false;
    if (!curFn_) {
        diag_.error(c.loc, "initialisers outside functions must be constants; calls are not allowed here");
        return true;
    }
    for (auto& a : c.args) checkExpr(a);
    auto count = [&](size_t lo, size_t hi, const char* usage) {
        if (c.args.size() >= lo && c.args.size() <= hi) return true;
        diag_.error(c.loc, c.callee + " takes " + usage);
        return false;
    };
    switch (c.builtin) {
    case B::Breakpoint:
        count(0, 0, "no arguments: breakpoint();");
        c.type = Type::voidTy();
        break;
    case B::Stacktrace:
        count(0, 0, "no arguments: string s = stacktrace();");
        c.type = Type::string();
        module_->usesStrings = true;
        break;
    case B::Assert:
        c.type = Type::voidTy();
        if (!count(1, 2, "a condition and an optional message: assert(n > 0, \"n must be positive\");")) break;
        if (c.args[0]->type) coerce(c.args[0], Type::boolean(), "the condition of assert");
        if (c.args.size() == 2 && c.args[1]->type && !c.args[1]->type->isString())
            diag_.error(c.args[1]->loc, "assert's message must be a string, not '" + c.args[1]->type->name + "'");
        module_->usesStrings = true;
        break;
    case B::Dump: {
        c.type = Type::voidTy();
        if (!count(1, 1, "one value: dump(x);")) break;
        Expr& x = *c.args[0];
        if (!x.type) break;
        if (x.type->isVoid()) {
            diag_.error(x.loc, "a void call has no value to dump");
            break;
        }
        bool plain = x.type->isNumeric() || x.type->isBool() || x.type->isEnum() || x.type->isString() ||
                     x.type->isRawPtr();
        if (!x.addressable() && !plain && !isResultPart(x)) {
            diag_.error(x.loc, "dump needs a variable, field or element of type '" + x.type->name +
                                   "'; store the value in a variable first");
            break;
        }
        c.label = exprLabel(x);
        seeType(x.type);
        module_->usesReflection = module_->usesStrings = module_->usesArrays = true;
        break;
    }
    case B::Inspect:
    case B::Uninspect: {
        c.type = Type::voidTy();
        bool add = c.builtin == B::Inspect;
        if (!count(1, add ? 2 : 1, add ? "a value and an optional name: inspect(x); or inspect(x, \"name\");"
                                       : "one value: uninspect(x);"))
            break;
        Expr& x = *c.args[0];
        if (!x.type) break;
        if (x.type->isVoid() || !x.addressable()) {
            diag_.error(x.loc, c.callee + " needs a variable, field or element: the inspector reads it while the "
                                          "program runs, so it can't be a temporary value");
            break;
        }
        if (c.args.size() == 2 && c.args[1]->type && !c.args[1]->type->isString())
            diag_.error(c.args[1]->loc, "inspect's name must be a string, not '" + c.args[1]->type->name + "'");
        c.label = exprLabel(x);
        seeType(x.type);
        module_->usesReflection = module_->usesStrings = module_->usesArrays = true;
        break;
    }
    default: break;
    }
    return true;
}

// ------------------------------------------------------------------- formatting

// print(fmt, args...) prints, and string.format(fmt, args...) returns, the format string with each {...}
// replaced by an argument, as in C++'s std::format. The format must be a string literal; Sema splits it
// into pieces and checks each argument against its spec. print(s) with one non-literal string prints s as is.
// A user function or variable called print hides the built-in one.
bool Sema::checkFormat(ExprPtr& e) {
    auto& c = static_cast<CallExpr&>(*e);
    bool toString = c.callee == "string.format";
    bool toFile = c.callee == "fprint"; // fprint(f, fmt, args...): writes to a file, gives a file_error_code
    if (!toString && ((c.callee != "print" && !toFile) || lookupVar(c.callee) ||
                      (funcs_.count(c.callee) && !funcs_[c.callee]->isRuntime)))
        return false;
    std::string what = toString ? "string.format" : toFile ? "fprint" : "print";
    ExprPtr file;
    if (toFile) {
        if (c.args.size() < 2) {
            for (auto& a : c.args) checkExpr(a);
            diag_.error(c.loc, "fprint needs a file and a format string, as in fprint(f, \"x = {}\\n\", x)");
            return true;
        }
        checkExpr(c.args[0]);
        if (c.args[0]->type && !bindReference(c.args[0], Type::file(), "the file (argument 1) of fprint")) {
            for (size_t i = 1; i < c.args.size(); ++i) checkExpr(c.args[i]);
            return true;
        }
        file = std::move(c.args[0]);
        c.args.erase(c.args.begin());
    }
    if (c.args.empty()) {
        diag_.error(c.loc, what + " needs a format string, as in " + what + "(\"x = {}\\n\", x)");
        return true;
    }
    for (auto& a : c.args) checkExpr(a);
    for (auto& a : c.args)
        if (!a->type) return true;
    if (c.args[0]->kind != ExprKind::StringLit) {
        if (!c.args[0]->type->isString()) {
            diag_.error(c.args[0]->loc, what + "'s first argument is the format string, not " + c.args[0]->type->name);
            return true;
        }
        if (c.args.size() == 1) { // print(s) / string.format(s) / fprint(f, s): s as is
            if (toString) {
                e = std::move(c.args[0]);
                return true;
            }
            auto call = std::make_unique<CallExpr>(c.loc, toFile ? ".fprint_str" : ".print_str");
            if (toFile) call->args.push_back(std::move(file));
            call->args.push_back(std::move(c.args[0]));
            e = std::move(call);
            checkExpr(e);
            return true;
        }
        diag_.error(c.args[0]->loc, "the format string must be a string literal, so its {} can be checked when compiling");
        return true;
    }
    auto f = std::make_unique<FormatExpr>(c.loc, toString);
    f->file = std::move(file);
    const std::string fmt = static_cast<StringLitExpr&>(*c.args[0]).value;
    SourceLoc floc = c.args[0]->loc;
    for (size_t i = 1; i < c.args.size(); ++i) f->args.push_back(std::move(c.args[i]));
    f->format = std::move(c.args[0]);
    size_t nargs = f->args.size();
    std::vector<bool> used(nargs, false);
    // A rawptr prints as its address: it's formatted as a u64, in hex with 0x unless the spec says otherwise.
    std::vector<bool> rawArg(nargs, false);
    for (size_t i = 0; i < nargs; ++i) {
        if (f->args[i]->kind == ExprKind::New)
            diag_.error(f->args[i]->loc, "new makes an object to bind with :=, not a value to print");
        if (!f->args[i]->type->isRawPtr()) continue;
        rawArg[i] = true;
        SourceLoc loc = f->args[i]->loc;
        auto cast = std::make_unique<CastExpr>(loc, typeRefOf(Type::u64(), loc), std::move(f->args[i]), true);
        cast->type = Type::u64();
        f->args[i] = std::move(cast);
    }
    std::string text;
    int nextArg = 0;
    bool manual = false, automatic = false, ok = true;
    auto fail = [&](const std::string& msg) {
        diag_.error(floc, "format string: " + msg);
        ok = false;
    };
    auto flushText = [&] {
        if (text.empty()) return;
        FormatExpr::Piece p;
        p.text = std::make_unique<StringLitExpr>(floc, text);
        p.text->type = Type::string();
        p.text->irName = "@.str." + std::to_string(module_->strings.size());
        module_->strings.push_back(p.text.get());
        f->pieces.push_back(std::move(p));
        text.clear();
    };
    for (size_t i = 0; i < fmt.size() && ok; ++i) {
        char ch = fmt[i];
        if (ch == '}') {
            if (i + 1 < fmt.size() && fmt[i + 1] == '}') { text += '}'; ++i; continue; }
            fail("a '}' must be written '}}'");
            break;
        }
        if (ch != '{') { text += ch; continue; }
        if (i + 1 < fmt.size() && fmt[i + 1] == '{') { text += '{'; ++i; continue; }
        size_t close = fmt.find('}', i);
        if (close == std::string::npos) { fail("a '{' has no closing '}' (write '{{' for a '{')"); break; }
        std::string field = fmt.substr(i + 1, close - i - 1);
        std::string spec;
        size_t colon = field.find(':');
        std::string index = field.substr(0, colon);
        if (colon != std::string::npos) spec = field.substr(colon + 1);
        FormatExpr::Piece p;
        if (index.empty()) {
            automatic = true;
            p.arg = nextArg++;
        } else {
            manual = true;
            for (char d : index)
                if (d < '0' || d > '9') { fail("'{" + field + "}' needs an argument number or nothing before ':'"); break; }
            if (!ok) break;
            p.arg = std::atoi(index.c_str());
        }
        if (manual && automatic) { fail("'{}' and '{N}' can't be mixed in one format string"); break; }
        if (p.arg >= static_cast<int>(nargs)) {
            fail("'{" + field + "}' needs argument " + std::to_string(p.arg + 1) + ", but only " + std::to_string(nargs) +
                 " argument(s) follow the format string");
            break;
        }
        // [[fill]align][sign][#][0][width][.precision][type]
        FormatSpec& s = p.spec;
        size_t k = 0;
        auto isAlign = [](char a) { return a == '<' || a == '>' || a == '^'; };
        if (spec.size() >= 2 && isAlign(spec[1])) { s.fill = spec[0]; s.align = spec[1]; k = 2; }
        else if (!spec.empty() && isAlign(spec[0])) { s.align = spec[0]; k = 1; }
        if (k < spec.size() && (spec[k] == '+' || spec[k] == '-' || spec[k] == ' ')) s.sign = spec[k++];
        if (k < spec.size() && spec[k] == '#') { s.alt = 1; ++k; }
        if (k < spec.size() && spec[k] == '0') { s.zero = 1; ++k; }
        int width = 0;
        while (k < spec.size() && spec[k] >= '0' && spec[k] <= '9' && width < 10000) width = width * 10 + (spec[k++] - '0');
        s.width = width;
        if (k < spec.size() && spec[k] == '.') {
            ++k;
            int prec = 0;
            bool digits = false;
            while (k < spec.size() && spec[k] >= '0' && spec[k] <= '9' && prec < 10000) { prec = prec * 10 + (spec[k++] - '0'); digits = true; }
            if (!digits) { fail("'{" + field + "}': '.' must be followed by a precision, as in {:.2f}"); break; }
            s.precision = prec;
        }
        if (k < spec.size()) s.type = spec[k++];
        if (k < spec.size()) { fail("'{" + field + "}' has an unknown format spec '" + spec + "'"); break; }
        // Check the spec against the argument's type.
        const Type* at = f->args[p.arg]->type;
        if (rawArg[p.arg] && s.type == 0) { s.type = 'x'; s.alt = 1; }
        std::string where = "'{" + field + "}' (argument " + std::to_string(p.arg + 1) + ", " +
                            (rawArg[p.arg] ? std::string("rawptr") : at->name) + ")";
        auto allowed = [&](const char* types) { return s.type == 0 || std::string(types).find(s.type) != std::string::npos; };
        if (at->isInteger() || at->isBool()) {
            const char* types = at->isBool() ? "sdxXbBo" : "dxXbBoc";
            if (!allowed(types)) { fail(where + ": type '" + std::string(1, s.type) + "' needs " + (at->isBool() ? "s, d, x, X, b, B or o" : "d, x, X, b, B, o or c")); break; }
            if (s.precision >= 0) { fail(where + ": integers have no precision"); break; }
            if ((at->isBool() && (s.type == 0 || s.type == 's')) && (s.sign || s.alt || s.zero)) { fail(where + ": a bool shown as text can't have a sign, '#' or '0'"); break; }
        } else if (at->isFloat()) {
            if (!allowed("fFeEgG")) { fail(where + ": type '" + std::string(1, s.type) + "' needs f, F, e, E, g or G"); break; }
            if (s.precision > 30) { fail(where + ": the precision can be at most 30"); break; }
        } else if (at->isString()) {
            if (!allowed("s")) { fail(where + ": type '" + std::string(1, s.type) + "' needs s"); break; }
            if (s.sign || s.alt || s.zero) { fail(where + ": strings can't have a sign, '#' or '0'"); break; }
        } else if (at->isEnum()) {
            // {} prints the entry's name, found in the reflection data; an integer type prints its value.
            if (!allowed("sdxXbBo")) { fail(where + ": type '" + std::string(1, s.type) + "' needs s, d, x, X, b, B or o"); break; }
            bool asText = s.type == 0 || s.type == 's';
            if (asText && (s.sign || s.alt || s.zero)) { fail(where + ": an enum shown by name can't have a sign, '#' or '0'"); break; }
            if (!asText && s.precision >= 0) { fail(where + ": integers have no precision"); break; }
            if (!gC64) { // the C64 prints its value
                seeType(at);
                module_->usesReflection = module_->usesArrays = true;
            }
        } else {
            fail(where + ": values of type " + at->name + " can't be formatted");
            break;
        }
        used[p.arg] = true;
        flushText();
        f->pieces.push_back(std::move(p));
        i = close;
    }
    if (!ok) return true;
    flushText();
    for (size_t i = 0; i < nargs; ++i)
        if (!used[i]) diag_.warning(f->args[i]->loc, "argument " + std::to_string(i + 1) + " isn't used by the format string");
    module_->usesStrings = true;
    f->type = toString ? Type::string() : f->file ? fileErrorType_ : Type::voidTy();
    e = std::move(f);
    return true;
}

static bool holdsThread(const Type* t) {
    if (t->kind == TypeKind::Thread) return true;
    if (t->isArray()) return holdsThread(t->elem);
    if (t->isStruct())
        for (auto& f : t->structDecl->fields)
            if (!f.type.isRef && f.type.type && holdsThread(f.type.type)) return true;
    return false;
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

    if (m.usesThreads) addThreadTypes(m);
    makeReflectionTypes(m);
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
    // interface Name { ... };  an interface value is 16 bytes, laid out like a pointer: { object, vtable }.
    for (auto& in : m.interfaces) {
        if (structs_.count(in->name) || !interfaces_.emplace(in->name, in.get()).second) {
            diag_.error(in->loc, "type '" + in->name + "' is already declared");
            continue;
        }
        in->type.kind = TypeKind::Interface;
        in->type.name = in->name;
        in->type.llvmName = "%vizc.ptr";
        in->type.bits = 128;
        in->type.align = 8;
        in->type.structDecl = in.get();
    }

    // typedef Name : Base; a distinct type laid out (and passed to C) exactly like Base, an integer, float or rawptr.
    for (auto& td : m.typedefs) {
        if (structs_.count(td->name) || interfaces_.count(td->name) || !typedefs_.emplace(td->name, td.get()).second) {
            diag_.error(td->loc, "type '" + td->name + "' is already declared");
            continue;
        }
        const Type* base = td->base.type;
        if (!base && !td->base.elem && td->base.name == "rawptr") base = Type::rawptr();
        if (!base || td->base.isRef || !(base->isNumeric() || base->isRawPtr())) {
            diag_.error(td->base.loc, "a typedef's base type is an integer, float or rawptr type, as in typedef SDL_Window "
                                      ": rawptr; or typedef SDL_WindowID : u32;, not '" + td->base.name + "'");
            base = Type::i32(); // carry on, so uses of the name don't add errors of their own
        }
        td->type = *base;
        td->type.name = td->name;
        td->type.typedefBase = base;
    }

    // Enums: "enum Color { red, green };", stored as 4-byte integers. Their values are worked out here,
    // since they only use literals and earlier entries.
    for (auto& en : m.enums) {
        if (structs_.count(en->name) || interfaces_.count(en->name) || typedefs_.count(en->name) || !enums_.emplace(en->name, en.get()).second) {
            diag_.error(en->loc, "type '" + en->name + "' is already declared");
            continue;
        }
        en->type.kind = TypeKind::Enum;
        en->type.name = en->name;
        // enum Name : T { ... } is stored as T (any integer type); without ': T' it's an i32.
        const Type* base = Type::i32();
        if (!en->underlying.empty()) {
            const Type* t = Type::numeric(en->underlying);
            if (!t || !t->isInteger())
                diag_.error(en->underlyingLoc, "an enum is stored as an integer type (i8 to u64), not " + en->underlying);
            else
                base = t;
        }
        en->type.llvmName = base->llvmName;
        en->type.bits = base->bits;
        en->type.align = base->align;
        en->type.isSigned = base->isSigned;
        en->type.elem = base;
        en->type.enumDecl = en.get();
        checkEnum(*en);
    }

    // The filesystem functions' enums. A program's own enum with the same name hides one.
    auto systemEnum = [&](const char* name, std::initializer_list<const char*> entries) -> const Type* {
        auto en = std::make_unique<EnumDecl>();
        en->name = name;
        int64_t v = 0;
        for (const char* e : entries) {
            EnumEntry entry;
            entry.name = e;
            entry.value = v++;
            en->entries.push_back(std::move(entry));
        }
        en->maxValue = v - 1;
        en->type.kind = TypeKind::Enum;
        en->type.name = name;
        en->type.llvmName = "i32";
        en->type.bits = 32;
        en->type.align = 4;
        en->type.isSigned = true;
        en->type.elem = Type::i32();
        en->type.enumDecl = en.get();
        if (!structs_.count(name) && !funcTypes_.count(name)) enums_.emplace(name, en.get());
        const Type* t = &en->type;
        m.systemEnums.push_back(std::move(en));
        return t;
    };
    const Type* openMode = systemEnum("file_open_mode", {"Read", "Create", "Append"});
    const Type* seekMode = systemEnum("file_seek_mode", {"Start", "Current", "End"});
    const Type* fileError = fileErrorType_ = systemEnum("file_error_code", {"Success", "UnknownPath", "Failure"});
    const Type* entryType = systemEnum("dir_entry_type", {"File", "Folder"});

    // Function types: "function i32 Callback(i32);"
    for (auto& f : m.funcTypes) {
        if (structs_.count(f->name) || interfaces_.count(f->name) || enums_.count(f->name) || !funcTypes_.emplace(f->name, f.get()).second) {
            diag_.error(f->loc, "type '" + f->name + "' is already declared");
            continue;
        }
        f->type.kind = TypeKind::Function;
        f->type.name = f->name;
        f->type.llvmName = "%vizc.fn";
        f->type.bits = 256;
        f->type.align = 8;
        f->type.funcDecl = f.get();
    }
    for (auto& f : m.funcTypes) {
        resolveType(f->sig.ret, "a return type", true, f->sig.ret.isRef, true);
        for (auto& p : f->sig.params) resolveType(p.type, "a parameter type", false, p.type.isRef, true);
    }

    for (auto& s : m.structs) {
        for (size_t i = 0; i < s->fields.size(); ++i) {
            auto& f = s->fields[i];
            resolveType(f.type, "a field type", false, true);
            // Node &next; a reference field: an address that starts empty, is bound with :=, and owns nothing.
            if (f.type.isRef && f.init)
                diag_.error(f.init->loc, "reference field '" + f.name + "' starts empty and can't have a default; "
                                         "bind it with :=");
            for (size_t j = 0; j < i; ++j)
                if (s->fields[j].name == f.name) diag_.error(f.loc, "duplicate field '" + f.name + "'");
            if (f.name == "reflect" || f.name == "valid")
                diag_.error(f.loc, "a field can't be called '" + f.name + "': x." + f.name + " is built in");
        }
        for (auto& meth : s->methods) {
            if (s->findField(meth->name) >= 0)
                diag_.error(meth->loc, "method '" + meth->name + "' has the same name as a field");
            if (s->findMethod(meth->name) != meth.get())
                diag_.error(meth->loc, "duplicate method '" + meth->name + "' (overloading is not supported)");
            meth->irName = "@" + s->name + "_" + meth->name;
            claimIrName(meth->irName.substr(1), meth->loc,
                        "method '" + displayName(*meth) + "' (C name '" + meth->irName.substr(1) + "')");
            declareFunction(*meth);
        }
    }

    // What an array or hashtable holds must be copyable. resolveType checks that, but not for a field whose item
    // type is a struct declared later, as that struct's own fields weren't known yet.
    for (auto& s : m.structs)
        for (auto& f : s->fields) {
            const Type* t = f.type.type;
            while (t && t->isArray()) t = t->elem;
            if (!t || !(t->isDynArray() || (t->isHashTable() && !t->elemIsRef)) || !noCopy(t->elem)) continue;
            diag_.error(f.loc, "field '" + f.name + "' is a " + t->name + ", which can't hold " + t->elem->name +
                                   ": it can't be moved or copied");
        }

    // Interface methods: signatures only, checked like a struct method's.
    for (auto& in : m.interfaces) {
        for (auto& meth : in->methods) {
            if (in->findMethod(meth->name) != meth.get())
                diag_.error(meth->loc, "duplicate method '" + meth->name + "' in interface '" + in->name +
                                           "' (overloading is not supported)");
            if (meth->name == "reflect" || meth->name == "valid" || meth->name == "type")
                diag_.error(meth->loc, "an interface method can't be called '" + meth->name + "': s." + meth->name +
                                           " is built in");
            declareFunction(*meth);
        }
    }
    checkInterfaces(m);

    // A union holds plain data: nothing records which field is in use, so nothing could know what to copy or
    // free. Its fields start zeroed, so they have no defaults. (Checked once every struct's fields are known.)
    for (auto& s : m.structs) {
        if (!s->isUnion) continue;
        if (s->fields.empty()) diag_.error(s->loc, "union '" + s->name + "' needs at least one field");
        for (auto& f : s->fields) {
            if (f.init) diag_.error(f.init->loc, "union fields can't have a default value; a union starts zeroed");
            if (f.type.type && !f.type.isRef && needsDrop(f.type.type))
                diag_.error(f.loc, "union field '" + f.name + "' can't be " + f.type.type->name +
                                       ": a union holds plain data (numbers, bools, enums, rawptrs, static arrays and "
                                       "structs of those), not anything that owns memory");
        }
    }

    // Default field values must be constants, e.g. "i32 count = 5;".
    for (auto& s : m.structs) {
        for (auto& f : s->fields) {
            if (!f.init || !f.type.type || s->isUnion || f.type.isRef) continue;
            if (f.type.type->isString()) {
                diag_.error(f.init->loc, "string fields can't have a default value yet; they start empty");
                continue;
            }
            if (f.type.type->isDynArray() || f.type.type->isHashTable()) {
                diag_.error(f.init->loc, f.type.type->name + " fields can't have a default value; they start empty");
                continue;
            }
            if (f.type.type->isStruct() || f.type.type->isArray()) { // e.g. "vec2 scale = { 1.0, 1.0 };"
                const std::string what = "default value of '" + s->name + "." + f.name + "'";
                if (needsDrop(f.type.type))
                    diag_.error(f.init->loc, "a " + f.type.type->name + " field can't have a default value yet: only plain "
                                             "data can, not anything that owns memory");
                else if (f.init->kind != ExprKind::InitList)
                    diag_.error(f.init->loc, "the " + what + " needs a { ... } list of constants");
                else if (checkInitList(f.init, f.type.type, what))
                    requireConst(*f.init);
                continue;
            }
            checkExpr(f.init);
            if (!coerce(f.init, f.type.type, "default value of '" + s->name + "." + f.name + "'")) continue;
            ConstValue cv;
            evalConstant(*f.init, cv, &diag_);
        }
    }

    for (auto& fn : m.funcs) {
        if (fn->isOperator) continue; // below
        fn->irName = "@" + fn->name;
        // main's command-line arguments belong to the runtime, which passes them by reference, so
        // 'i32 main(array<string> args)' means the same as 'i32 main(array<string> &args)'.
        if (fn->name == "main" && !fn->isExtern && fn->params.size() == 1) {
            TypeRef& t = fn->params[0].type;
            if (!t.isRef && t.elem && t.arrayCount == 0 && t.countEnum.empty() && !t.isHashTable && !t.isAtomic)
                t.isRef = true;
        }
        if (structs_.count(fn->name)) diag_.error(fn->loc, "'" + fn->name + "' is already a struct name");
        if (interfaces_.count(fn->name)) diag_.error(fn->loc, "'" + fn->name + "' is already an interface name");
        if (funcTypes_.count(fn->name)) diag_.error(fn->loc, "'" + fn->name + "' is already a function type name");
        if (claimIrName(fn->name, fn->loc, "function '" + fn->name + "'")) funcs_[fn->name] = fn.get();
        declareFunction(*fn);
    }

    for (auto& fn : m.funcs) {
        if (!fn->isOperator) continue;
        declareOperator(*fn);
        if (!fn->irName.empty()) claimIrName(fn->irName.substr(1), fn->loc, fn->name + " (C name '" + fn->irName.substr(1) + "')");
    }

    // main is the program's entry point, called by the mainCRTStartup that IrGen emits. It takes nothing,
    // or the command-line arguments as an array<string> (args[0] is the program).
    for (auto& fn : m.funcs) {
        if (fn->name != "main" || fn->isExtern) continue;
        bool argsOk = fn->params.empty();
        if (fn->params.size() == 1) {
            const TypeRef& t = fn->params[0].type;
            argsOk = !t.type || (t.isRef && t.type->isDynArray() && t.type->elem && t.type->elem->isString());
        }
        if (!argsOk || (fn->ret.type && fn->ret.type != Type::i32()))
            diag_.error(fn->loc, "main must be declared as 'i32 main()' or 'i32 main(array<string> args)'");
        else if (fn->params.size() == 1) {
            fn->mainTakesArgs = true;
            module_->usesStrings = module_->usesArrays = true;
        }
    }

    // The VIZC runtime (vizrt) functions are available without 'extern',
    // unless the program declares something with the same name.
    struct RuntimeFn {
        const char* name;
        const Type* ret;
        struct P {
            const Type* type;
            const char* name;
            bool isRef = false;
        };
        std::vector<P> params;
    };
    const Type* strings = Type::array(Type::string(), 0, true);
    const RuntimeFn runtimeFns[] = {
        {"exitProcess", Type::voidTy(), {{Type::i32(), "code"}}},
        {"heapAllocations", Type::i32(), {}},
        // --profile: a frame has passed; every non-zero byte of heat_map goes down by one.
        {"vizc_frame", Type::voidTy(), {}},
        {"clear_spikes", Type::voidTy(), {}},
        // The high-resolution performance counter (QueryPerformanceCounter) and its ticks per second.
        {"timer_now", Type::i64(), {}},
        {"timer_ticks_per_second", Type::i64(), {}},
        // Threads: the number of logical processors, a spin-wait hint, giving up the time slice, and sleeping.
        {"cpu_count", Type::i32(), {}},
        {"cpu_pause", Type::voidTy(), {}},
        {"thread_yield", Type::voidTy(), {}},
        {"sleep_ms", Type::voidTy(), {{Type::i32(), "ms"}}},
        // print(s) with one string becomes a call to this. Its name starts with '.', so VIZC code can't name it.
        {".print_str", Type::voidTy(), {{Type::string(), "msg", true}}},
        // a == b, and the methods in kStringCalls. The runtime only reads the strings.
        {".str_same", Type::boolean(), {{Type::string(), "a", true}, {Type::string(), "b", true}}},
        {".str_find", Type::i32(), {{Type::string(), "s", true}, {Type::string(), "text", true}, {Type::i32(), "from"}}},
        {".str_find_char", Type::i32(), {{Type::string(), "s", true}, {Type::u8(), "c"}, {Type::i32(), "from"}}},
        {".str_contains", Type::boolean(), {{Type::string(), "s", true}, {Type::string(), "text", true}}},
        {".str_contains_char", Type::boolean(), {{Type::string(), "s", true}, {Type::u8(), "c"}}},
        {".str_starts_with", Type::boolean(), {{Type::string(), "s", true}, {Type::string(), "prefix", true}}},
        {".str_equals_ignore_case", Type::boolean(), {{Type::string(), "s", true}, {Type::string(), "other", true}}},
        {".str_upper", Type::string(), {{Type::string(), "s", true}}},
        {".str_trim", Type::string(), {{Type::string(), "s", true}}},
        {".str_substring", Type::string(), {{Type::string(), "s", true}, {Type::i32(), "start"}, {Type::i32(), "end"}}},
        {".str_replace", Type::string(),
         {{Type::string(), "s", true}, {Type::string(), "from", true}, {Type::string(), "to", true}}},
        {".str_replace_char", Type::string(), {{Type::string(), "s", true}, {Type::u8(), "from"}, {Type::u8(), "to"}}},
        {".str_split", strings, {{Type::string(), "s", true}, {Type::string(), "separator", true}}},
        {".str_split_char", strings, {{Type::string(), "s", true}, {Type::u8(), "separator"}}},
        {".str_to_i32", Type::i32(), {{Type::string(), "s", true}}},
        {".str_to_i64", Type::i64(), {{Type::string(), "s", true}}},
        {".str_to_f32", Type::f32(), {{Type::string(), "s", true}}},
        {".str_to_f64", Type::f64(), {{Type::string(), "s", true}}},
        // The filesystem (runtime/vizrt_fs_<os>.c). Paths are string& so literals and temporaries work too.
        {"file_open", fileError, {{Type::string(), "path", true}, {openMode, "mode"}, {Type::file(), "f", true}}},
        {"file_size", fileError, {{Type::file(), "f", true}, {Type::i64(), "size", true}}},
        {"file_seek", fileError, {{Type::file(), "f", true}, {seekMode, "mode"}, {Type::i64(), "offset"}}},
        {"file_read", fileError,
         {{Type::file(), "f", true}, {Type::i64(), "length"}, {Type::array(Type::u8(), 0, true), "memory", true},
          {Type::i64(), "bytesRead", true}}},
        {"file_write", fileError, {{Type::file(), "f", true}, {Type::array(Type::u8(), 0, true), "memory", true}}},
        {"file_close", fileError, {{Type::file(), "f", true}}},
        {"file_erase", fileError, {{Type::string(), "path", true}}},
        {"file_exists", fileError,
         {{Type::string(), "path", true}, {Type::boolean(), "exists", true}, {Type::i64(), "size", true},
          {entryType, "type", true}}},
        {"dir_open", fileError, {{Type::string(), "path", true}, {Type::dir(), "folder", true}}},
        {"dir_getnext", fileError,
         {{Type::dir(), "folder", true}, {Type::string(), "name", true}, {entryType, "type", true}}},
        {"dir_close", fileError, {{Type::dir(), "folder", true}}},
        // Named pipes (\\.\pipe\name): a pipe end is a file, so file_write, fprint and file_close work on it too.
        {"pipe_create", fileError, {{Type::string(), "name", true}, {Type::file(), "pipe", true}}},
        {"pipe_accept", fileError, {{Type::file(), "pipe", true}}},
        {"pipe_disconnect", fileError, {{Type::file(), "pipe", true}}},
        {"pipe_connect", fileError, {{Type::string(), "name", true}, {Type::i32(), "ms"}, {Type::file(), "pipe", true}}},
        {"pipe_available", fileError, {{Type::file(), "pipe", true}, {Type::i64(), "bytes", true}}},
        {"pipe_read", fileError,
         {{Type::file(), "pipe", true}, {Type::i64(), "length"}, {Type::array(Type::u8(), 0, true), "memory", true},
          {Type::i64(), "bytesRead", true}}},
        // fprint(f, s) with one string becomes a call to this.
        {".fprint_str", fileError, {{Type::file(), "f", true}, {Type::string(), "text", true}}},
    };
    for (const RuntimeFn& r : runtimeFns) {
        if (irNames_.count(r.name) || structs_.count(r.name) || funcTypes_.count(r.name)) continue;
        bool isGlobal = false;
        for (auto& g : m.globals) isGlobal |= g->name == r.name;
        if (isGlobal) continue;
        auto fn = std::make_unique<FuncDecl>();
        fn->name = r.name;
        fn->irName = r.name[0] == '.' ? std::string("@vizc_") + (r.name + 1) : std::string("@") + r.name;
        fn->ret = typeRefOf(r.ret);
        for (auto& rp : r.params) {
            Param p;
            p.type = typeRefOf(rp.type, {}, rp.isRef);
            p.name = rp.name;
            fn->params.push_back(std::move(p));
        }
        fn->isExtern = true;
        fn->isRuntime = true;
        funcs_[fn->name] = fn.get();
        m.funcs.push_back(std::move(fn));
    }

    if (threadContext_) { // thread_context.current(): a reference to the running thread's context
        auto fn = std::make_unique<FuncDecl>();
        fn->name = "thread_context.current";
        fn->irName = "@vizc_thread_current";
        fn->ret = typeRefOf(&threadContext_->type, {}, true);
        fn->isExtern = true;
        fn->isRuntime = true;
        funcs_[fn->name] = fn.get();
        m.funcs.push_back(std::move(fn));
        module_->usesSync = true;
    }

    for (auto& g : m.globals) {
        resolveType(g->type, "a variable type", false, true);
        // A global can own memory (strings, arrays, hashtables): it's freed with the program, not when main returns.
        if (g->type.type && !g->type.isRef && g->type.type->kind == TypeKind::Thread)
            diag_.error(g->loc, "a thread can't be a global: a local thread is joined when it goes out of scope; use a "
                                "local, or new thread");
        else if (g->type.type && !g->type.isRef && holdsThread(g->type.type))
            diag_.error(g->loc, g->type.type->name + " can't be a global, as it holds a thread: a thread is joined when its "
                                "owner goes out of scope; use a local, or new " + g->type.type->name);
        g->sym.name = g->name;
        g->sym.type = g->type.type;
        g->sym.isRef = g->type.isRef;
        g->sym.isVolatile = g->type.isVolatile;
        g->sym.storage = VarSymbol::Storage::Global;
        g->sym.irName = "@" + g->name;
        if (structs_.count(g->name) || interfaces_.count(g->name) || funcTypes_.count(g->name))
            diag_.error(g->loc, "'" + g->name + "' is already a type name");
        if (claimIrName(g->name, g->loc, "global '" + g->name + "'")) globals_[g->name] = &g->sym;
    }
}

void Sema::declareFunction(FuncDecl& fn) {
    // Anything but a static array can be returned by value; T& returns a reference to an object of any type.
    resolveType(fn.ret, "a return type", true, fn.ret.isRef, true);
    if (fn.ret.type && !fn.ret.isRef && noCopy(fn.ret.type))
        diag_.error(fn.ret.loc, fn.ret.type->name + " can't be copied, so it can't be returned by value; return a "
                                "reference (" + fn.ret.type->name + " &" + fn.name + "(...))");
    for (size_t i = 0; i < fn.params.size(); ++i) {
        auto& p = fn.params[i];
        // Structs and unions can be passed by value ("Point p", a copy) or by reference ("Counter &c").
        resolveType(p.type, "a parameter type", false, p.type.isRef, true);
        if (p.type.type && !p.type.isRef && noCopy(p.type.type))
            diag_.error(p.loc, p.type.type->name + " can't be copied, so it can't be passed by value; pass it by reference "
                               "(" + p.type.type->name + " &" + p.name + ")");
        for (size_t j = 0; j < i; ++j)
            if (fn.params[j].name == p.name) diag_.error(p.loc, "duplicate parameter '" + p.name + "'");
    }
    checkByValueParams(fn);
}

// vec3 operator+(vec3 &a, vec3 &b) { ... };  Operators on structs are functions found by their operands' types, so
// one operator can be declared many times. The C name is spelled from them: operator_add_vec3_vec3.
void Sema::declareOperator(FuncDecl& fn) {
    static const std::map<std::string, const char*> words = {
        {"+", "add"}, {"-", "sub"}, {"*", "mul"}, {"/", "div"}, {"%", "mod"}, {"&", "and"}, {"|", "or"}, {"^", "xor"}, {"~", "not"},
        {"<<", "shl"}, {">>", "shr"}, {"==", "eq"}, {"!=", "ne"}, {"<", "lt"}, {">", "gt"}, {"<=", "le"}, {">=", "ge"}, {"[]", "index"}};
    declareFunction(fn);
    std::string op = fn.name.substr(8), word = words.at(op);
    size_t n = fn.params.size();
    bool unary = n == 1 && (op == "-" || op == "~");
    if (!unary && (n != 2 || op == "~")) {
        diag_.error(fn.loc, fn.name + " takes " + (op == "~" ? "one operand" : op == "-" ? "one operand or two" : "two operands") +
                                ", not " + std::to_string(n));
        return;
    }
    if (unary && op == "-") word = "neg";
    bool hasStruct = false;
    std::string ir = "@operator_" + word;
    for (auto& p : fn.params) {
        if (!p.type.type) return; // its own error was reported
        hasStruct |= p.type.type->isStruct() && !p.type.type->structDecl->builtin;
        ir += "_";
        for (char c : p.type.type->name) ir += isalnum(static_cast<unsigned char>(c)) ? c : '_';
    }
    if (!hasStruct || (op == "[]" && !fn.params[0].type.type->isStruct())) {
        diag_.error(fn.loc, op == "[]" ? "operator[]'s first parameter must be a struct or union"
                                       : fn.name + " needs a struct or union as an operand; the others' operators are built in");
        return;
    }
    static const std::set<std::string> compares = {"==", "!=", "<", ">", "<=", ">="};
    if (compares.count(op) && fn.ret.type && (fn.ret.type != Type::boolean() || fn.ret.isRef)) {
        diag_.error(fn.ret.loc, fn.name + " must return bool");
        return;
    }
    if (fn.ret.type && fn.ret.type->isVoid()) {
        diag_.error(fn.ret.loc, fn.name + " must return a value");
        return;
    }
    for (FuncDecl* other : operators_[fn.name]) {
        if (other->params.size() != n) continue;
        bool same = true;
        for (size_t i = 0; i < n; ++i) same &= other->params[i].type.type == fn.params[i].type.type;
        if (same) {
            diag_.error(fn.loc, fn.name + " is already declared for these types at line " + std::to_string(other->loc.line));
            return;
        }
    }
    fn.irName = ir;
    operators_[fn.name].push_back(&fn);
}

// If one of the operands (checked already) is a struct, makes e the call of the operator declared for their types, or
// reports that there's none, and returns true. A literal operand adapts (v * 2) when just one operator takes a number
// there. a != b is !(a == b) unless operator!= is declared.
bool Sema::callOperator(ExprPtr& e, const std::string& op, std::vector<ExprPtr*> operands) {
    bool hasStruct = false;
    for (ExprPtr* o : operands) {
        if (!(*o)->type) return false;
        hasStruct |= (*o)->type->isStruct();
    }
    if (!hasStruct) return false;

    auto find = [&](const std::string& name, bool adapt) {
        std::vector<FuncDecl*> found;
        auto it = operators_.find("operator" + name);
        if (it == operators_.end()) return found;
        for (FuncDecl* fn : it->second) {
            bool ok = fn->params.size() == operands.size();
            for (size_t i = 0; ok && i < operands.size(); ++i) {
                const Expr& arg = **operands[i];
                const Type* to = fn->params[i].type.type;
                if (arg.type == to) continue;
                ConstValue cv;
                ok = adapt && !fn->params[i].type.isRef && to->isNumeric() && !to->typedefBase && isLiteral(arg) &&
                     evalConstant(arg, cv, nullptr) &&
                     (to->isFloat() || (arg.type->isInteger() && constFits(cv.i, arg.type, to)));
            }
            if (ok) found.push_back(fn);
        }
        return found;
    };
    SourceLoc loc = e->loc;
    bool negate = false;
    std::vector<FuncDecl*> found = find(op, false);
    if (found.empty()) found = find(op, true);
    if (found.empty() && op == "!=") {
        found = find("==", false);
        if (found.empty()) found = find("==", true);
        negate = true;
    }
    auto spell = [&] {
        auto name = [&](size_t i) { return (*operands[i])->type->name; };
        return op == "[]" ? name(0) + "[" + name(1) + "]" : operands.size() == 1 ? op + name(0) : name(0) + " " + op + " " + name(1);
    };
    if (found.empty()) {
        diag_.error(loc, "no operator" + op + " is declared for " + spell() + "; declare one outside the struct, as in RET operator" +
                             op + "(" + (*operands[0])->type->name + " a" +
                             (operands.size() > 1 ? ", " + (*operands[1])->type->name + " b" : "") + ") { ... };");
        return true;
    }
    if (found.size() > 1) {
        diag_.error(loc, "more than one operator" + op + " could take the literal in " + spell() + "; cast it to the type you mean");
        return true;
    }
    FuncDecl& fn = *found[0];
    auto call = std::make_unique<CallExpr>(loc, fn.name);
    for (size_t i = 0; i < operands.size(); ++i) {
        ExprPtr arg = std::move(*operands[i]);
        const Param& p = fn.params[i];
        std::string what = "operand " + std::to_string(i + 1) + " of " + fn.name;
        bool ok = true;
        if (!p.type.isRef) ok = coerce(arg, p.type.type, what);
        else if (arg->kind == ExprKind::CompoundTarget) arg->cat = ValueCat::LValue; // x op= v: x itself
        // A reference parameter can take a result, as in (a + b) * c: it's kept until the call returns. So a
        // reference that's returned could outlive it.
        else if (isLValue(*arg) || !(arg->type->isStruct() || arg->type->isString())) ok = bindReference(arg, p.type.type, what);
        else if (fn.ret.isRef) {
            diag_.error(arg->loc, fn.name + " returns a reference, which could be to part of this temporary " + arg->type->name +
                                      "; store it in a variable first");
            ok = false;
        }
        call->args.push_back(std::move(arg));
        if (!ok) { // the expression stays as it was, without a type
            for (size_t k = 0; k <= i; ++k) *operands[k] = std::move(call->args[k]);
            return true;
        }
    }
    call->fn = &fn;
    call->type = fn.ret.type;
    call->cat = category(*call);
    e = std::move(call);
    if (negate) {
        auto no = std::make_unique<UnaryExpr>(loc, Tok::Bang, std::move(e));
        no->type = Type::boolean();
        e = std::move(no);
    }
    return true;
}

// struct Circle : Shape, Named { ... };  Each listed name must be an interface, and the struct must have every one of
// its methods with exactly the same signature (VIZC has no implicit conversions, so neither do interfaces). One method
// can satisfy several interfaces; two listed interfaces can't want different signatures under one name.
void Sema::checkInterfaces(Module& m) {
    auto sigText = [](const FuncDecl& fn) {
        auto spell = [](const TypeRef& t) { return (t.isVolatile ? "volatile " : "") + (t.type ? t.type->name : t.name) + (t.isRef ? " &" : ""); };
        std::string s = spell(fn.ret) + " " + fn.name + "(";
        for (size_t i = 0; i < fn.params.size(); ++i)
            s += (i ? ", " : "") + spell(fn.params[i].type) + (fn.params[i].type.isRef ? "" : " ") + fn.params[i].name;
        return s + ")";
    };
    auto sameType = [](const TypeRef& a, const TypeRef& b) { return a.type == b.type && a.isRef == b.isRef && a.isVolatile == b.isVolatile; };
    for (auto& s : m.structs) {
        for (auto& ref : s->implements) {
            auto it = interfaces_.find(ref.name);
            if (it == interfaces_.end()) {
                diag_.error(ref.loc, structs_.count(ref.name)
                                         ? "'" + ref.name + "' is a struct; a struct can only list interfaces after ':' "
                                               "(VIZC has no inheritance)"
                                         : "unknown interface '" + ref.name + "'");
                continue;
            }
            StructDecl* in = it->second;
            if (std::find(s->interfaces.begin(), s->interfaces.end(), in) != s->interfaces.end()) {
                diag_.error(ref.loc, "'" + s->name + "' lists interface '" + in->name + "' twice");
                continue;
            }
            s->interfaces.push_back(in);
            for (auto& want : in->methods) {
                if (!want->ret.type) continue; // its own error was reported
                FuncDecl* have = s->findMethod(want->name);
                if (!have) {
                    diag_.error(ref.loc, "'" + s->name + "' doesn't implement " + in->name + "." + want->name +
                                             ": add the method " + sigText(*want));
                    continue;
                }
                bool same = have->ret.type && sameType(have->ret, want->ret) && have->params.size() == want->params.size();
                for (size_t i = 0; same && i < want->params.size(); ++i)
                    same = sameType(have->params[i].type, want->params[i].type);
                if (!same)
                    diag_.error(have->loc, "'" + s->name + "." + want->name + "' doesn't match " + in->name + "." +
                                               want->name + ": expected " + sigText(*want) + ", found " + sigText(*have));
            }
        }
    }
}

bool Sema::bindInterface(ExprPtr& e, const Type* iface, const std::string& context) {
    if (!e->type || !iface) return false;
    if (e->kind == ExprKind::NullPtr) { // s := nullptr; empties it
        e->type = iface;
        return true;
    }
    if (e->type == iface) return true; // another Shape: a copy, referring to the same object
    if (e->type->isInterface()) {
        diag_.error(e->loc, "cannot convert " + e->type->name + " to " + iface->name + " in " + context +
                                "; bind a reference to the struct first (MyStruct &x := s;), then convert that");
        return false;
    }
    const StructDecl* in = iface->structDecl;
    if (!e->type->isStruct() || e->type->structDecl->builtin) {
        diag_.error(e->loc, context + " is a " + iface->name + " and can refer to a struct that implements it, not to " +
                                e->type->name);
        return false;
    }
    const StructDecl* sd = e->type->structDecl;
    if (std::find(sd->interfaces.begin(), sd->interfaces.end(), in) == sd->interfaces.end()) {
        diag_.error(e->loc, "'" + sd->name + "' doesn't implement " + in->name + ", so it can't be " + context +
                                "; list it in the struct's declaration: struct " + sd->name + " : " + in->name + " { ... };");
        return false;
    }
    if (!isLValue(*e)) {
        diag_.error(e->loc, context + " must refer to a variable, field, element or new object, not a temporary value");
        return false;
    }
    checkOutlives(*e, context);
    seeType(e->type); // the vtable starts with the struct's reflect_type
    module_->usesReflection = module_->usesStrings = module_->usesArrays = true;
    std::pair<const StructDecl*, const StructDecl*> vt{sd, in};
    if (std::find(module_->vtables.begin(), module_->vtables.end(), vt) == module_->vtables.end())
        module_->vtables.push_back(vt);
    SourceLoc loc = e->loc;
    auto conv = std::make_unique<IfaceExpr>(loc, std::move(e), iface);
    conv->impl = sd;
    e = std::move(conv);
    return true;
}

// A struct passed to or returned from a C function by value is copied byte for byte, so it must be plain data:
// C can't copy or free what a VIZC string or array owns. (A VIZC function gets its own copy, and frees it.)
void Sema::checkByValueParams(FuncDecl& fn) {
    if (!fn.isExtern) return;
    const Type* rt = fn.ret.type;
    if (rt && !fn.ret.isRef && needsDrop(rt))
        diag_.error(fn.ret.loc, "extern '" + fn.name + "' can't return " + rt->name + " by value: it holds memory VIZC "
                                "owns (a string or array), which C can't make or free; only plain-data structs can come "
                                "back from C");
    for (auto& p : fn.params) {
        const Type* t = p.type.type;
        if (!t || p.type.isRef || !t->isStruct() || !needsDrop(t)) continue;
        diag_.error(p.loc, "extern '" + fn.name + "' can't take " + t->name + " by value: it holds memory VIZC owns "
                           "(a string or array), which C can't copy or free; pass plain-data structs by value, or this one "
                           "by reference (" + t->name + " &" + p.name + ")");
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
            if (f.type.isRef) continue; // a reference field is only an address: Node &next; is fine
            const Type* ft = f.type.type;
            while (ft && ft->isArray()) ft = ft->elem; // array<S,N> contains S too
            if (ft && ft->isStruct() && !visit(ft->structDecl)) {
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

// A global starts with its value already in the program's data, and so does a struct with its fields' defaults, so every
// part of them must be a constant.
void Sema::requireConst(const Expr& x) {
    if (x.kind == ExprKind::InitList) {
        auto& l = static_cast<const InitListExpr&>(x);
        if (l.type && l.type->isStruct() && l.type->structDecl->isUnion && !l.items.empty()) {
            diag_.error(l.loc, "a global union starts zeroed and can't be given values with { ... }; use {} "
                               "and set a field in code");
            return;
        }
        for (auto& item : l.items) requireConst(*item);
        return;
    }
    if (x.kind == ExprKind::StringLit) return;
    if (x.kind == ExprKind::Lambda) {
        auto& l = static_cast<const LambdaExpr&>(x);
        if (!l.captures.empty())
            diag_.error(l.loc, "a global's lambda can't capture anything; it can use other globals directly");
        return;
    }
    if (x.type && (x.type->isString() || x.type->isFunction())) {
        diag_.error(x.loc, x.type->isString() ? "a global string must start with a literal, as in \"text\"; set it in "
                                                "code for anything else"
                                              : "a global function value must start with a lambda");
        return;
    }
    ConstValue cv;
    evalConstant(x, cv, &diag_);
}

void Sema::checkGlobal(GlobalVarDecl& g) {
    if (g.init && g.initIsBind && !g.type.isRef) {
        diag_.error(g.init->loc, "':=' binds references, and '" + g.name + "' is not a reference; use '='");
        return;
    }
    if (g.type.isRef) {
        // A global reference must refer to something whose address is fixed: another global, or a constant address.
        if (!g.init) return; // starts empty
        if (!g.initIsBind) {
            diag_.error(g.init->loc, "bind reference '" + g.name + "' with ':=', not '='");
            return;
        }
        if (g.init->kind == ExprKind::Cast) { // u8 &border := cast<rawptr>(0xD020);
            checkExpr(g.init);
            ConstValue cv;
            if (g.init->type && g.init->type->isRawPtr() && !g.init->type->typedefBase && evalConstant(*g.init, cv, &diag_)) return;
        }
        auto* v = g.init->kind == ExprKind::VarRef ? static_cast<VarRefExpr*>(g.init.get()) : nullptr;
        auto it = v ? globals_.find(v->name) : globals_.end();
        if (it == globals_.end()) {
            diag_.error(g.init->loc, "global reference '" + g.name + "' must refer to a global variable (or a constant address, cast<rawptr>(0x...))");
            return;
        }
        v->sym = it->second;
        v->type = it->second->type;
        if (v->sym->isVolatile && !g.type.isVolatile)
            diag_.error(g.init->loc, "'" + v->name + "' is volatile, so the reference must be too: volatile " + g.type.name + " &" + g.name);
        if (g.type.type && v->type != g.type.type)
            diag_.error(g.init->loc, "reference of type " + g.type.type->name + "& can't refer to '" + v->name +
                                         "' of type " + v->type->name);
        return;
    }
    if (!g.init || !g.type.type) return;
    const Type* t = g.type.type;
    if (t->isHashTable()) {
        diag_.error(g.init->loc, "a global hashtable starts empty; insert its items in code");
        return;
    }
    if (t->isArray() || t->isStruct() || t->isDynArray()) {
        // A global array or struct is initialised with a { ... } list of constants.
        if (g.init->kind != ExprKind::InitList) {
            diag_.error(g.init->loc, std::string("a global ") + (t->isStruct() ? "struct" : "array") +
                                         " needs a { ... } list of constants as its initialiser");
            return;
        }
        if (checkInitList(g.init, t, "'" + g.name + "'")) requireConst(*g.init);
        return;
    }
    if (g.init->kind == ExprKind::Lambda) {
        if (storeLambda(g.init, t, "'" + g.name + "'")) requireConst(*g.init);
        return;
    }
    checkExpr(g.init);
    if (coerce(g.init, t, "initialiser of '" + g.name + "'")) requireConst(*g.init);
}

void Sema::checkFunction(FuncDecl& fn, std::vector<Capture>* captures) {
    curFn_ = &fn;
    afterReturn_ = false;
    warnedUnreachable_ = false;
    localNameCounts_.clear();
    localNameCounts_["this"] = 1;
    localNameCounts_["env"] = 1; // a lambda's capture block parameter
    scopes_.clear();
    scopes_.emplace_back();
    if (captures)
        for (auto& c : *captures)
            if (c.value) scopes_.back()[c.name] = &c.sym;
    for (auto& p : fn.params) {
        if (captures && scopes_.back().count(p.name))
            diag_.error(p.loc, "parameter '" + p.name + "' has the same name as a captured variable");
        p.sym.name = p.name;
        p.sym.type = p.type.type;
        p.sym.isRef = p.type.isRef;
        p.sym.isVolatile = p.type.isVolatile;
        p.sym.storage = VarSymbol::Storage::Param;
        p.sym.irName = uniqueLocalName(p.name);
        scopes_.back()[p.name] = &p.sym;
    }
    checkBlock(*fn.body, false);
    if (fn.ret.type && !fn.ret.type->isVoid() && !afterReturn_) {
        if (fn.isLambda)
            diag_.error(fn.body->loc, "lambda must end with a return statement (its function type returns " +
                                          fn.ret.type->name + ")");
        else
            diag_.error(fn.loc, "function '" + fn.name + "' must end with a return statement");
    }
    scopes_.clear();
    curFn_ = nullptr;
}

std::string Sema::uniqueLocalName(const std::string& name) {
    int n = localNameCounts_[name]++;
    if (n == 0 && name == "entry") n = localNameCounts_[name]++; // %entry is every function's first block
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
        diag_.warning(s.loc, std::string("unreachable code after ") + stopWord_);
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
            if (!d.init) {
                // "T &r;" starts empty (its pointer is 0); test it with r.valid and bind it later with ':='.
            } else if (!d.initIsBind)
                diag_.error(d.init->loc, "bind reference '" + d.name + "' with ':=', not '='");
            else {
                checkExpr(d.init);
                if (typeOk && bindReference(d.init, d.type.type, "reference '" + d.name + "'", d.type.isVolatile))
                    checkOutlives(*d.init, "reference '" + d.name + "'");
            }
        } else if (d.init && d.initIsBind && typeOk && (d.type.type->isPointer() || d.type.type->isRawPtr())) {
            checkExpr(d.init); // pointer p := object; rawptr p := object;
            if (bindPointer(d.init, d.type.type->name + " '" + d.name + "'", d.type.type->isRawPtr(), d.type.type))
                checkOutlives(*d.init, d.type.type->name + " '" + d.name + "'");
        } else if (d.init && d.initIsBind && typeOk && d.type.type->isInterface()) {
            checkExpr(d.init); // Shape s := circle;
            bindInterface(d.init, d.type.type, d.type.type->name + " '" + d.name + "'");
        } else if (d.init && typeOk && d.type.type->isInterface() && d.init->kind != ExprKind::InitList &&
                   d.init->kind != ExprKind::Lambda && (checkExpr(d.init), d.init->type && d.init->type->isStruct())) {
            diag_.error(d.init->loc, "an interface value refers to its object rather than copying it, so bind it with "
                                     "':=': " + d.type.type->name + " " + d.name + " := ...;");
        } else if (d.init && d.initIsBind) {
            diag_.error(d.init->loc, "':=' binds references and pointers, and '" + d.name + "' is not one; use '='");
        } else if (d.init && d.init->kind == ExprKind::InitList) {
            if (typeOk) checkInitList(d.init, d.type.type, "'" + d.name + "'");
        } else if (d.init && d.init->kind == ExprKind::Lambda) {
            if (typeOk) storeLambda(d.init, d.type.type, "'" + d.name + "'");
        } else if (d.init) {
            if (!(typeOk && d.type.type->isInterface())) checkExpr(d.init); // an interface's was checked above
            if (typeOk) coerce(d.init, d.type.type, "initialiser of '" + d.name + "'");
        }
        d.sym.name = d.name;
        d.sym.isRef = d.type.isRef;
        d.sym.isVolatile = d.type.isVolatile;
        d.sym.type = typeOk ? d.type.type : Type::i32();
        d.sym.storage = VarSymbol::Storage::Local;
        d.sym.irName = uniqueLocalName(d.name);
        scopes_.back()[d.name] = &d.sym; // declared after the initialiser, so "i32 x = x;" is an error
        break;
    }
    case StmtKind::Assign: {
        auto& a = static_cast<AssignStmt&>(s);
        checkExpr(a.target);
        if (!a.isBind && a.target->type && a.target->cat == ValueCat::ReadOnly) {
            diag_.error(a.loc, "reflection data is read-only and can't be assigned to");
            break;
        }
        if (!a.isBind && volatileCopy(*a.target, "the left side of '='")) break;
        if (a.value->kind == ExprKind::Lambda && !a.isBind) {
            if (!a.target->type) break;
            if (!isLValue(*a.target)) {
                diag_.error(a.loc, "left side of '=' is not assignable");
                break;
            }
            storeLambda(a.value, a.target->type, "the left side");
            break;
        }
        if (a.value->kind == ExprKind::InitList && !a.isBind) {
            if (!a.target->type) break;
            if (!isLValue(*a.target)) {
                diag_.error(a.loc, "left side of '=' is not assignable");
                break;
            }
            checkInitList(a.value, a.target->type, "the left side");
            break;
        }
        if (a.compound.empty()) checkExpr(a.value); // a compound value is checked once the target is known good
        if (!a.target->type) break;
        if (a.isBind && (a.target->type->isPointer() || a.target->type->isRawPtr()) && isLValue(*a.target) &&
            !isRefField(*a.target) && // (a T& field whose T is one of these: re-pointed below)
            !(a.target->kind == ExprKind::VarRef && static_cast<VarRefExpr&>(*a.target).sym &&
              static_cast<VarRefExpr&>(*a.target).sym->isRef)) {
            // p := object; points p at it (a pointer or rawptr field or element too)
            if (bindPointer(a.value, "the " + a.target->type->name, a.target->type->isRawPtr(), a.target->type))
                checkOutlives(*a.value, "the " + a.target->type->name);
            break;
        }
        if (a.isBind && a.target->type->isInterface() && !isRefField(*a.target) && isLValue(*a.target) &&
            !(a.target->kind == ExprKind::VarRef && static_cast<VarRefExpr&>(*a.target).sym &&
              static_cast<VarRefExpr&>(*a.target).sym->isRef)) {
            bindInterface(a.value, a.target->type, "the " + a.target->type->name); // s := object; (a field or element too)
            break;
        }
        if (!a.isBind && a.compound.empty() && a.target->type->isInterface() && a.value->type && a.value->type->isStruct()) {
            diag_.error(a.loc, "an interface value refers to its object rather than copying it, so bind it with ':=': "
                               "s := object;");
            break;
        }
        if (a.isBind && isRefField(*a.target)) { // node.next := other; re-points a reference field
            if (static_cast<MemberExpr&>(*a.target).object->cat == ValueCat::ReadOnly) {
                diag_.error(a.loc, "field '" + static_cast<MemberExpr&>(*a.target).member +
                                       "' is part of read-only data built by the compiler and can't be re-pointed");
                break;
            }
            std::string what = "field '" + static_cast<MemberExpr&>(*a.target).member + "'";
            if (bindReference(a.value, a.target->type, what, isVolatile(*a.target))) checkOutlives(*a.value, what);
            break;
        }
        if (a.isBind) {
            // ref := object; re-points a reference variable.
            auto* v = a.target->kind == ExprKind::VarRef ? static_cast<VarRefExpr*>(a.target.get()) : nullptr;
            if (!v || !v->sym || !v->sym->isRef) {
                diag_.error(a.loc, "':=' re-points a reference, and the left side is not a reference variable; use '='");
                break;
            }
            if (bindReference(a.value, a.target->type, "reference '" + v->name + "'", v->sym->isVolatile))
                checkOutlives(*a.value, "reference '" + v->name + "'");
            break;
        }
        if (!isLValue(*a.target)) {
            diag_.error(a.loc, "left side of '" + (a.compound.empty() ? std::string("=") : a.compound) + "' is not assignable");
            break;
        }
        if (a.target->kind == ExprKind::This) {
            diag_.error(a.loc, "cannot assign to 'this'");
            break;
        }
        if (!a.compound.empty()) { // x op= v: check "<x> op v", where <x> has x's type
            compoundTarget_ = a.target->type;
            checkExpr(a.value);
            compoundTarget_ = nullptr;
            if (!a.value->type) break;
        }
        coerce(a.value, a.target->type, a.compound.empty() ? std::string("assignment") : "'" + a.compound + "'");
        break;
    }
    case StmtKind::Lock: { // lock (m) { ... };
        auto& l = static_cast<LockStmt&>(s);
        checkExpr(l.mutex);
        if (l.mutex->type && l.mutex->type->kind != TypeKind::Mutex)
            diag_.error(l.mutex->loc, "lock (...) takes a mutex, not " + l.mutex->type->name);
        else if (l.mutex->type && !isLValue(*l.mutex))
            diag_.error(l.mutex->loc, "lock (...) needs a mutex variable, field, element or reference");
        module_->usesSync = true;
        checkBlock(*l.body, true);
        break;
    }
    case StmtKind::Delete: { // delete r; delete node.next; delete p;
        auto& d = static_cast<DeleteStmt&>(s);
        checkExpr(d.target);
        if (!d.target->type) break;
        const Expr& t = *d.target;
        bool refVar = t.kind == ExprKind::VarRef && static_cast<const VarRefExpr&>(t).sym &&
                      static_cast<const VarRefExpr&>(t).sym->isRef &&
                      static_cast<const VarRefExpr&>(t).sym->storage != VarSymbol::Storage::Capture;
        bool pointerVar = (t.type->isPointer() || t.type->isInterface()) && isLValue(t) && t.cat != ValueCat::ReadOnly && !refVar;
        if (isRefField(t) && static_cast<const MemberExpr&>(t).object->cat == ValueCat::ReadOnly) {
            diag_.error(t.loc, "delete can't take a field of read-only data built by the compiler");
            break;
        }
        if (!refVar && !isRefField(t) && !pointerVar) {
            diag_.error(t.loc, "delete takes a reference variable, a reference field or a pointer (made with new), which "
                               "it empties; bind anything else to one first, as in T &r := ...; delete r;");
            break;
        }
        if (pointerVar && t.type->isPointer()) module_->usesReflection = module_->usesStrings = module_->usesArrays = true;
        module_->usesNew = true;
        break;
    }
    case StmtKind::Return: {
        auto& r = static_cast<ReturnStmt&>(s);
        const Type* rt = curFn_->ret.type;
        if (r.value && curFn_->ret.isRef) { // return x; from a T& function: a reference to x
            if (r.value->kind == ExprKind::InitList) {
                diag_.error(r.value->loc, "a reference can't refer to a { ... } list; return an object (new T { ... })");
            } else {
                checkExpr(r.value);
                if (rt && bindReference(r.value, rt, "the returned reference")) {
                    checkOutlives(*r.value, "the returned reference");
                    // A local (or a by-value parameter, or part of one) is freed when the function returns.
                    const Expr* base = r.value.get();
                    while (base->kind == ExprKind::Member || base->kind == ExprKind::Index) {
                        if (base->kind == ExprKind::Member) {
                            auto& m = static_cast<const MemberExpr&>(*base);
                            if (m.object->type && m.object->type->isStruct() && m.arrayProp < 0 &&
                                m.object->type->structDecl->fields[m.fieldIndex].type.isRef)
                                break; // through a reference field: what it refers to lives elsewhere
                            base = m.object.get();
                        } else {
                            base = static_cast<const IndexExpr&>(*base).object.get();
                        }
                    }
                    if (base->kind == ExprKind::VarRef) {
                        const VarSymbol* sym = static_cast<const VarRefExpr&>(*base).sym;
                        if (sym && !sym->isRef && sym->storage != VarSymbol::Storage::Global)
                            diag_.error(r.value->loc, "'" + curFn_->name + "' would return a reference to '" + sym->name +
                                                          "', which is freed when the function returns; return a reference "
                                                          "to a global, a field of this, a reference's object or a new object");
                    }
                }
            }
        } else if (r.value && r.value->kind == ExprKind::InitList && rt && (rt->isStruct() || rt->isDynArray())) {
            checkInitList(r.value, rt, "the return value"); // return { x, y };
        } else if (r.value && r.value->kind == ExprKind::Lambda && rt && rt->isFunction()) {
            storeLambda(r.value, rt, "the return value"); // return [x] (i32 y) { ... };
        } else if (r.value) {
            checkExpr(r.value);
            if (rt && rt->isVoid())
                diag_.error(r.loc, "void function '" + curFn_->name + "' cannot return a value");
            else if (rt)
                coerce(r.value, rt, "return value");
        } else if (rt && !rt->isVoid()) {
            diag_.error(r.loc, "function '" + curFn_->name + "' must return a value of type " + rt->name);
        }
        afterReturn_ = true;
        stopWord_ = "return";
        break;
    }
    case StmtKind::Break: {
        if (breakTargets_.empty()) diag_.error(s.loc, "break outside a loop or switch");
        else breakTargets_.back().broken = true;
        afterReturn_ = true;
        stopWord_ = "break";
        break;
    }
    case StmtKind::Continue: {
        bool inLoop = false;
        for (auto& t : breakTargets_) inLoop = inLoop || t.isLoop;
        if (!inLoop) diag_.error(s.loc, "continue outside a loop");
        afterReturn_ = true; // the next pass, not the code after it (nor after a switch it's in)
        stopWord_ = "continue";
        break;
    }
    case StmtKind::Switch: checkSwitch(static_cast<SwitchStmt&>(s)); break;
    case StmtKind::If: {
        auto& is = static_cast<IfStmt&>(s);
        // The if statement returns on every path only if every branch returns and there is an else.
        bool before = afterReturn_, all = is.elseBody != nullptr;
        for (auto& br : is.branches) {
            checkExpr(br.cond);
            if (br.cond->type && !br.cond->type->isBool())
                diag_.error(br.cond->loc, "a condition must be a bool, not " + br.cond->type->name +
                                              "; compare it, e.g. (x != 0)");
            afterReturn_ = false;
            checkBlock(*br.body, true);
            all = all && afterReturn_;
        }
        if (is.elseBody) {
            afterReturn_ = false;
            checkBlock(*is.elseBody, true);
            all = all && afterReturn_;
        }
        afterReturn_ = before || all;
        break;
    }
    case StmtKind::Iterate: {
        auto& it = static_cast<IterateStmt&>(s);
        checkExpr(it.array);
        const Type* at = it.array->type;
        const Type* elem = Type::i32();
        if (at && !at->isArray() && !at->isGrowable() && !at->isHashTable())
            diag_.error(it.array->loc, "iterate needs an array, a string or a hashtable, not " + at->name);
        else if (at && !isLValue(*it.array) && !isResultPart(*it.array))
            diag_.error(it.array->loc, "iterate needs an array variable, field or element; store this array in a variable first");
        else if (at) {
            elem = at->elem;
            if (isVolatile(*it.array))
                diag_.error(it.array->loc, "iterate can't go through a volatile array; use countup and index it");
            if (noCopy(elem) && !it.itemIsRef && !it.callback)
                diag_.error(it.itemLoc, elem->name + " can't be copied; iterate by reference: iterate<" + it.indexName +
                                            ", " + it.itemName + "&>");
            if (elem->isStruct() && elem->structDecl->builtin && !it.itemIsRef && !it.callback)
                diag_.error(it.itemLoc, elem->name + " is read-only reflection data; iterate by reference: iterate<" +
                                            it.indexName + ", " + it.itemName + "&>");
            if (at->isArray() && at->count > 0x7fffffffull)
                diag_.error(it.array->loc, "array is too big to iterate: its index is an i32");
        }
        if (it.callback) {
            // iterate arr fn;  becomes  iterate<.index, .item&> arr { fn(.index, .item); };
            // fn must take (i32 index, T item or T &item), where T is the element type: the same order as
            // the block form, iterate<index, item>.
            it.indexName = ".index";
            it.itemName = ".item";
            it.itemIsRef = true;
            checkExpr(it.callback);
            const Type* ft = it.callback->type;
            bool ok = false;
            if (ft && !ft->isFunction())
                diag_.error(it.callback->loc, "iterate calls a function value, and this is " + ft->name +
                                                  "; declare one with 'function void Visit(i32 index, T &item);'");
            else if (ft && !isLValue(*it.callback))
                diag_.error(it.callback->loc, "iterate needs a function value stored in a variable or field");
            else if (ft && at && (at->isArray() || at->isGrowable() || at->isHashTable())) {
                const FuncDecl& sig = ft->funcDecl->sig;
                ok = sig.params.size() == 2 && sig.params[0].type.type == Type::i32() && !sig.params[0].type.isRef &&
                     sig.params[1].type.type == elem;
                if (!ok) {
                    std::string got;
                    for (size_t i = 0; i < sig.params.size(); ++i)
                        got += (i ? ", " : "") + (sig.params[i].type.type ? sig.params[i].type.type->name : sig.params[i].type.name) +
                               (sig.params[i].type.isRef ? " &" : "");
                    diag_.error(it.callback->loc, "iterate calls '" + ft->name + "' with (i32 index, " + elem->name + " &item) "
                                "or (i32 index, " + elem->name + " item), the same order as iterate<index, item>, but it takes (" + got + ")");
                }
            }
            if (ok) {
                auto call = std::make_unique<MethodCallExpr>(it.callback->loc, std::move(it.callback), "");
                SourceLoc l = call->loc;
                call->args.push_back(std::make_unique<VarRefExpr>(l, it.indexName));
                call->args.push_back(std::make_unique<VarRefExpr>(l, it.itemName));
                it.body->stmts.push_back(std::make_unique<ExprStmt>(l, std::move(call)));
            }
        }
        if (it.indexName == it.itemName)
            diag_.error(it.itemLoc, "the index and the item need different names, both are '" + it.itemName + "'");
        // index and item live in the loop's own scope, together with the body's declarations.
        scopes_.emplace_back();
        it.indexSym.name = it.indexName;
        it.indexSym.type = Type::i32();
        it.indexSym.storage = VarSymbol::Storage::Local;
        it.indexSym.irName = uniqueLocalName(it.indexName);
        scopes_.back()[it.indexName] = &it.indexSym;
        it.itemSym.name = it.itemName;
        it.itemSym.type = elem;
        it.itemSym.isRef = it.itemIsRef;
        it.itemSym.storage = VarSymbol::Storage::Local;
        it.itemSym.irName = uniqueLocalName(it.itemName);
        if (it.indexName != it.itemName) scopes_.back()[it.itemName] = &it.itemSym;
        bool before = afterReturn_;
        afterReturn_ = false;
        breakTargets_.push_back({false, true});
        checkBlock(*it.body, false);
        breakTargets_.pop_back();
        afterReturn_ = before; // the body may run zero times
        scopes_.pop_back();
        break;
    }
    case StmtKind::Loop: {
        auto& lp = static_cast<LoopStmt&>(s);
        std::string word = lp.down ? "countdown" : "countup";
        // countup<T i>: the index is a T, and the bounds and step must be too. Otherwise it takes the type of whichever
        // bound or step isn't a literal (literals adapt); all literals: i32.
        std::string names[3] = {word + " start", word + " end", word + " step"};
        const Type* t = nullptr;
        bool typed = true;
        if (lp.hasIndexType) {
            if (!resolveType(lp.indexType, "a loop index's type", false, true)) typed = false;
            else if (lp.indexType.isRef || !lp.indexType.type->isInteger()) {
                diag_.error(lp.indexType.loc, word + "'s index must be an integer, not " + lp.indexType.type->name +
                                                  (lp.indexType.isRef ? "&" : ""));
                typed = false;
            } else t = lp.indexType.type;
        }
        for (ExprPtr* p : {&lp.first, &lp.last, &lp.step}) {
            if (!*p) continue;
            checkExpr(*p);
            if (!(*p)->type) typed = false;
            else if (!t && !isLiteral(**p)) t = (*p)->type;
        }
        if (!t) t = Type::i32();
        if (typed && !t->isInteger()) {
            diag_.error(lp.first->loc, word + " bounds must be integers, not " + t->name);
            typed = false;
        }
        ConstValue cv;
        bool constStep = typed && lp.step && isLiteral(*lp.step) && evalConstant(*lp.step, cv, nullptr) && !cv.isFloat;
        if (constStep && lp.down) {
            // countdown's constant step is negative; keep its size, so it also works with unsigned indexes.
            if (cv.i >= 0) {
                diag_.error(lp.step->loc, "countdown step must be below 0, as in step -2");
            } else {
                SourceLoc l = lp.step->loc;
                auto size = std::make_unique<IntLitExpr>(l, static_cast<int64_t>(0ull - static_cast<uint64_t>(cv.i)));
                size->isU64Bits = size->value < 0; // the size of INT64_MIN
                lp.step = std::move(size);
                checkExpr(lp.step);
            }
            lp.stepChecked = true;
        } else if (constStep) {
            bool positive = t->isSigned ? cv.i > 0 : cv.i != 0;
            if (!positive) diag_.error(lp.step->loc, "countup step must be above 0");
            lp.stepChecked = true;
        } else if (!lp.step) {
            lp.stepChecked = true; // the default step, 1 or -1
        } else if (typed && lp.down && !t->isSigned) {
            diag_.error(lp.step->loc, "countdown step must be below 0, and a " + t->name +
                                          " can't be; use a constant such as step -2");
            typed = false;
        }
        if (typed) {
            ExprPtr* parts[3] = {&lp.first, &lp.last, &lp.step};
            for (int i = 0; i < 3; ++i)
                if (*parts[i]) coerce(*parts[i], t, names[i]);
        }
        scopes_.emplace_back();
        lp.indexSym.name = lp.indexName;
        lp.indexSym.type = t;
        lp.indexSym.storage = VarSymbol::Storage::Local;
        lp.indexSym.irName = uniqueLocalName(lp.indexName);
        scopes_.back()[lp.indexName] = &lp.indexSym;
        bool before = afterReturn_;
        afterReturn_ = false;
        breakTargets_.push_back({false, true});
        checkBlock(*lp.body, false);
        breakTargets_.pop_back();
        afterReturn_ = before; // the body may run zero times
        scopes_.pop_back();
        break;
    }
    case StmtKind::While: {
        auto& w = static_cast<WhileStmt&>(s);
        checkExpr(w.cond);
        if (w.cond->type && !w.cond->type->isBool())
            diag_.error(w.cond->loc, "a condition must be a bool, not " + w.cond->type->name + "; compare it, e.g. (x != 0)");
        bool before = afterReturn_;
        afterReturn_ = false;
        breakTargets_.push_back({false, true});
        checkBlock(*w.body, true);
        breakTargets_.pop_back();
        afterReturn_ = before; // the body may run zero times
        break;
    }
    case StmtKind::Expr: {
        auto& e = static_cast<ExprStmt&>(s);
        checkExpr(e.expr);
        if (e.expr->kind == ExprKind::New) {
            diag_.error(e.loc, "the object made by new would be lost; bind it to a reference or pointer with :=");
            break;
        }
        bool isPrint = e.expr->kind == ExprKind::Format && !static_cast<FormatExpr&>(*e.expr).toString;
        if (e.expr->kind != ExprKind::Call && e.expr->kind != ExprKind::MethodCall && !isPrint)
            diag_.warning(e.loc, "expression result is unused");
        break;
    }
    }
}

// ---------------------------------------------------------------- threads

// thread_context (a struct the runtime fills in for each thread) and thread_function (the type of a lambda a thread
// runs), for programs that mention threads. A program's own declarations of these names win.
void Sema::addThreadTypes(Module& m) {
    bool haveCtx = false, haveFn = false;
    for (auto& s : m.structs) haveCtx |= s->name == "thread_context";
    for (auto& f : m.funcTypes) haveFn |= f->name == "thread_function";
    if (!haveCtx) { // laid out like the runtime's vizc_thread_ctx
        auto s = std::make_unique<StructDecl>();
        s->name = "thread_context";
        auto field = [&](const char* name, const Type* t) {
            FieldDecl f;
            f.type = typeRefOf(t);
            f.name = name;
            s->fields.push_back(std::move(f));
        };
        field("index", Type::i32());
        field("os_id", Type::u32());
        field("name", Type::string());
        field("user", Type::pointer());
        threadContext_ = s.get();
        m.structs.push_back(std::move(s));
    }
    if (!haveFn) {
        auto f = std::make_unique<FuncTypeDecl>();
        f->name = "thread_function";
        f->sig.name = "thread_function";
        f->sig.ret = typeRefOf(Type::voidTy());
        m.funcTypes.push_back(std::move(f));
    }
}

// The methods of atomic<T>, atomic_flag, mutex, semaphore and thread.
void Sema::checkSyncMethod(ExprPtr& e) {
    auto& c = static_cast<MethodCallExpr&>(*e);
    using SM = MethodCallExpr::SyncMethod;
    const Type* t = c.object->type;
    module_->usesSync = true;
    bool isStart = t->kind == TypeKind::Thread && c.method == "start";
    for (size_t i = 0; i < c.args.size(); ++i)
        if (!(isStart && i == 0) && c.args[i]->kind != ExprKind::InitList) checkExpr(c.args[i]);
    struct M {
        const char* name;
        SM m;
        size_t minArgs, maxArgs;
    };
    static const M atomicMs[] = {{"load", SM::Load, 0, 0},     {"store", SM::Store, 1, 1},
                                 {"exchange", SM::Exchange, 1, 1}, {"compare_exchange", SM::CompareExchange, 2, 2},
                                 {"add", SM::Add, 1, 1},        {"sub", SM::Sub, 1, 1},
                                 {"and", SM::And, 1, 1},        {"or", SM::Or, 1, 1},
                                 {"xor", SM::Xor, 1, 1}};
    static const M flagMs[] = {{"test_and_set", SM::TestAndSet, 0, 0}, {"clear", SM::Clear, 0, 0}, {"test", SM::Test, 0, 0}};
    static const M mutexMs[] = {{"lock", SM::Lock, 0, 0}, {"unlock", SM::Unlock, 0, 0}, {"try_lock", SM::TryLock, 0, 0}};
    static const M semMs[] = {{"signal", SM::Signal, 0, 1}, {"wait", SM::Wait, 0, 1}};
    static const M threadMs[] = {{"start", SM::Start, 1, 2}, {"join", SM::Join, 0, 1}, {"running", SM::Running, 0, 0}};
    const M* first = nullptr;
    size_t n = 0;
    std::string names;
    switch (t->kind) {
    case TypeKind::Atomic: first = atomicMs, n = std::size(atomicMs); break;
    case TypeKind::AtomicFlag: first = flagMs, n = std::size(flagMs); break;
    case TypeKind::Mutex: first = mutexMs, n = std::size(mutexMs); break;
    case TypeKind::Semaphore: first = semMs, n = std::size(semMs); break;
    default: first = threadMs, n = std::size(threadMs); break;
    }
    const M* found = nullptr;
    for (size_t i = 0; i < n; ++i) {
        names += (i ? ", " : "") + std::string(first[i].name) + "()";
        if (c.method == first[i].name) found = &first[i];
    }
    if (!found) {
        diag_.error(c.loc, t->name + " has no method '" + c.method + "'; its methods are " + names);
        return;
    }
    if (c.args.size() < found->minArgs || c.args.size() > found->maxArgs) {
        diag_.error(c.loc, "'." + c.method + "()' expects " +
                               (found->minArgs == found->maxArgs ? std::to_string(found->minArgs)
                                                                 : std::to_string(found->minArgs) + " or " + std::to_string(found->maxArgs)) +
                               " argument(s), got " + std::to_string(c.args.size()));
        return;
    }
    if (!isLValue(*c.object) || c.object->cat == ValueCat::ReadOnly) {
        diag_.error(c.loc, "'." + c.method + "()' needs a " + t->name + " variable, field, element or reference");
        return;
    }
    c.syncMethod = found->m;
    std::string what = "the argument of '." + c.method + "()'";
    switch (found->m) {
    case SM::Load: c.type = t->elem; break;
    case SM::Store:
    case SM::Exchange:
        if (coerce(c.args[0], t->elem, what)) c.type = found->m == SM::Store ? Type::voidTy() : t->elem;
        break;
    case SM::CompareExchange: // a.compare_exchange(expected, desired): true if it held expected and now holds desired
        if (coerce(c.args[0], t->elem, "the expected value") && coerce(c.args[1], t->elem, "the desired value"))
            c.type = Type::boolean();
        break;
    case SM::Add:
    case SM::Sub:
    case SM::And:
    case SM::Or:
    case SM::Xor:
        if (!t->elem->isInteger()) {
            diag_.error(c.loc, "'." + c.method + "()' works on atomic integers, not " + t->name);
            break;
        }
        if (coerce(c.args[0], t->elem, what)) c.type = t->elem; // the value it held before
        break;
    case SM::TestAndSet:
    case SM::Test:
    case SM::TryLock:
    case SM::Running: c.type = Type::boolean(); break;
    case SM::Clear:
    case SM::Lock:
    case SM::Unlock: c.type = Type::voidTy(); break;
    case SM::Signal:
        if (c.args.empty() || coerce(c.args[0], Type::i32(), "the count to add")) c.type = Type::voidTy();
        break;
    case SM::Wait: // wait() waits as long as it takes; wait(ms) gives up after ms milliseconds and returns false
    case SM::Join: // join() returns the thread's result (an i32 method or lambda's; 0 otherwise); join(ms) like wait
        if (c.args.empty()) c.type = found->m == SM::Join ? Type::i32() : Type::voidTy();
        else if (coerce(c.args[0], Type::i32(), "the time to wait (ms)")) c.type = Type::boolean();
        break;
    case SM::Start: {
        // t.start(w.run [, name]), t.start(lambda [, name]) or t.start(fnValue [, name]): w.run() takes nothing and
        // returns void or i32; a function value is a thread_function or any type like it.
        auto runnable = [](const TypeRef& ret, size_t params) {
            return params == 0 && !ret.isRef && ret.type && (ret.type->isVoid() || ret.type == Type::i32());
        };
        bool ok = true;
        if (c.startMethod) {
            auto& m = static_cast<MemberExpr&>(*c.args[0]);
            if (!runnable(c.startMethod->ret, c.startMethod->params.size())) {
                diag_.error(m.loc, "a thread runs a method that takes nothing and returns void or i32, and '" + m.member +
                                       "' doesn't");
                ok = false;
            } else if (!isLValue(*m.object) || m.object->cat == ValueCat::ReadOnly) {
                diag_.error(m.loc, "t.start(x." + m.member + ") needs x to be a variable, field, element or reference");
                ok = false;
            }
            m.type = Type::voidTy(); // not a value: IrGen reads the object and the method
        } else if (c.args[0]->kind == ExprKind::Lambda) {
            auto ft = funcTypes_.find("thread_function");
            ok = ft != funcTypes_.end() && storeLambda(c.args[0], &ft->second->type, "a thread's lambda");
        } else {
            checkExpr(c.args[0]);
            const Type* ft = c.args[0]->type;
            if (ft && (!ft->isFunction() || !runnable(ft->funcDecl->sig.ret, ft->funcDecl->sig.params.size()))) {
                diag_.error(c.args[0]->loc, "a thread runs a method (t.start(w.run)), a lambda or a function value that "
                                            "takes nothing and returns void or i32, not " + ft->name);
                ok = false;
            } else if (ft && !isLValue(*c.args[0])) {
                diag_.error(c.args[0]->loc, "t.start needs a function value stored in a variable or field");
                ok = false;
            }
            ok = ok && ft;
        }
        if (c.args.size() == 2) ok = coerce(c.args[1], Type::string(), "a thread's name") && ok;
        if (ok) c.type = Type::voidTy();
        break;
    }
    default: break;
    }
}

// ---------------------------------------------------------------- expressions

// A call of a function, method or function value that returns a reference (T& f()).
bool isRefCall(const Expr& e) {
    const FuncDecl* fn = nullptr;
    if (e.kind == ExprKind::Call) fn = static_cast<const CallExpr&>(e).fn;
    else if (e.kind == ExprKind::MethodCall) {
        auto& c = static_cast<const MethodCallExpr&>(e);
        if (c.arrayMethod == MethodCallExpr::ArrayMethod::None && c.hashMethod == MethodCallExpr::HashMethod::None &&
            c.stringMethod == MethodCallExpr::StringMethod::None)
            fn = c.fn;
    }
    return fn && fn->ret.isRef;
}

// node.next: a reference field of a struct (not reflection data's, which is read-only).
bool isVolatile(const Expr& e) {
    switch (e.kind) {
    case ExprKind::VarRef: {
        auto* sym = static_cast<const VarRefExpr&>(e).sym;
        return sym && sym->isVolatile;
    }
    case ExprKind::Member: {
        auto& m = static_cast<const MemberExpr&>(e);
        if (m.arrayProp >= 0 || m.pointerType || !m.object || !m.object->type || !m.object->type->isStruct()) return false;
        const auto& fields = m.object->type->structDecl->fields;
        if (m.fieldIndex >= fields.size()) return false;
        const TypeRef& f = fields[m.fieldIndex].type;
        return f.isVolatile || (!f.isRef && isVolatile(*m.object));
    }
    case ExprKind::Index: {
        auto& ix = static_cast<const IndexExpr&>(e);
        return ix.object && ix.object->type && ix.object->type->isArray() && isVolatile(*ix.object);
    }
    default: return false;
    }
}

// A struct or static array with a volatile field somewhere inside it.
static bool hasVolatile(const Type* t) {
    while (t->isArray()) t = t->elem;
    if (!t->isStruct()) return false;
    for (auto& f : t->structDecl->fields)
        if (f.type.isVolatile || (!f.type.isRef && f.type.type && hasVolatile(f.type.type))) return true;
    return false;
}

bool Sema::volatileCopy(const Expr& e, const std::string& context) {
    if (!e.type || e.cat == ValueCat::Value || !(e.type->isStruct() || e.type->isArray())) return false;
    if (!isVolatile(e) && !hasVolatile(e.type)) return false;
    diag_.error(e.loc, e.type->name + " is volatile, so it can't be copied as a whole (in " + context +
                           "): read or write its fields or elements one at a time");
    return true;
}

bool isRefField(const Expr& e) {
    if (e.kind != ExprKind::Member) return false;
    auto& m = static_cast<const MemberExpr&>(e);
    return m.object && m.object->type && m.object->type->isStruct() && m.arrayProp < 0 && !m.pointerType &&
           !m.object->type->structDecl->builtin && m.object->type->structDecl->fields[m.fieldIndex].type.isRef;
}

// A call of a function, method or function value that returns a struct, string, array<T>, hashtable or function
// value: a new value, not a built-in method's reference such as table.find(h).
static bool isResult(const Expr& e) {
    if (!e.type || isRefCall(e)) return false;
    if (!e.type->isStruct() && !e.type->isGrowable() && !e.type->isHashTable() && !e.type->isFunction()) return false;
    if (e.kind == ExprKind::Call) return static_cast<const CallExpr&>(e).builtin == CallExpr::Builtin::None;
    if (e.kind != ExprKind::MethodCall) return false;
    auto& c = static_cast<const MethodCallExpr&>(e);
    return c.fn && c.arrayMethod == MethodCallExpr::ArrayMethod::None &&
           c.hashMethod == MethodCallExpr::HashMethod::None && c.stringMethod == MethodCallExpr::StringMethod::None;
}

// The object that x.field, x[i] and their fields and elements are part of.
static const Expr& wholeObject(const Expr& e) {
    const Expr* b = &e;
    while (true) {
        if (b->kind == ExprKind::Member && static_cast<const MemberExpr&>(*b).arrayProp < 0)
            b = static_cast<const MemberExpr&>(*b).object.get();
        else if (b->kind == ExprKind::Index) b = static_cast<const IndexExpr&>(*b).object.get();
        else return *b;
    }
}

// make(), make().items, make().items[2]: a result, or part of one. It has an address, as it's kept until the
// statement using it ends, so it can be read in place.
static bool isResultPart(const Expr& e) { return e.cat == ValueCat::Value && isResult(wholeObject(e)); }

// T &r := make().first(); the reference could be to part of make()'s result, which is freed when the statement ends.
void Sema::checkOutlives(const Expr& e, const std::string& context) {
    const Expr* b = &wholeObject(e);
    while (b->kind == ExprKind::MethodCall && b->cat == ValueCat::Ref)
        b = &wholeObject(*static_cast<const MethodCallExpr&>(*b).object);
    if (b == &wholeObject(e) || !isResult(*b) || !needsDrop(b->type)) return;
    diag_.error(b->loc, context + " could be to part of this returned " + b->type->name + ", which is freed when the "
                                  "statement ends; store it in a variable first");
}

// The value category of a checked expression (see ValueCat). Every built-in that gives storage, such as
// find() or p.type, is added here, and both Sema's checks and IrGen's code follow from it.
ValueCat Sema::category(const Expr& e) const {
    ValueCat c = ValueCat::Value;
    switch (e.kind) {
    case ExprKind::VarRef:
    case ExprKind::This: c = ValueCat::LValue; break;
    case ExprKind::Reflect: return ValueCat::ReadOnly;
    case ExprKind::Member: {
        auto& m = static_cast<const MemberExpr&>(e);
        if (m.pointerType) return ValueCat::ReadOnly; // p.type is reflection data
        if (m.arrayProp >= 0) return ValueCat::Value; // a.size() and a.capacity()
        c = m.object->cat == ValueCat::Value ? ValueCat::Value : ValueCat::LValue;
        if (m.object->cat == ValueCat::ReadOnly) {
            // A reference field leads out of the read-only data (globals.count is the global itself), unless it
            // leads to more reflection data (t.itemType), which the check below catches.
            const Type* ot = m.object->type;
            bool refField = ot && ot->isStruct() && m.fieldIndex < ot->structDecl->fields.size() &&
                            ot->structDecl->fields[m.fieldIndex].type.isRef;
            if (!refField) return ValueCat::ReadOnly;
        }
        break;
    }
    case ExprKind::PtrDeref: return ValueCat::Ref; // a pointer bound to a reference: empty if the type differs
    case ExprKind::New: return ValueCat::Ref;      // a new object, held by whatever binds it
    case ExprKind::Call: return isRefCall(e) ? ValueCat::Ref : ValueCat::Value; // T& f(): the object it refers to
    case ExprKind::MethodCall: // table.find(hash) is a reference to an item, or an empty one
        return static_cast<const MethodCallExpr&>(e).hashMethod == MethodCallExpr::HashMethod::Find || isRefCall(e)
                   ? ValueCat::Ref
                   : ValueCat::Value;
    case ExprKind::Index: {
        ValueCat o = static_cast<const IndexExpr&>(e).object->cat;
        if (o == ValueCat::Value) return ValueCat::Value;
        if (o == ValueCat::ReadOnly) return ValueCat::ReadOnly;
        c = ValueCat::LValue;
        break;
    }
    default: return ValueCat::Value;
    }
    // Anything reached from reflection data (a member's name, a reflect_type& field) is read-only.
    if (c == ValueCat::LValue && isReflectionPart(e)) return ValueCat::ReadOnly;
    return c;
}

// Numeric operators and calls need a plain value, not a struct or void.
bool Sema::requireValue(Expr& e, const char* what) {
    if (!e.type) return false;
    if (e.type->isVoid()) {
        diag_.error(e.loc, std::string("a void call cannot be used as ") + what);
        return false;
    }
    if (e.kind == ExprKind::New) {
        diag_.error(e.loc, std::string("new makes an object to bind with :=, not a value for ") + what);
        return false;
    }
    if (e.type->isStruct()) {
        diag_.error(e.loc, "struct value of type '" + e.type->name + "' cannot be used as " + what);
        return false;
    }
    if (e.type->isFunction()) {
        diag_.error(e.loc, "function value of type '" + e.type->name + "' cannot be used as " + what +
                               "; call it with ()");
        return false;
    }
    if (e.type->isString()) {
        diag_.error(e.loc, std::string("a string cannot be used as ") + what);
        return false;
    }
    if (e.type->isArray() || e.type->isDynArray()) {
        diag_.error(e.loc, "an array (" + e.type->name + ") cannot be used as " + what + "; index it, e.g. a[0]");
        return false;
    }
    if (e.type->isHashTable()) {
        diag_.error(e.loc, "a hashtable (" + e.type->name + ") cannot be used as " + what + "; use .find(hash)");
        return false;
    }
    if (e.type->isPointer()) {
        diag_.error(e.loc, std::string("a pointer cannot be used as ") + what + "; bind a reference to it first: MyType &r := p;");
        return false;
    }
    if (e.type->isInterface()) {
        diag_.error(e.loc, "an interface value (" + e.type->name + ") cannot be used as " + what + "; call one of its methods");
        return false;
    }
    if (e.type->isHandle()) {
        diag_.error(e.loc, "a " + e.type->name + " cannot be used as " + what + "; it's only passed to the " + e.type->name +
                               "_... functions" + (e.type->isFile() ? " and fprint" : "") + ", and x.is_open() tests it");
        return false;
    }
    return true;
}

// Checks that `e` has type `to`. Only literals (and arithmetic on literals) adapt; anything else needs cast<T>.
// Integer literals adapt to the target type if they fit; narrowing needs an explicit cast.
bool Sema::coerce(ExprPtr& e, const Type* to, const std::string& context) {
    if (!e->type || !to) return false;
    if (volatileCopy(*e, context)) return false;
    if (e->kind == ExprKind::New) {
        diag_.error(e->loc, "new makes an object that only a reference or pointer can hold (bind it with :=), so it can't "
                            "be the value of " + context);
        return false;
    }
    // A struct (or nullptr) passed, stored or returned as an interface value refers to it: Shape arguments,
    // array<Shape> elements and items, and return values.
    if (to->isInterface() && (e->kind == ExprKind::NullPtr || (e->type->isStruct() && !e->type->structDecl->builtin)))
        return bindInterface(e, to, context);
    if (e->kind == ExprKind::NullPtr) { // null for any rawptr or handle typedef, empty for a pointer; nothing else
        if (to->isRawPtr() || to->isPointer()) {
            e->type = to;
            return true;
        }
        diag_.error(e->loc, "nullptr can't be " + to->name + " in " + context + "; it's a null rawptr, handle or pointer. "
                            "To empty a reference bind it with r := nullptr;, and test one with r.valid");
        return false;
    }
    if (e->type == to) {
        if (noCopy(to)) {
            diag_.error(e->loc, to->name + " can't be copied (in " + context + "): " +
                                    (to->isSync() ? std::string("it's shared between threads by its address")
                                                  : "it holds an atomic, mutex, semaphore or thread") +
                                    ". Use it in place, or refer to it with a reference (" + to->name + " &r := x;)");
            return false;
        }
        return true;
    }

    if (e->type->isVoid()) {
        diag_.error(e->loc, "a void call has no value to use in " + context);
        return false;
    }
    // A typedef mixes with nothing else, not even its base type, except a literal adapting to a numeric one.
    if ((e->type->typedefBase || to->typedefBase) &&
        !(!e->type->typedefBase && to->isNumeric() && e->type->isNumeric() && isLiteral(*e))) {
        const Type* td = to->typedefBase ? to : e->type;
        diag_.error(e->loc, "cannot convert " + e->type->name + " to " + to->name + " in " + context + "; " + td->name +
                                " is a typedef (a type of its own), so use cast<" + to->name + ">(value) to convert on purpose");
        return false;
    }
    if (to->isRawPtr() && e->type->isInteger()) {
        diag_.error(e->loc, "cannot convert " + e->type->name + " to rawptr in " + context +
                                "; use cast<rawptr>(value), or test a rawptr with p.valid");
        return false;
    }
    if (e->type->isStruct() || to->isStruct() || e->type->isFunction() || to->isFunction() || e->type->isString() ||
        to->isString() || e->type->isArray() || to->isArray() || e->type->isDynArray() || to->isDynArray() ||
        e->type->isHashTable() || to->isHashTable() || e->type->isPointer() || to->isPointer() || e->type->isHandle() || to->isHandle() || e->type->isRawPtr() || to->isRawPtr() ||
        e->type->isInterface() || to->isInterface()) {
        diag_.error(e->loc, "cannot convert " + e->type->name + " to " + to->name + " in " + context);
        return false;
    }
    if (e->type->isEnum() || to->isEnum()) { // even literals don't adapt to or from an enum
        diag_.error(e->loc, "cannot implicitly convert " + e->type->name + " to " + to->name + " in " + context +
                                "; VIZC has no implicit conversions, use cast<" + to->name + ">(value)");
        return false;
    }

    if (e->kind == ExprKind::IntLit) {
        auto& lit = static_cast<IntLitExpr&>(*e);
        if (to->isFloat()) {
            double d = lit.isU64Bits ? static_cast<double>(static_cast<uint64_t>(lit.value))
                                     : static_cast<double>(lit.value);
            if (to->kind == TypeKind::F32) d = static_cast<double>(static_cast<float>(d));
            auto f = std::make_unique<FloatLitExpr>(lit.loc, d);
            f->type = to;
            e = std::move(f);
            return true;
        }
        if (!constFits(lit.value, lit.type, to)) {
            diag_.error(lit.loc, "integer literal " + constText(lit.value, lit.type) + " does not fit in " + to->name +
                                     " (range " + rangeText(to) + ")");
            return false;
        }
        lit.type = to;
        return true;
    }
    if (e->kind == ExprKind::FloatLit && to->kind == TypeKind::F32) {
        // Float literals adapt to f32, rounded to the nearest f32 (like 1.5f in C).
        auto& lit = static_cast<FloatLitExpr&>(*e);
        lit.value = static_cast<double>(static_cast<float>(lit.value));
        lit.type = to;
        return true;
    }
    if (e->type->isFloat() && to->isInteger() && isLiteral(*e)) {
        diag_.error(e->loc, "floating literal cannot be implicitly converted to " + to->name + " in " + context +
                                "; use cast<" + to->name + ">(value)");
        return false;
    }
    // Arithmetic on literals adapts like a literal if its value fits, e.g. u8 m = 0xF0 | 0x0F; f32 t = 1.0 / 3.0;
    ConstValue cv;
    bool adapts = false;
    if (isLiteral(*e) && evalConstant(*e, cv, nullptr)) {
        if (to->isFloat()) adapts = true;
        else if (!constFits(cv.i, e->type, to))
            diag_.error(e->loc, "constant " + constText(cv.i, e->type) + " does not fit in " + to->name + " (range " +
                                    rangeText(to) + ")");
        else adapts = true;
        if (!adapts) return false;
    }
    if (adapts) {
        SourceLoc loc = e->loc;
        TypeRef tr = typeRefOf(to, loc);
        auto cast = std::make_unique<CastExpr>(loc, tr, std::move(e), true);
        cast->type = to;
        e = std::move(cast);
        return true;
    }
    diag_.error(e->loc, "cannot implicitly convert " + e->type->name + " to " + to->name + " in " + context +
                            "; VIZC has no implicit conversions, use cast<" + to->name + ">(value)");
    return false;
}

// A reference binds to an existing object of exactly its type: a variable, a field, 'this',
// or another reference (which binds to the same object). No conversions happen.
bool Sema::bindReference(ExprPtr& e, const Type* to, const std::string& context, bool toVolatile) {
    if (!e->type) return false;
    if (!toVolatile && isVolatile(*e)) {
        diag_.error(e->loc, context + " refers to something volatile, so it must be a volatile " + (to ? to->name : "T") + "&");
        return false;
    }
    if (e->kind == ExprKind::NullPtr) { // r := nullptr; (or a T& argument): an empty reference, as r.valid tells
        e->cat = ValueCat::Ref;
        return true;
    }
    if (e->type->isRawPtr() && e->type->typedefBase && to && !to->isRawPtr()) {
        diag_.error(e->loc, e->type->name + " is an opaque handle (a typedef of rawptr), so it can't be read through as " +
                                to->name + " data; cast<rawptr>(value) first if you really mean to");
        return false;
    }
    if (e->type->isRawPtr() && to && !to->isRawPtr()) {
        // T &r := p; with a rawptr isn't checked: r refers to whatever is at p's address (empty if p is null).
        SourceLoc loc = e->loc;
        e = std::make_unique<PtrDerefExpr>(loc, std::move(e), to);
        e->cat = ValueCat::Ref;
        return true;
    }
    if (e->type->isInterface() && to && to != e->type) {
        // Circle &c := s; is checked when it runs: c refers to s's object if it's a Circle, and is empty otherwise.
        const StructDecl* in = e->type->structDecl;
        if (to->isInterface() || !to->isStruct() ||
            std::find(to->structDecl->interfaces.begin(), to->structDecl->interfaces.end(), in) ==
                to->structDecl->interfaces.end()) {
            diag_.error(e->loc, context + " has type " + to->name + "& and can't refer to the object of a " + e->type->name +
                                    (to->isStruct() && !to->isInterface()
                                         ? ", since " + to->name + " doesn't implement " + in->name
                                         : "; a " + e->type->name + " refers to a struct that implements it"));
            return false;
        }
        seeType(to);
        SourceLoc loc = e->loc;
        e = std::make_unique<PtrDerefExpr>(loc, std::move(e), to);
        e->cat = ValueCat::Ref;
        return true;
    }
    if (to && to->isInterface() && e->type != to && e->type->isStruct()) {
        diag_.error(e->loc, context + " is a reference to a " + to->name + " value; an interface value already refers to its "
                                      "object, so use one directly: " + to->name + " s := ...;");
        return false;
    }
    if (e->type->isPointer() && to && !to->isPointer() && e->kind == ExprKind::New) {
        diag_.error(e->loc, "new(type) makes an object held by a pointer, which would be lost if it isn't a " + to->name +
                                ": bind it to a pointer first (pointer p := new(type);), then " + to->name + " &r := p;");
        return false;
    }
    if (e->type->isPointer() && to && !to->isPointer()) {
        // T &r := p; is checked when it runs: r refers to p's object if p points at a T, and is empty otherwise.
        seeType(to);
        SourceLoc loc = e->loc;
        e = std::make_unique<PtrDerefExpr>(loc, std::move(e), to);
        e->cat = ValueCat::Ref;
        return true;
    }
    if (!isLValue(*e)) {
        diag_.error(e->loc, context + " must refer to a variable or field, not a temporary value");
        return false;
    }
    // A string is laid out exactly like an array<u8>, so a reference to one can refer to the other.
    bool bytes = to && (e->type == Type::string() || e->type == Type::array(Type::u8(), 0, true)) &&
                 (to == Type::string() || to == Type::array(Type::u8(), 0, true));
    if (e->type != to && !bytes) {
        diag_.error(e->loc, context + " has type " + to->name + "& and can't refer to a value of type " +
                                e->type->name);
        return false;
    }
    // Reflection data is read-only. A reflect_type& or reflect_member& can't change it, and runtime functions
    // such as file_open only read; any other reference could.
    if (e->cat == ValueCat::ReadOnly && !isReflectionType(to) && !bindingForRuntime_) {
        diag_.error(e->loc, context + " would refer to reflection data, which is read-only; copy it first, as in "
                                      "string name = t.name;");
        return false;
    }
    return true;
}

// pointer p := object; points p at any object (a variable, field, element, 'this', or what a reference refers
// to), remembering its type. p := q; with another pointer copies it.
// rawptr p := object; (raw) stores just the object's address, with no type; p := q; copies another rawptr.
bool Sema::bindPointer(ExprPtr& e, const std::string& context, bool raw, const Type* target) {
    if (!e->type) return false;
    if (e->kind == ExprKind::NullPtr) { // p := nullptr; empties it, as p = nullptr; does
        if (target) e->type = target;
        return true;
    }
    if (raw && target && (target->typedefBase || e->type->typedefBase)) { // handles come from C, never from := x
        const Type* td = target->typedefBase ? target : e->type;
        diag_.error(e->loc, "':=' can't be used with " + td->name + ", an opaque handle (a typedef of rawptr): copy one with "
                            "'=', or make one from a rawptr with cast<" + td->name + ">(p)");
        return false;
    }
    if (raw ? e->type->isRawPtr() : e->type->isPointer()) return true;
    if (!raw && e->type->isInterface()) { // pointer p := s; points at s's object, typed as its struct
        SourceLoc loc = e->loc;
        auto conv = std::make_unique<IfaceExpr>(loc, std::move(e), Type::pointer());
        conv->toPointer = true;
        e = std::move(conv);
        return true;
    }
    if (!isLValue(*e)) {
        diag_.error(e->loc, context + " must point at a variable, field or element, not a temporary value");
        return false;
    }
    if (e->cat == ValueCat::ReadOnly && !(e->type->isStruct() && e->type->structDecl->builtin)) {
        diag_.error(e->loc, context + " would point at part of the reflection data, which is read-only; point at the "
                                      "reflect_type itself or copy the value first");
        return false;
    }
    if (!raw) seeType(e->type);
    return true;
}

// Makes e a call of a string function of the runtime, with args checked already and of the right types.
void Sema::stringCall(ExprPtr& e, const std::string& name, SourceLoc loc, std::vector<ExprPtr> args) {
    FuncDecl& fn = *funcs_.at(name);
    auto call = std::make_unique<CallExpr>(loc, name);
    bindingForRuntime_ = true; // it only reads them, so reflection data's strings will do
    for (size_t i = 0; i < args.size(); ++i)
        if (fn.params[i].type.isRef && isLValue(*args[i])) bindReference(args[i], Type::string(), "a string");
    bindingForRuntime_ = false;
    call->args = std::move(args);
    call->fn = &fn;
    call->type = fn.ret.type;
    call->cat = category(*call);
    module_->usesStrings = module_->usesArrays = true;
    e = std::move(call);
}

// s.find(x), s.trim(), ...: one of kStringCalls, on any string, a literal or temporary too. s is checked already.
void Sema::checkStringCall(ExprPtr& e) {
    auto& c = static_cast<MethodCallExpr&>(*e);
    for (auto& a : c.args) checkExpr(a);
    for (auto& a : c.args)
        if (!a->type) return;
    std::vector<const StringCallMethod*> rows;
    for (auto& m : kStringCalls)
        if (c.method == m.name) rows.push_back(&m);
    // With two rows, a string for the first argument picks the string one, and anything else the character one.
    const StringCallMethod* m = rows[0];
    if (rows.size() > 1 && !c.args.empty() && !c.args[0]->type->isString()) m = rows[1];
    std::string params = m->params;
    size_t least = params.find('?');
    if (least == std::string::npos) least = params.size();
    else params.erase(least, 1);
    if (c.args.size() < least || c.args.size() > params.size()) {
        std::string want = std::to_string(least) + (least == params.size() ? "" : " or " + std::to_string(params.size()));
        diag_.error(c.loc, "'." + c.method + "()' expects " + want + " argument(s), got " + std::to_string(c.args.size()));
        return;
    }
    for (size_t i = 0; i < c.args.size(); ++i) {
        std::string what = (c.args.size() == 1 ? std::string("the argument") : "argument " + std::to_string(i + 1)) + " of '." + c.method + "()'";
        const Type* to = params[i] == 's' ? Type::string() : params[i] == 'c' ? Type::u8() : Type::i32();
        if (params[i] == 'c' && !c.args[i]->type->isInteger()) {
            diag_.error(c.args[i]->loc, what + " must be a string or a character (a u8), not " + c.args[i]->type->name);
            return;
        }
        if (!coerce(c.args[i], to, what)) return;
    }
    if (c.args.size() < params.size()) { // find from the start, or a substring to the end
        auto rest = std::make_unique<IntLitExpr>(c.loc, c.method == "find" ? 0 : INT32_MAX);
        rest->type = Type::i32();
        rest->cat = category(*rest);
        c.args.push_back(std::move(rest));
    }
    std::vector<ExprPtr> args;
    args.push_back(std::move(c.object));
    for (auto& a : c.args) args.push_back(std::move(a));
    stringCall(e, m->fn, c.loc, std::move(args));
}

void Sema::checkArgs(std::vector<ExprPtr>& args, FuncDecl& fn, SourceLoc loc) {
    std::string display = displayName(fn);
    if (args.size() != fn.params.size()) {
        diag_.error(loc, "'" + display + "' expects " + std::to_string(fn.params.size()) + " argument(s), got " +
                             std::to_string(args.size()));
    }
    for (size_t i = 0; i < args.size(); ++i) {
        std::string what = "argument " + std::to_string(i + 1) + " of '" + display + "'";
        // f({ 1, 2 }): a { ... } list makes a struct passed by value.
        if (args[i]->kind == ExprKind::InitList && i < fn.params.size() && fn.params[i].type.type &&
            !fn.params[i].type.isRef && fn.params[i].type.type->isStruct()) {
            checkInitList(args[i], fn.params[i].type.type, what);
            continue;
        }
        // f([x] () { ... }) to a function-type parameter: a temporary function value, released after the call
        if (args[i]->kind == ExprKind::Lambda && i < fn.params.size() && fn.params[i].type.type &&
            fn.params[i].type.type->isFunction()) {
            storeLambda(args[i], fn.params[i].type.type, what);
            continue;
        }
        checkExpr(args[i]);
        if (i >= fn.params.size() || !fn.params[i].type.type) continue;
        // A string temporary ("a" + s) can be passed to a string& parameter; it's freed after the call.
        if (fn.params[i].type.isRef && fn.params[i].type.type->isString() && args[i]->type &&
            args[i]->type->isString() && !isLValue(*args[i]))
            continue;
        // So can a returned array, hashtable or function value, as in total(scores()).
        if (fn.params[i].type.isRef && !fn.isRuntime && args[i]->type == fn.params[i].type.type &&
            !args[i]->type->isStruct() && needsDrop(args[i]->type) && isResultPart(*args[i]))
            continue;
        bindingForRuntime_ = fn.isRuntime;
        if (fn.params[i].type.isRef) bindReference(args[i], fn.params[i].type.type, what, fn.params[i].type.isVolatile);
        else coerce(args[i], fn.params[i].type.type, what);
        bindingForRuntime_ = false;
    }
}

void Sema::checkExpr(ExprPtr& e) {
    checkExprKind(e);
    if (e) e->cat = category(*e);
}

void Sema::checkExprKind(ExprPtr& e) {
    switch (e->kind) {
    case ExprKind::CompoundTarget: e->type = compoundTarget_; break;
    case ExprKind::IntLit: {
        // A literal is an i32 if it fits, else i64, else u64; it then adapts to the type it's used with.
        auto& lit = static_cast<IntLitExpr&>(*e);
        if (lit.isU64Bits) lit.type = Type::u64();
        else if (constFits(lit.value, nullptr, Type::i32())) lit.type = Type::i32();
        else lit.type = Type::i64();
        break;
    }
    case ExprKind::FloatLit:
        e->type = Type::f64();
        break;

    case ExprKind::BoolLit:
        e->type = Type::boolean();
        break;

    case ExprKind::NullPtr: // a rawptr until it meets the type it's used as (a handle, a pointer) or a reference
        e->type = Type::rawptr();
        break;

    case ExprKind::New: { // new T, new T { ... }: an object of any type a local can have, on the heap
        auto& n = static_cast<NewExpr&>(*e);
        if (gC64) {
            diag_.error(n.loc, "new isn't available with --target c64: there's no heap");
            break;
        }
        if (n.typeExpr) { // new(type): a type that's known only when the program runs, so the object is held by a pointer
            checkExpr(n.typeExpr);
            if (!n.typeExpr->type) break;
            if (n.typeExpr->type != reflectType_) {
                diag_.error(n.typeExpr->loc, "new(type) takes a reflect_type&, such as MyStruct.reflect or m.type, not a " +
                                                 n.typeExpr->type->name + "; to make a " + n.typeExpr->type->name +
                                                 " write new " + n.typeExpr->type->name);
                break;
            }
            if (!isLValue(*n.typeExpr)) {
                diag_.error(n.typeExpr->loc, "new(type) needs a reflect_type& that's already there, not a temporary value");
                break;
            }
            module_->usesNew = module_->usesTypedNew = true;
            module_->usesReflection = module_->usesStrings = module_->usesArrays = true;
            n.type = Type::pointer();
            break;
        }
        if (n.target.isRef) {
            diag_.error(n.loc, "new makes an object, not a reference: write new " + n.target.name);
            break;
        }
        if (!resolveType(n.target, "the type of a new object", false, true)) break;
        if (n.init && !checkInitList(n.init, n.target.type, "the new " + n.target.type->name)) break;
        module_->usesNew = true;
        n.type = n.target.type;
        if (profile_) { // each new object's header holds its reflect_type, for the inspector's heap view
            seeType(n.type);
            module_->usesReflection = module_->usesStrings = module_->usesArrays = true;
        }
        break;
    }

    case ExprKind::StringLit: {
        auto& s = static_cast<StringLitExpr&>(*e);
        if (!s.irName.empty()) break; // checked before, as print(f("x")) checks its argument again once it's a call
        s.type = Type::string();
        s.irName = "@.str." + std::to_string(module_->strings.size());
        module_->strings.push_back(&s);
        module_->usesStrings = true;
        break;
    }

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
        if (capturable(v.name)) {
            diag_.error(v.loc, "'" + v.name + "' is not captured by the lambda; add it to the captures, e.g. [" +
                                   v.name + "]");
            break;
        }
        auto g = globals_.find(v.name);
        if (g != globals_.end()) {
            v.sym = g->second;
            v.type = g->second->type;
            break;
        }
        if (curFn_ && builtinData(e, v.name, false)) break;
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
        if (typeMember(e)) break; // MyEnum.entry, MyEnum.count, MyEnum.max, MyType.reflect
        auto& m = static_cast<MemberExpr&>(*e);
        checkExpr(m.object);
        if (!m.object->type) break;
        if (m.object->type->isHandle()) {
            diag_.error(m.loc, m.object->type->name + "s have no '." + m.member + "'; they have is_open()");
            break;
        }
        if (m.object->type->isRawPtr() && m.member != "valid" && m.member != "reflect") {
            diag_.error(m.loc, "a rawptr has no '." + m.member + "'; it only has .valid (is it non-null?) and .reflect, and its "
                               "address is cast<u64>(p)");
            break;
        }
        if (m.member == "valid") { // ref.valid: does the reference refer to something?
            bool isRef = false;
            if (m.object->kind == ExprKind::VarRef) {
                auto* sym = static_cast<VarRefExpr&>(*m.object).sym;
                isRef = sym && sym->isRef && sym->storage != VarSymbol::Storage::Capture;
            } else if (m.object->kind == ExprKind::Member) {
                auto& om = static_cast<MemberExpr&>(*m.object);
                isRef = om.object->type && om.object->type->isStruct() && om.arrayProp < 0 &&
                        om.object->type->structDecl->fields[om.fieldIndex].type.isRef;
            } else if (m.object->kind == ExprKind::MethodCall) {
                isRef = static_cast<MethodCallExpr&>(*m.object).hashMethod == MethodCallExpr::HashMethod::Find;
            }
            if (isRefCall(*m.object)) isRef = true; // find(x).valid: did it return an empty reference?
            if (m.object->type->isPointer() || m.object->type->isRawPtr() || m.object->type->isInterface())
                isRef = true; // p.valid, s.valid: non-null?
            if (m.object->kind == ExprKind::Member && static_cast<MemberExpr&>(*m.object).pointerType) isRef = true;
            if (!isRef) {
                diag_.error(m.loc, "'.valid' tests a reference, and this is a " + m.object->type->name +
                                       " value; declare a reference with " + m.object->type->name + " &name;");
                break;
            }
            SourceLoc loc = m.loc;
            e = std::make_unique<ValidExpr>(loc, std::move(m.object));
            e->type = Type::boolean();
            break;
        }
        if (m.member == "reflect") { // x.reflect: the reflect_type of x's type; x is not evaluated
            if (gC64) {
                diag_.error(m.loc, "reflection isn't available with --target c64");
                break;
            }
            const Type* t = m.object->type;
            seeType(t);
            e = std::make_unique<ReflectExpr>(m.loc, t, reflectType_);
            module_->usesReflection = module_->usesStrings = module_->usesArrays = true;
            break;
        }
        if (m.object->type->isPointer()) { // p.type: the reflect_type& of what p points at (empty if p is)
            if (m.member != "type") {
                diag_.error(m.loc, "pointers have no '." + m.member + "'; use .valid, .type, .member(i) or .item(i), or bind a reference: " +
                                       "MyType &r := p;");
                break;
            }
            m.pointerType = true;
            m.type = reflectType_;
            break;
        }
        if (m.object->type->isInterface()) { // s.type: the reflect_type& of its object's struct (empty if s is)
            if (m.member != "type") {
                const StructDecl* in = m.object->type->structDecl;
                diag_.error(m.loc, in->findMethod(m.member)
                                       ? "'" + m.member + "' is a method of " + in->name + "; call it with ()"
                                       : "interface values have no '." + m.member + "'; they have .valid, .type and " +
                                             in->name + "'s methods");
                break;
            }
            m.pointerType = true;
            m.type = reflectType_;
            break;
        }
        if (m.object->type->isHashTable() || m.object->type->isArray() || m.object->type->isGrowable()) {
            // Containers (strings too) have methods only: a.size(), a.capacity(), ...
            const Type* ct = m.object->type;
            const char* what = ct->isHashTable() ? "a hashtable" : ct->isString() ? "a string" : "an array";
            int args = containerMethodArgs(ct, m.member);
            if (args >= 0)
                diag_.error(m.loc, "'" + m.member + "' is a method of " + what + "; call it with (): x." + m.member +
                                       (m.member == "ends_with" ? "(\".txt\")" : args ? "(...)" : "()"));
            else
                diag_.error(m.loc, std::string(ct->isHashTable() ? "hashtables" : ct->isString() ? "strings" : "arrays") +
                                       " have no '." + m.member + "'; they have " + containerMethodList(ct));
            break;
        }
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
        if (u.op == Tok::Bang) { // !b: logical not
            if (!u.operand->type) break;
            if (!u.operand->type->isBool()) {
                diag_.error(u.loc, "'!' needs a bool, not " + u.operand->type->name + "; compare it, e.g. (x == 0)");
                break;
            }
            u.type = Type::boolean();
            break;
        }
        if (callOperator(e, u.op == Tok::Tilde ? "~" : "-", {&u.operand})) break;
        if (u.op == Tok::Tilde) { // ~x: flips every bit of an integer or an enum's value, keeping its type
            if (!requireValue(*u.operand, "the operand of '~'")) break;
            if (!u.operand->type->isInteger() && !u.operand->type->isEnum()) {
                diag_.error(u.loc, "'~' needs an integer or an enum, not " + u.operand->type->name);
                break;
            }
            u.type = u.operand->type;
            break;
        }
        if (!requireValue(*u.operand, "an operand of unary '-'")) break;
        if (u.operand->type->isBool()) {
            diag_.error(u.loc, "unary '-' needs a number, not a bool; use '!' for logical not");
            break;
        }
        if (u.operand->type->isEnum()) {
            diag_.error(u.loc, "unary '-' needs a number, not enum " + u.operand->type->name + "; use cast<i32>(value)");
            break;
        }
        if (u.operand->type->isRawPtr()) {
            diag_.error(u.loc, "unary '-' needs a number, not a rawptr");
            break;
        }
        u.type = u.operand->type;
        break;
    }

    case ExprKind::Binary: {
        auto& b = static_cast<BinaryExpr&>(*e);
        checkExpr(b.lhs);
        checkExpr(b.rhs);
        // Strings: '+' concatenates, and both sides must be strings (literals are strings too).
        bool strL = b.lhs->type && b.lhs->type->isString(), strR = b.rhs->type && b.rhs->type->isString();
        bool structs = (b.lhs->type && b.lhs->type->isStruct()) || (b.rhs->type && b.rhs->type->isStruct());
        if ((strL || strR) && !structs) {
            bool equality = b.op == Tok::EqEq || b.op == Tok::NotEq;
            if (b.op != Tok::Plus && !equality) {
                diag_.error(b.loc, std::string("operator '") + opSpelling(b.op) + "' doesn't work on strings; '+' joins them, and "
                                   "'==' and '!=' compare them");
                break;
            }
            if (!b.lhs->type || !b.rhs->type) break;
            if (!strL || !strR) {
                const Type* other = strL ? b.rhs->type : b.lhs->type;
                diag_.error(b.loc, equality ? std::string("'") + opSpelling(b.op) + "' can only compare a string with another string, not with " + other->name
                                            : "'+' can only join a string to another string, not to " + other->name);
                break;
            }
            if (equality) { // the same bytes
                SourceLoc loc = b.loc;
                bool negate = b.op == Tok::NotEq;
                std::vector<ExprPtr> args;
                args.push_back(std::move(b.lhs));
                args.push_back(std::move(b.rhs));
                stringCall(e, ".str_same", loc, std::move(args));
                if (negate) {
                    auto no = std::make_unique<UnaryExpr>(loc, Tok::Bang, std::move(e));
                    no->type = Type::boolean();
                    e = std::move(no);
                }
                break;
            }
            b.type = Type::string();
            break;
        }
        // && and || join two bools (and only evaluate the right side when it's needed).
        if (isLogical(b.op)) {
            bool ok = true;
            for (auto* side : {&b.lhs, &b.rhs}) {
                if ((*side)->type && !(*side)->type->isBool()) {
                    diag_.error((*side)->loc, std::string("'") + opSpelling(b.op) + "' needs bools, not " +
                                                  (*side)->type->name + "; compare it, e.g. (x != 0)");
                    ok = false;
                }
            }
            if (ok && b.lhs->type && b.rhs->type) b.type = Type::boolean();
            break;
        }
        if (callOperator(e, opSpelling(b.op), {&b.lhs, &b.rhs})) break;
        std::string what = std::string("an operand of '") + opSpelling(b.op) + "'";
        bool lok = requireValue(*b.lhs, what.c_str());
        bool rok = requireValue(*b.rhs, what.c_str());
        if (!lok || !rok) break;

        // value << shift and value >> shift: value is any integer and keeps its type, shift is a u8.
        // >> fills with the sign bit for signed types. Shifting by the type's width or more gives 0
        // (or -1 for a negative signed value shifted right).
        if (b.op == Tok::Shl || b.op == Tok::Shr) {
            if (!b.lhs->type->isInteger()) {
                diag_.error(b.lhs->loc, std::string("'") + opSpelling(b.op) + "' shifts an integer, not " + b.lhs->type->name);
                break;
            }
            if (!coerce(b.rhs, Type::u8(), std::string("the shift amount of '") + opSpelling(b.op) + "' (a u8)")) break;
            // Literals alone are worked out as an i64, so 1 << 40 is right; like other literal arithmetic, the
            // result then adapts to wherever it's used if it fits.
            if (isLiteral(*b.lhs) && isLiteral(*b.rhs) && b.lhs->type == Type::i32()) coerce(b.lhs, Type::i64(), "");
            b.type = b.lhs->type;
            break;
        }

        // A literal adapts to the other side's type (so "myByte + 1" stays u8);
        // otherwise both sides widen to the smallest type that holds both (see commonType).
        // Both sides must have the same type. A literal side adapts to the other side's type;
        // arithmetic on literals alone uses the type that holds both (1 + 2.5 is f64).
        bool litL = isLiteral(*b.lhs), litR = isLiteral(*b.rhs);
        bool nullL = b.lhs->kind == ExprKind::NullPtr, nullR = b.rhs->kind == ExprKind::NullPtr;
        const Type* common = nullptr;
        if (nullL || nullR) common = nullL && nullR ? Type::rawptr() : nullL ? b.rhs->type : b.lhs->type; // p == nullptr
        else if (litR && !litL) common = b.lhs->type;
        else if (litL && !litR) common = b.rhs->type;
        else if (litL && litR) common = commonType(b.lhs->type, b.rhs->type);
        else if (b.lhs->type == b.rhs->type) common = b.lhs->type;
        if (!common) {
            diag_.error(b.loc, std::string("operator '") + opSpelling(b.op) + "' needs both sides to be the same type, not " +
                                   b.lhs->type->name + " and " + b.rhs->type->name + "; convert one with cast<" +
                                   b.lhs->type->name + ">(value)");
            break;
        }

        std::string ctx = std::string("operator '") + opSpelling(b.op) + "'";
        if (!coerce(b.lhs, common, ctx) || !coerce(b.rhs, common, ctx)) break;
        if (common->isRawPtr() && b.op != Tok::EqEq && b.op != Tok::NotEq) {
            diag_.error(b.loc, std::string("operator '") + opSpelling(b.op) + "' can't be used on a rawptr; rawptrs can only be "
                                   "compared with == and != (cast<u64>(p) gives the address as a number)");
            break;
        }
        if (isComparison(b.op)) {
            // == and != compare numbers or bools (and rawptrs); < > <= >= compare numbers. Signed, unsigned or float
            // comparison follows the operands' type. The result is a bool.
            if (common->isBool() && b.op != Tok::EqEq && b.op != Tok::NotEq) {
                diag_.error(b.loc, std::string("operator '") + opSpelling(b.op) + "' can't compare bools; use == or !=");
                break;
            }
            b.type = Type::boolean();
            break;
        }
        if (common->isEnum()) {
            // | & ^ combine an enum's values as bit flags and give the same enum; arithmetic needs a cast.
            if (b.op == Tok::Pipe || b.op == Tok::Amp || b.op == Tok::Caret) {
                b.type = common;
                break;
            }
            diag_.error(b.loc, std::string("operator '") + opSpelling(b.op) + "' needs numbers, not enum " + common->name +
                                   "; enums can be compared and combined with | & ^ and ~, so use cast<" +
                                   common->elem->name + ">(value) for arithmetic");
            break;
        }
        if (common->isBool()) {
            diag_.error(b.loc, std::string("operator '") + opSpelling(b.op) + "' needs numbers, not bools" +
                                   (b.op == Tok::Amp || b.op == Tok::Pipe ? "; use && or ||" : ""));
            break;
        }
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
        if (!c.target.type && !resolveType(c.target, "a cast type", false, true)) break;
        if (!requireValue(*c.operand, "the operand of a cast")) break;
        // bool converts to and from integers: true is 1, and a non-zero integer is true.
        if (c.target.type->isBool() || c.operand->type->isBool()) {
            const Type* other = c.target.type->isBool() ? c.operand->type : c.target.type;
            // An enum converts to bool too (is any bit set?), for testing flags: cast<bool>(f & Flags.a).
            if (!other->isInteger() && !other->isBool() && !(other->isEnum() && c.target.type->isBool())) {
                diag_.error(c.loc, "cannot cast between bool and " + other->name + "; bools convert to and from integers");
                break;
            }
            c.type = c.target.type;
            break;
        }
        // rawptr converts to and from the 64-bit integers, so an address can be printed or made from a number.
        if (c.target.type->isRawPtr() || c.operand->type->isRawPtr()) {
            const Type* other = c.target.type->isRawPtr() ? c.operand->type : c.target.type;
            if (c.target.type->isRawPtr() && c.operand->type->isInteger() && isLiteral(*c.operand)) {
                if (!coerce(c.operand, Type::u64(), "cast<rawptr>")) break;
                other = Type::u64();
            }
            if (!other->isRawPtr() && other != Type::i64() && other != Type::u64() && !(gC64 && other == Type::u16()) &&
                !(gAmiga && other == Type::u32())) {
                diag_.error(c.loc, "cannot cast between rawptr and " + other->name +
                                       "; a rawptr converts to and from i64 and u64" + (gC64 ? ", and u16" : ""));
                break;
            }
            c.type = c.target.type;
            break;
        }
        // Enums convert to and from integers. An integer cast to an enum is not checked against its entries.
        if (c.target.type->isEnum() || c.operand->type->isEnum()) {
            const Type* other = c.target.type->isEnum() ? c.operand->type : c.target.type;
            if (!other->isInteger() && c.target.type != c.operand->type) {
                const Type* en = c.target.type->isEnum() ? c.target.type : c.operand->type;
                diag_.error(c.loc, "cannot cast between " + en->name + " and " + other->name +
                                       "; enums convert to and from integers");
                break;
            }
            c.type = c.target.type;
            break;
        }
        if (!c.target.type->isNumeric()) {
            diag_.error(c.loc, "cannot cast to " + c.target.name);
            break;
        }
        c.type = c.target.type;
        break;
    }

    case ExprKind::Call: {
        if (checkFormat(e)) break; // print(fmt, args...) and string.format(fmt, args...)
        auto& c = static_cast<CallExpr&>(*e);
        // name(args) where name is a variable: only function values can be called this way.
        auto callValue = [&](ExprPtr object) {
            auto mc = std::make_unique<MethodCallExpr>(c.loc, std::move(object), "");
            mc->args = std::move(c.args);
            e = std::move(mc);
            checkExpr(e);
        };
        StructDecl* owner = curFn_ ? curFn_->owner : nullptr;
        if (lookupVar(c.callee)) {
            auto ref = std::make_unique<VarRefExpr>(c.loc, c.callee);
            callValue(std::move(ref));
            break;
        }
        if (owner && owner->findField(c.callee) >= 0) {
            callValue(std::make_unique<MemberExpr>(c.loc, std::make_unique<ThisExpr>(c.loc), c.callee));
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
        if (capturable(c.callee)) {
            diag_.error(c.loc, "'" + c.callee + "' is not captured by the lambda; add it to the captures, e.g. [" +
                                   c.callee + "]");
            for (auto& a : c.args) checkExpr(a);
            break;
        }
        if (globals_.count(c.callee)) {
            callValue(std::make_unique<VarRefExpr>(c.loc, c.callee));
            break;
        }
        if (!funcs_.count(c.callee) && checkDebugBuiltin(c)) break;
        if (!funcs_.count(c.callee) && curFn_ && c.callee == "reflect_types") {
            if (!c.args.empty()) diag_.error(c.loc, "reflect_types takes no arguments: reflect_types()");
            std::string name = c.callee;
            builtinData(e, name, true);
            break;
        }
        auto it = funcs_.find(c.callee);
        if (it == funcs_.end()) {
            if (!curFn_)
                diag_.error(c.loc, "initialisers outside functions must be constants; calls are not allowed here");
            else {
                // The old print helpers are gone: print(...) and string.format(...) do all output.
                static const std::set<std::string> oldPrints = {
                    "printI8",  "printU8",  "printI16", "printU16", "printI32",  "printU32",    "printI64",
                    "printU64", "printF32", "printF64", "printBool", "printChar", "printNewline", "printString"};
                diag_.error(c.loc, "unknown function '" + c.callee + "'" +
                                       (oldPrints.count(c.callee) ? std::string("; use print(\"{}\", value) or string.format(...)")
                                                                  : std::string()));
            }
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
        if (c.object->kind == ExprKind::VarRef && static_cast<VarRefExpr&>(*c.object).name == "thread_context" &&
            !lookupVar("thread_context") && funcs_.count("thread_context.current")) {
            // thread_context.current(): the running thread's context (index 0, "main", for the main thread)
            if (c.method != "current" || !c.args.empty()) {
                diag_.error(c.loc, "thread_context has one function, thread_context.current()");
                break;
            }
            auto call = std::make_unique<CallExpr>(c.loc, "thread_context.current");
            e = std::move(call);
            checkExpr(e);
            break;
        }
        if (enumFunction(c)) break;
        if (c.method == "start" && c.args.size() >= 1 && c.args[0]->kind == ExprKind::Member) {
            // t.start(w.run): w.run names a method; check only w here, checkSyncMethod checks the rest
            auto& m = static_cast<MemberExpr&>(*c.args[0]);
            checkExpr(c.object);
            if (c.object->type && c.object->type->kind == TypeKind::Thread) {
                checkExpr(m.object);
                const Type* st = m.object->type;
                if (st && st->isStruct() && st->structDecl->findField(m.member) < 0) {
                    c.startMethod = st->structDecl->findMethod(m.member);
                    if (c.startMethod) {
                        checkSyncMethod(e);
                        break;
                    }
                }
                diag_.error(m.loc, "t.start(x.name) needs a method of x's struct, as in t.start(worker.run)");
                break;
            }
        } else {
            checkExpr(c.object);
        }
        if (c.object->type && c.object->type->isSync()) {
            checkSyncMethod(e);
            break;
        }
        if (c.object->type && c.object->type->isPointer() && (c.method == "member" || c.method == "item")) {
            // p.member(i), p.item(i): a pointer to a field or item of p's object, typed as reflection says (empty if
            // there's no such field or item, or p is empty)
            for (auto& a : c.args) checkExpr(a);
            if (c.args.size() != 1) {
                diag_.error(c.loc, "'." + c.method + "()' expects 1 argument (the " +
                                       (c.method == "member" ? "field's index in p.type.members" : "item's index") +
                                       "), got " + std::to_string(c.args.size()));
                break;
            }
            if (!c.args[0]->type || !coerce(c.args[0], Type::i32(), "the index of '." + c.method + "()'")) break;
            c.pointerMethod = c.method == "member" ? MethodCallExpr::PointerMethod::Member : MethodCallExpr::PointerMethod::Item;
            module_->usesPointerMethods = true;
            module_->usesReflection = module_->usesStrings = module_->usesArrays = true;
            c.type = Type::pointer();
            break;
        }
        if (!c.object->type) {
            for (auto& a : c.args) checkExpr(a);
            break;
        }
        if ((c.object->type->isArray() || c.object->type->isGrowable() || c.object->type->isHashTable()) &&
            (c.method == "capacity" || (c.method == "size" && !c.object->type->isString()))) {
            // (A string's size() works on any string, a literal or temporary too, so it's a string method below.)
            // a.size() and a.capacity(): read-only i32s, kept as a MemberExpr for IrGen. A static array has no capacity.
            for (auto& a : c.args) checkExpr(a);
            if (c.method == "capacity" && c.object->type->isArray()) {
                diag_.error(c.loc, "a static array (" + c.object->type->name + ") has no capacity(); its size() is fixed");
                break;
            }
            if (!c.args.empty()) {
                diag_.error(c.loc, "'." + c.method + "()' expects 0 argument(s), got " + std::to_string(c.args.size()));
                break;
            }
            if (c.object->type->isString() && !isLValue(*c.object)) {
                diag_.error(c.loc, "'.capacity()' needs a string variable, field or element");
                break;
            }
            auto mem = std::make_unique<MemberExpr>(c.loc, std::move(c.object), c.method);
            mem->arrayProp = c.method == "size" ? 0 : 1;
            mem->type = Type::i32();
            e = std::move(mem);
            break;
        }
        if ((c.object->type->isArray() || c.object->type->isGrowable()) && c.object->cat == ValueCat::ReadOnly &&
            !(c.object->type->isString() && (c.method == "size" || c.method == "hash" || c.method == "lower" ||
                                             c.method == "ends_with" || isStringCall(c.method)))) {
            for (auto& a : c.args) checkExpr(a);
            diag_.error(c.loc, "reflection data is read-only; '." + c.method + "()' can't change it");
            break;
        }
        if (c.object->type->isArray() || c.object->type->isDynArray() ||
            (c.object->type->isString() && c.method != "size" &&
             containerMethodArgs(Type::array(Type::u8(), 0, true), c.method) >= 0)) {
            // Dynamic arrays (and strings, which are array<u8>s) have built-in methods; their counts and
            // indexes are i32 like size().
            using AM = MethodCallExpr::ArrayMethod;
            static const struct { const char* name; AM m; int args; } methods[] = {
                {"set_size", AM::SetSize, 1}, {"set_capacity", AM::SetCapacity, 1}, {"insert", AM::Insert, 2},
                {"append", AM::Append, 1},   {"remove", AM::Remove, 1},           {"remove_unordered", AM::RemoveUnordered, 1},
                {"clear", AM::Clear, 0},     {"free", AM::Free, 0},                   {"sort", AM::Sort, 1},
            };
            const Type* at = c.object->type;
            int nargs = -1;
            for (auto& m : methods)
                if (c.method == m.name) {
                    c.arrayMethod = m.m;
                    nargs = m.args;
                }
            for (size_t i = 0; i < c.args.size(); ++i)
                if (c.args[i]->kind != ExprKind::InitList && c.args[i]->kind != ExprKind::Lambda) checkExpr(c.args[i]);
            if (c.arrayMethod == AM::None) {
                diag_.error(c.loc, c.method.empty() ? "an array can't be called like a function"
                                                    : "arrays have no method '" + c.method + "'; " +
                                                          (at->isArray() ? "a static array has size() and sort(...), and dynamic arrays have "
                                                                         : "they have ") +
                                                          containerMethodList(Type::array(at->elem, 0, true)));
                break;
            }
            if (at->isArray() && c.arrayMethod != AM::Sort) {
                diag_.error(c.loc, "'." + c.method + "()' only works on dynamic arrays (array<T>), and this is a " + at->name);
                break;
            }
            if (!isLValue(*c.object)) {
                diag_.error(c.loc, std::string(at->isString() ? "'." + c.method + "()' changes the string, so it" : "array methods") +
                                       " can only be called on variables, fields or references");
                break;
            }
            if (static_cast<int>(c.args.size()) != nargs) {
                diag_.error(c.loc, "'." + c.method + "()' expects " + std::to_string(nargs) + " argument(s), got " +
                                       std::to_string(c.args.size()));
                break;
            }
            if (c.arrayMethod == AM::Sort) {
                if (checkSortCompare(c.args[0], at->elem)) c.type = Type::voidTy();
                break;
            }
            for (size_t i = 0; i < c.args.size(); ++i) {
                if (c.args[i]->kind == ExprKind::Lambda) {
                    diag_.error(c.args[i]->loc, "a lambda can't be argument " + std::to_string(i + 1) + " of '." + c.method + "()'");
                    continue;
                }
                bool isValue = (c.arrayMethod == AM::Insert && i == 1) || c.arrayMethod == AM::Append;
                std::string what = "argument " + std::to_string(i + 1) + " of '." + c.method + "()'";
                if (c.args[i]->kind == ExprKind::InitList) {
                    if (isValue) checkInitList(c.args[i], at->elem, what);
                    else diag_.error(c.args[i]->loc, "a { ... } list can't be " + what);
                } else if (c.args[i]->type)
                    coerce(c.args[i], isValue ? at->elem : Type::i32(), what);
            }
            c.type = Type::voidTy();
            break;
        }
        if (c.object->type->isHandle()) { // f.is_open(): is the file (or dir) open?
            for (auto& a : c.args) checkExpr(a);
            if (c.method != "is_open" || !c.args.empty()) {
                diag_.error(c.loc, c.object->type->name + "s have one method, is_open()");
                break;
            }
            SourceLoc loc = c.loc;
            e = std::make_unique<ValidExpr>(loc, std::move(c.object));
            e->type = Type::boolean();
            break;
        }
        if (c.object->type->isHashTable()) {
            // t.insert(hash, item), t.find(hash), t.contains(hash), t.remove(hash), t.clear(), t.free()
            using HM = MethodCallExpr::HashMethod;
            static const struct { const char* name; HM m; int args; } methods[] = {
                {"insert", HM::Insert, 2}, {"find", HM::Find, 1},   {"contains", HM::Contains, 1},
                {"remove", HM::Remove, 1}, {"clear", HM::Clear, 0}, {"free", HM::Free, 0},
            };
            const Type* ht = c.object->type;
            int nargs = -1;
            for (auto& m : methods)
                if (c.method == m.name) {
                    c.hashMethod = m.m;
                    nargs = m.args;
                }
            bool listItem = c.hashMethod == HM::Insert && c.args.size() == 2 && c.args[1]->kind == ExprKind::InitList;
            for (size_t i = 0; i < c.args.size(); ++i)
                if (!(listItem && i == 1)) checkExpr(c.args[i]);
            if (c.hashMethod == HM::None) {
                diag_.error(c.loc, c.method.empty() ? "a hashtable can't be called like a function"
                                                    : "hashtables have no method '" + c.method +
                                                          "'; they have insert, find, contains, remove, clear and free");
                break;
            }
            bool reads = c.hashMethod == HM::Find || c.hashMethod == HM::Contains; // a returned table can be looked in
            if (!isLValue(*c.object) && !(reads && isResultPart(*c.object))) {
                diag_.error(c.loc, "hashtable methods can only be called on variables or references");
                break;
            }
            if (static_cast<int>(c.args.size()) != nargs) {
                diag_.error(c.loc, "'." + c.method + "()' expects " + std::to_string(nargs) + " argument(s), got " +
                                       std::to_string(c.args.size()));
                break;
            }
            if (nargs >= 1 && c.args[0]->type)
                coerce(c.args[0], Type::i64(), "the hash (argument 1) of '." + c.method + "()'");
            if (c.hashMethod == HM::Insert) {
                std::string what = "the item (argument 2) of '.insert()'";
                if (ht->elemIsRef) {
                    if (listItem) diag_.error(c.args[1]->loc, "a hashtable of references needs a variable or field to refer to, not a { ... } list");
                    else bindReference(c.args[1], ht->elem, what);
                } else if (listItem) {
                    checkInitList(c.args[1], ht->elem, what);
                } else if (c.args[1]->type) {
                    coerce(c.args[1], ht->elem, what);
                }
            }
            c.type = c.hashMethod == HM::Find                                 ? ht->elem
                     : c.hashMethod == HM::Contains || c.hashMethod == HM::Remove ? Type::boolean()
                                                                              : Type::voidTy();
            break;
        }
        if (c.object->type->isString() && isStringCall(c.method)) {
            checkStringCall(e);
            break;
        }
        if (c.object->type->isString()) {
            // s.size(), s.hash(), s.lower(), s.ends_with(x): on any string, a literal or temporary too
            using SM = MethodCallExpr::StringMethod;
            static const struct { const char* name; SM m; int args; } methods[] = {
                {"size", SM::Size, 0}, {"hash", SM::Hash, 0}, {"lower", SM::Lower, 0}, {"ends_with", SM::EndsWith, 1},
                {"cstr", SM::CStr, 0}};
            int nargs = -1;
            for (auto& m : methods)
                if (c.method == m.name) {
                    c.stringMethod = m.m;
                    nargs = m.args;
                }
            for (auto& a : c.args) checkExpr(a);
            if (c.stringMethod == SM::None) {
                diag_.error(c.loc, c.method.empty() ? "a string can't be called like a function"
                                                    : "strings have no method '" + c.method + "'; they have " +
                                                          containerMethodList(Type::string()));
                break;
            }
            if (static_cast<int>(c.args.size()) != nargs) {
                diag_.error(c.loc, "'." + c.method + "()' expects " + std::to_string(nargs) + " argument(s), got " +
                                       std::to_string(c.args.size()));
                break;
            }
            if (nargs == 1 && c.args[0]->type) coerce(c.args[0], Type::string(), "the argument of '.ends_with()'");
            // s.cstr() writes a 0 after the bytes (growing the buffer if needed) and gives their address (an empty
            // string with no buffer gives the address of its null data field, which reads as ""),
            // so the string must outlive the pointer: a temporary would be freed straight away.
            if (c.stringMethod == SM::CStr && !isLValue(*c.object)) {
                diag_.error(c.loc, "'.cstr()' needs a string variable, field or element; a literal or temporary string "
                                   "is freed straight away, so copy it into a variable first");
                break;
            }
            c.type = c.stringMethod == SM::CStr ? Type::rawptr()
                     : c.stringMethod == SM::Size ? Type::i32()
                     : c.stringMethod == SM::Hash ? Type::i64()
                     : c.stringMethod == SM::Lower ? Type::string()
                                                   : Type::boolean();
            break;
        }
        if (c.object->type->isFunction()) {
            // cb(args): call a function value through its action pointer.
            if (!c.method.empty()) {
                diag_.error(c.loc, "'." + c.method + "()' called on a function value; call it directly with ()");
                break;
            }
            c.fn = &c.object->type->funcDecl->sig;
            checkArgs(c.args, *c.fn, c.loc);
            c.type = c.fn->ret.type ? c.fn->ret.type : Type::i32();
            break;
        }
        if (c.object->type->isInterface()) { // s.area(): through the vtable, on s's object
            const StructDecl* in = c.object->type->structDecl;
            c.fn = c.method.empty() ? nullptr : in->findMethod(c.method);
            if (!c.fn) {
                std::string list;
                for (size_t i = 0; i < in->methods.size(); ++i) list += (i ? ", " : "") + in->methods[i]->name;
                diag_.error(c.loc, c.method.empty() ? "an interface value can't be called like a function; call one of its methods"
                                                    : "interface '" + in->name + "' has no method '" + c.method + "'" +
                                                          (list.empty() ? std::string() : "; it has " + list));
                for (auto& a : c.args) checkExpr(a);
                break;
            }
            checkArgs(c.args, *c.fn, c.loc);
            c.type = c.fn->ret.type ? c.fn->ret.type : Type::i32();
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
        if (!isLValue(*c.object) && !isResultPart(*c.object)) {
            diag_.error(c.loc, "methods can only be called on variables or fields for now");
            break;
        }
        StructDecl* sd = c.object->type->structDecl;
        if (c.method.empty()) {
            diag_.error(c.loc, "a struct value of type '" + sd->name + "' can't be called like a function; "
                               "call one of its methods, e.g. obj.method()");
            for (auto& a : c.args) checkExpr(a);
            break;
        }
        c.fn = sd->findMethod(c.method);
        if (int fi = sd->findField(c.method); !c.fn && fi >= 0 && sd->fields[fi].type.type &&
                                               sd->fields[fi].type.type->isFunction()) {
            // job.work(): call the function value in field work
            SourceLoc loc = c.loc;
            auto mem = std::make_unique<MemberExpr>(loc, std::move(c.object), c.method);
            auto call = std::make_unique<MethodCallExpr>(loc, std::move(mem), "");
            call->args = std::move(c.args);
            e = std::move(call);
            checkExpr(e);
            break;
        }
        if (!c.fn) {
            if (sd->findField(c.method) >= 0)
                diag_.error(c.loc, "'" + c.method + "' is a field of '" + sd->name + "', not a method");
            else
                diag_.error(c.loc, "struct '" + sd->name + "' has no method '" + c.method + "'");
            for (auto& a : c.args) checkExpr(a);
            break;
        }
        checkArgs(c.args, *c.fn, c.loc);
        c.type = c.fn->ret.type ? c.fn->ret.type : Type::i32();
        break;
    }

    case ExprKind::Index: {
        auto& ix = static_cast<IndexExpr&>(*e);
        checkExpr(ix.object);
        checkExpr(ix.index);
        if (!ix.object->type || !ix.index->type) break;
        const Type* at = ix.object->type;
        if (at->isStruct()) {
            callOperator(e, "[]", {&ix.object, &ix.index});
            break;
        }
        if (at->isString() && !isLValue(*ix.object) && !isResultPart(*ix.object)) { // s[i]: byte i, a u8, like an array<u8>'s element
            diag_.error(ix.loc, "'[...]' needs a string variable, field or element; store this string in a variable first");
            break;
        }
        if (!at->isArray() && !at->isGrowable()) {
            diag_.error(ix.loc, "'[...]' needs an array, not " + at->name);
            break;
        }
        if (!ix.index->type->isInteger()) {
            diag_.error(ix.index->loc, "an array index must be an integer, not " + ix.index->type->name);
            break;
        }
        // A constant index into a static array is checked now; everything else is checked when it runs.
        ConstValue cv;
        if (at->isArray() && evalConstant(*ix.index, cv, nullptr)) {
            bool neg = cv.i < 0 && ix.index->type->isSigned;
            if (neg || static_cast<uint64_t>(cv.i) >= at->count) {
                diag_.error(ix.index->loc, "index " + constText(cv.i, ix.index->type) + " is out of range for " +
                                               at->name + " (0 to " + std::to_string(at->count - 1) + ")");
                break;
            }
            ix.constIndex = true;
        }
        ix.type = at->elem;
        break;
    }

    case ExprKind::InitList:
        diag_.error(e->loc, "a { ... } list can only initialise or be assigned to an array or a struct");
        break;

    case ExprKind::EnumValue: break; // made by Sema, already typed
    case ExprKind::Reflect:
    case ExprKind::Valid:
    case ExprKind::PtrDeref:
    case ExprKind::Iface:
    case ExprKind::Format: break;

    case ExprKind::Lambda:
        diag_.error(e->loc, "a lambda can only be stored in a variable of a function type, e.g. "
                            "'Callback cb = [x] (i32 p) { return p + x; };'");
        break;
    }
}

// ---------------------------------------------------------------------- lambdas

// True if `name` is a variable of an enclosing function that a lambda body could capture.
bool Sema::capturable(const std::string& name) const {
    for (auto& st : outer_) {
        for (auto& scope : st.scopes)
            if (scope.count(name)) return true;
        if (st.fn && st.fn->owner && st.fn->owner->findField(name) >= 0) return true;
    }
    return false;
}

// "array<i32,3> a = { 1, 2, 3 };" -- a static array needs exactly N values; a dynamic array takes any number.
// Nested lists initialise arrays of arrays.
bool Sema::checkInitList(ExprPtr& e, const Type* to, const std::string& target) {
    auto& l = static_cast<InitListExpr&>(*e);
    if (!to) return false;
    if (to->kind == TypeKind::Semaphore) { // { count, max }: the starting count, and the most it can hold (0: no limit)
        l.type = to;
        bool ok = l.items.size() <= 2;
        if (!ok) diag_.error(l.loc, "a semaphore's { ... } list is { count, max }");
        for (size_t i = 0; i < l.items.size() && ok; ++i) {
            checkExpr(l.items[i]);
            ok = coerce(l.items[i], Type::i32(), i == 0 ? "a semaphore's count" : "a semaphore's max") && ok;
        }
        return ok;
    }
    if (to->isStruct()) { // { a, b }: the fields in order; any left out keep their default values
        StructDecl* sd = to->structDecl;
        if (sd->builtin) {
            diag_.error(l.loc, to->name + " is read-only reflection data and can't be made with { ... }");
            return false;
        }
        l.type = to;
        bool ok = true;
        if (sd->isUnion && l.items.size() > 1) { // { v } sets the first field; the rest of the bytes are 0
            diag_.error(l.loc, "a { ... } list for union '" + sd->name + "' can only set its first field (" +
                                   sd->fields[0].name + "); set another field by name after");
            return false;
        }
        if (l.items.size() > sd->fields.size()) {
            diag_.error(l.loc, "struct '" + sd->name + "' has " + std::to_string(sd->fields.size()) +
                                   " field(s), but the list has " + std::to_string(l.items.size()) + " values");
            return false;
        }
        for (size_t i = 0; i < l.items.size(); ++i) {
            const FieldDecl& f = sd->fields[i];
            std::string what = "field '" + f.name + "' of " + target;
            if (f.type.isRef) { // { 1, other }: a reference field refers to the item (nullptr leaves it empty)
                checkExpr(l.items[i]);
                ok = bindReference(l.items[i], f.type.type, what, f.type.isVolatile) && ok;
                continue;
            }
            if (l.items[i]->kind == ExprKind::InitList) {
                ok = checkInitList(l.items[i], f.type.type, what) && ok;
                continue;
            }
            if (l.items[i]->kind == ExprKind::Lambda) { // { "add", [k] (i32 x) { ... } }: a function-value field
                ok = storeLambda(l.items[i], f.type.type, what) && ok;
                continue;
            }
            checkExpr(l.items[i]);
            ok = coerce(l.items[i], f.type.type, what) && ok;
        }
        return ok;
    }
    if (!to->isArray() && !to->isDynArray()) {
        diag_.error(l.loc, "a { ... } list can only initialise an array or a struct, and " + target + " has type " +
                               to->name);
        return false;
    }
    l.type = to;
    bool ok = true;
    if (to->isArray() && l.items.size() != to->count) {
        diag_.error(l.loc, to->name + " needs exactly " + std::to_string(to->count) + " value(s), but the list has " +
                               std::to_string(l.items.size()));
        ok = false;
    }
    for (size_t i = 0; i < l.items.size(); ++i) {
        std::string what = "element " + std::to_string(i) + " of " + target;
        if (l.items[i]->kind == ExprKind::InitList) {
            ok = checkInitList(l.items[i], to->elem, what) && ok;
            continue;
        }
        checkExpr(l.items[i]);
        ok = coerce(l.items[i], to->elem, what) && ok;
    }
    return ok;
}

// "Callback cb = [x] (i32 p) { ... };" or "cb = [x] ...;"
// a.sort(less): less(x, y) returns true when x belongs before y. It's a function value or a lambda taking two
// elements, each as T &item or T item (T is the element type), and returning bool. A lambda passed straight in
// gets a function type made to match its parameters. Returns true if the comparison is usable.
bool Sema::checkSortCompare(ExprPtr& e, const Type* elem) {
    auto spellRef = [](const TypeRef& t) { return (t.type ? t.type->name : t.name) + (t.isRef ? " &" : ""); };
    const std::string want = "(" + elem->name + " &a, " + elem->name + " &b) or (" + elem->name + " a, " + elem->name +
                             " b), returning bool";
    if (e->kind == ExprKind::Lambda) {
        auto& l = static_cast<LambdaExpr&>(*e);
        if (l.fn->params.size() != 2) {
            diag_.error(l.loc, "sort's lambda compares two elements, so it takes " + want + "; this one takes " +
                                   std::to_string(l.fn->params.size()) + " parameter(s)");
            return false;
        }
        bool refA = l.fn->params[0].type.isRef, refB = l.fn->params[1].type.isRef;
        if ((!refA || !refB) && (needsDrop(elem) || noCopy(elem))) {
            diag_.error(l.loc, "sort's lambda must take " + elem->name + " by reference (" + elem->name + " &a, " +
                                   elem->name + " &b): " + elem->name + " isn't copied for each comparison");
            return false;
        }
        const Type* ft = nullptr;
        for (auto& h : module_->hiddenFuncTypes) {
            auto& ps = h->sig.params;
            if (ps[0].type.type == elem && ps[0].type.isRef == refA && ps[1].type.isRef == refB) ft = &h->type;
        }
        if (!ft) {
            auto f = std::make_unique<FuncTypeDecl>();
            f->name = "sort comparison";
            f->loc = l.loc;
            f->sig.name = f->name;
            f->sig.ret = typeRefOf(Type::boolean());
            for (bool r : {refA, refB}) {
                Param p;
                p.type = typeRefOf(elem);
                p.type.isRef = r;
                f->sig.params.push_back(std::move(p));
            }
            f->type.kind = TypeKind::Function;
            f->type.name = "function bool(" + spellRef(f->sig.params[0].type) + ", " + spellRef(f->sig.params[1].type) + ")";
            f->type.llvmName = "%vizc.fn";
            f->type.bits = 256;
            f->type.align = 8;
            f->type.funcDecl = f.get();
            ft = &f->type;
            module_->hiddenFuncTypes.push_back(std::move(f));
        }
        storeLambda(e, ft, "sort's comparison");
    } else {
        checkExpr(e);
        if (!e->type) return false;
        if (!e->type->isFunction()) {
            diag_.error(e->loc, "sort takes a lambda or function value that compares two elements, " + want + ", not " +
                                    e->type->name);
            return false;
        }
        if (!isLValue(*e) && !isResultPart(*e)) {
            diag_.error(e->loc, "sort needs a function value stored in a variable or field, or a lambda");
            return false;
        }
    }
    const FuncDecl& sig = e->type->funcDecl->sig;
    bool ok = sig.params.size() == 2 && sig.ret.type == Type::boolean() && !sig.ret.isRef;
    for (auto& p : sig.params) ok = ok && p.type.type == elem;
    if (!ok) {
        std::string got;
        for (size_t i = 0; i < sig.params.size(); ++i) got += (i ? ", " : "") + spellRef(sig.params[i].type);
        diag_.error(e->loc, "sort calls '" + sig.name + "' to compare two elements, so it must take " + want + ", but it takes (" +
                                got + ") and returns " + spellRef(sig.ret));
        return false;
    }
    for (auto& p : sig.params)
        if (!p.type.isRef && (needsDrop(elem) || noCopy(elem))) {
            diag_.error(e->loc, "sort's comparison must take " + elem->name + " by reference (" + elem->name +
                                    " &a, " + elem->name + " &b): " + elem->name + " isn't copied for each comparison");
            return false;
        }
    return true;
}

bool Sema::storeLambda(ExprPtr& e, const Type* to, const std::string& target) {
    if (!to) return false;
    if (!to->isFunction()) {
        diag_.error(e->loc, "a lambda can only be stored in a variable of a function type, and " + target +
                                " has type " + to->name);
        return false;
    }
    auto& l = static_cast<LambdaExpr&>(*e);
    if (l.fn->irName.empty()) checkLambda(l, to); // once, though the call it's in can be checked again, as StringLit's can
    return true;
}

void Sema::checkLambda(LambdaExpr& l, const Type* fnType) {
    l.type = fnType;
    const FuncDecl& sig = fnType->funcDecl->sig;
    FuncDecl& fn = *l.fn;
    std::string outerName = curFn_ ? curFn_->irName.substr(1) : std::string("global");
    fn.irName = "@" + outerName + ".lambda." + std::to_string(++lambdaCount_);
    if (!l.captures.empty()) l.envType = "%" + fn.irName.substr(1) + ".env";

    // Captures are copied by value, in the enclosing function, when the lambda is created.
    unsigned offset = 0, index = 0;
    for (size_t i = 0; i < l.captures.size(); ++i) {
        Capture& c = l.captures[i];
        bool dup = false;
        for (size_t j = 0; j < i; ++j) dup |= l.captures[j].name == c.name;
        if (dup) {
            diag_.error(c.loc, "'" + c.name + "' is captured twice");
            continue;
        }
        ExprPtr v = std::make_unique<VarRefExpr>(c.loc, c.name);
        checkExpr(v); // a bare field name inside a method captures this.field
        if (!v->type) continue;
        if (noCopy(v->type)) {
            diag_.error(c.loc, "'" + c.name + "' can't be captured: " + v->type->name +
                                   " can't be copied. Capture a pointer to it (pointer p := " + c.name + ";) and bind a "
                                   "reference to that inside the lambda");
            continue;
        }
        unsigned a = typeAlign(v->type);
        c.offset = (offset + a - 1) / a * a;
        offset = c.offset + typeSize(v->type);
        c.sym.name = c.name;
        c.sym.type = v->type;
        c.sym.storage = VarSymbol::Storage::Capture;
        c.sym.captureIndex = index++;
        c.sym.envType = l.envType;
        c.value = std::move(v);
    }
    l.dataSize = offset;
    for (auto& c : l.captures) l.onHeap |= gAmiga && c.sym.type && needsDrop(c.sym.type); // a string is only 12 bytes there
    l.onHeap |= offset > 15; // bytes 0..14 hold small captures, byte 15 marks them as inline

    // The lambda must match its function type exactly.
    if (l.hasRet) {
        if (resolveType(fn.ret, "a return type", true, fn.ret.isRef, true) && sig.ret.type &&
            (fn.ret.type != sig.ret.type || fn.ret.isRef != sig.ret.isRef))
            diag_.error(fn.ret.loc, "lambda returns " + fn.ret.type->name + (fn.ret.isRef ? "&" : "") + " but '" +
                                        sig.name + "' returns " + sig.ret.type->name + (sig.ret.isRef ? "&" : ""));
    } else {
        fn.ret = sig.ret;
    }
    auto spell = [](const TypeRef& t) { return (t.isVolatile ? "volatile " : "") + (t.type ? t.type->name : t.name) + (t.isRef ? "&" : ""); };
    for (size_t i = 0; i < fn.params.size(); ++i) {
        auto& p = fn.params[i];
        resolveType(p.type, "a parameter type", false, p.type.isRef, true);
        if (p.type.type && !p.type.isRef && noCopy(p.type.type))
            diag_.error(p.loc, p.type.type->name + " can't be copied, so it can't be passed by value; pass it by reference "
                               "(" + p.type.type->name + " &" + p.name + ")");
        for (size_t j = 0; j < i; ++j)
            if (fn.params[j].name == p.name) diag_.error(p.loc, "duplicate parameter '" + p.name + "'");
        if (i < sig.params.size() && p.type.type && sig.params[i].type.type &&
            (p.type.type != sig.params[i].type.type || p.type.isRef != sig.params[i].type.isRef ||
             p.type.isVolatile != sig.params[i].type.isVolatile))
            diag_.error(p.loc, "lambda parameter '" + p.name + "' is " + spell(p.type) + " but '" + sig.name +
                                   "' expects " + spell(sig.params[i].type));
    }
    if (fn.params.size() != sig.params.size())
        diag_.error(l.loc, "lambda takes " + std::to_string(fn.params.size()) + " parameter(s) but '" + sig.name +
                               "' takes " + std::to_string(sig.params.size()));

    // The body is checked like a separate function that sees only its captures, parameters and globals.
    outer_.push_back({std::move(scopes_), std::move(localNameCounts_), curFn_, afterReturn_, warnedUnreachable_,
                      std::move(breakTargets_)});
    breakTargets_.clear(); // break can't leave the lambda
    checkFunction(fn, &l.captures);
    FnState& st = outer_.back();
    breakTargets_ = std::move(st.breakTargets);
    scopes_ = std::move(st.scopes);
    localNameCounts_ = std::move(st.localNameCounts);
    curFn_ = st.fn;
    afterReturn_ = st.afterReturn;
    warnedUnreachable_ = st.warnedUnreachable;
    outer_.pop_back();
    module_->lambdas.push_back(&l);
}

// ----------------------------------------------------------- constant folding

static void wrapTo(ConstValue& v, const Type* t) {
    switch (t->kind) {
    case TypeKind::I8: v.i = static_cast<int8_t>(static_cast<uint8_t>(v.i)); break;
    case TypeKind::U8: v.i = static_cast<uint8_t>(v.i); break;
    case TypeKind::I16: v.i = static_cast<int16_t>(static_cast<uint16_t>(v.i)); break;
    case TypeKind::U16: v.i = static_cast<uint16_t>(v.i); break;
    case TypeKind::Enum: wrapTo(v, t->elem ? t->elem : Type::i32()); break; // its integer type
    case TypeKind::I32: v.i = static_cast<int32_t>(static_cast<uint32_t>(v.i)); break;
    case TypeKind::U32: v.i = static_cast<uint32_t>(v.i); break;
    case TypeKind::F32: v.f = static_cast<double>(static_cast<float>(v.f)); break;
    default: break; // i64 and u64 are held as their 64-bit pattern
    }
}

bool evalConstant(const Expr& e, ConstValue& out, Diagnostics* diag) {
    switch (e.kind) {
    case ExprKind::EnumValue:
        out = {false, static_cast<const EnumValueExpr&>(e).value, 0.0};
        return true;
    case ExprKind::IntLit:
        out = {false, static_cast<const IntLitExpr&>(e).value, 0.0};
        return true;
    case ExprKind::FloatLit:
        out = {true, 0, static_cast<const FloatLitExpr&>(e).value};
        return true;
    case ExprKind::BoolLit:
        out = {false, static_cast<const BoolLitExpr&>(e).value ? 1 : 0, 0.0};
        return true;
    case ExprKind::NullPtr: // a null rawptr
        out = {false, 0, 0.0};
        return true;
    case ExprKind::Unary: {
        if (!evalConstant(*static_cast<const UnaryExpr&>(e).operand, out, diag)) return false;
        if (static_cast<const UnaryExpr&>(e).op == Tok::Bang) out.i = !out.i;
        else if (static_cast<const UnaryExpr&>(e).op == Tok::Tilde) {
            out.i = ~out.i;
            if (e.type) wrapTo(out, e.type);
        } else if (out.isFloat) out.f = -out.f;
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
        if (t->isBool()) {
            out = {false, v.i != 0 ? 1 : 0, 0.0};
            return true;
        }
        if (t->isFloat()) {
            bool fromU64 = c.operand->type && c.operand->type->kind == TypeKind::U64;
            double d = v.isFloat ? v.f
                       : fromU64 ? static_cast<double>(static_cast<uint64_t>(v.i))
                                 : static_cast<double>(v.i);
            out = {true, 0, d};
            wrapTo(out, t);
        } else if (v.isFloat) {
            double lo = static_cast<double>(intMin(t));
            double hi = static_cast<double>(intMax(t)); // rounds up to 2^n for 64-bit types, so compare with >=
            double tv = std::trunc(v.f);
            if (std::isnan(v.f) || tv < lo || tv >= hi + (t->bits < 64 ? 1.0 : 0.0)) {
                if (diag) diag->error(e.loc, "constant " + std::to_string(v.f) + " is out of range for " + t->name);
                return false;
            }
            out = {false, t->kind == TypeKind::U64 ? static_cast<int64_t>(static_cast<uint64_t>(tv))
                                                   : static_cast<int64_t>(tv), 0.0};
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
        if (isLogical(b.op)) {
            out = {false, b.op == Tok::AndAnd ? (l.i && r.i) : (l.i || r.i), 0.0};
            return true;
        }
        if (isComparison(b.op)) {
            const Type* t = b.lhs->type;
            int c;
            if (l.isFloat) c = l.f < r.f ? -1 : l.f > r.f ? 1 : l.f == r.f ? 0 : 2; // 2: unordered (nan)
            else if (t && !t->isSigned && !t->isBool()) {
                uint64_t lu = static_cast<uint64_t>(l.i), ru = static_cast<uint64_t>(r.i);
                c = lu < ru ? -1 : lu > ru ? 1 : 0;
            } else c = l.i < r.i ? -1 : l.i > r.i ? 1 : 0;
            bool v = false;
            switch (b.op) {
            case Tok::EqEq: v = c == 0; break;
            case Tok::NotEq: v = c != 0; break;
            case Tok::Less: v = c == -1; break;
            case Tok::Greater: v = c == 1; break;
            case Tok::LessEq: v = c == -1 || c == 0; break;
            case Tok::GreaterEq: v = c == 1 || c == 0; break;
            default: break;
            }
            out = {false, v ? 1 : 0, 0.0};
            return true;
        }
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
            wrapTo(out, e.type);
            return true;
        }
        out.isFloat = false;
        bool isUnsigned = !e.type->isSigned;
        if ((b.op == Tok::Slash || b.op == Tok::Percent) && r.i == 0) {
            if (diag) diag->error(b.loc, "division by zero in constant expression");
            return false;
        }
        uint64_t lu = static_cast<uint64_t>(l.i), ru = static_cast<uint64_t>(r.i);
        if (b.op == Tok::Shl || b.op == Tok::Shr) {
            unsigned bits = e.type->bits;
            uint64_t n = static_cast<uint8_t>(r.i);
            if (b.op == Tok::Shl) out.i = n >= bits ? 0 : static_cast<int64_t>(lu << n);
            else if (e.type->isSigned) out.i = n >= bits ? (l.i < 0 ? -1 : 0) : (l.i >> n);
            else out.i = n >= bits ? 0 : static_cast<int64_t>(lu >> n);
            wrapTo(out, e.type);
            return true;
        }
        switch (b.op) {
        case Tok::Plus: out.i = static_cast<int64_t>(lu + ru); break;
        case Tok::Minus: out.i = static_cast<int64_t>(lu - ru); break;
        case Tok::Star: out.i = static_cast<int64_t>(lu * ru); break;
        case Tok::Slash: // INT64_MIN / -1 wraps like the hardware result instead of being undefined here
            out.i = isUnsigned ? static_cast<int64_t>(lu / ru)
                    : r.i == -1 ? static_cast<int64_t>(0ull - lu) : l.i / r.i;
            break;
        case Tok::Percent:
            out.i = isUnsigned ? static_cast<int64_t>(lu % ru) : r.i == -1 ? 0 : l.i % r.i;
            break;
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

// ---------------------------------------------------------------- switch

// switch (value) { case a: ... default: ... };  value is an integer, an enum or a string, and each case value a
// constant of that type (a string literal for a string), with no value twice.
void Sema::checkSwitch(SwitchStmt& sw) {
    checkExpr(sw.value);
    const Type* t = sw.value->type;
    if (t && !t->isString() && !requireValue(*sw.value, "the switch value")) t = nullptr;
    if (t && !t->isInteger() && !t->isEnum() && !t->isString()) {
        diag_.error(sw.value->loc, "switch needs an integer, an enum or a string, not " + t->name +
                                       (t->isBool() ? "; use if" : ""));
        t = nullptr;
    }
    std::map<int64_t, SourceLoc> seen;
    std::map<std::string, SourceLoc> seenStrings;
    const SwitchStmt::Case* defaultCase = nullptr;
    auto dup = [&](SourceLoc at, SourceLoc first, const std::string& what) {
        diag_.error(at, "case " + what + " is already used at line " + std::to_string(first.line));
    };
    bool before = afterReturn_, all = true;
    for (auto& c : sw.cases) {
        if (c.isDefault) {
            if (defaultCase)
                diag_.error(c.loc, "switch has two defaults (the other is at line " + std::to_string(defaultCase->loc.line) + ")");
            defaultCase = &c;
        }
        for (auto& v : c.values) {
            if (t && t->isString()) {
                if (v->kind != ExprKind::StringLit) {
                    diag_.error(v->loc, "a case of a string switch must be a string literal, as in case \"stop\":");
                    continue;
                }
                checkExpr(v);
                auto& lit = static_cast<StringLitExpr&>(*v);
                auto [it, fresh] = seenStrings.emplace(lit.value, v->loc);
                if (!fresh) dup(v->loc, it->second, "\"" + lit.value + "\"");
                continue;
            }
            checkExpr(v);
            if (!t || !v->type) continue;
            if (!coerce(v, t, "case value")) continue;
            ConstValue cv;
            if (!evalConstant(*v, cv, nullptr) || cv.isFloat) {
                diag_.error(v->loc, std::string("a case value must be a constant: ") +
                                        (t->isEnum() ? "an enum value, as in case " + t->name + "." +
                                                           (t->enumDecl && !t->enumDecl->entries.empty()
                                                                ? t->enumDecl->entries[0].name : std::string("value")) + ":"
                                                     : std::string("a literal, as in case 3:")));
                continue;
            }
            if (t->isInteger()) wrapTo(cv, t);
            c.consts.push_back(cv.i);
            auto [it, fresh] = seen.emplace(cv.i, v->loc);
            if (!fresh) {
                std::string shown = t->isSigned ? std::to_string(cv.i) : std::to_string(static_cast<uint64_t>(cv.i));
                if (t->isEnum() && t->enumDecl)
                    for (auto& e : t->enumDecl->entries)
                        if (e.value == cv.i) { shown = t->name + "." + e.name; break; }
                dup(v->loc, it->second, shown);
            }
        }
        afterReturn_ = false;
        breakTargets_.emplace_back();
        checkBlock(*c.body, true);
        bool broken = breakTargets_.back().broken;
        breakTargets_.pop_back();
        // This case leaves the function only if it ends in a return (a break goes on after the switch).
        all = all && afterReturn_ && !broken;
    }
    // The switch returns on every path only if there's a default and every case returns.
    afterReturn_ = before || (all && defaultCase);
}

} // namespace viz
