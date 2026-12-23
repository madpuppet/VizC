#include "IrGen.h"
#include "Sema.h"
#include <algorithm>
#include <cinttypes>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <map>
namespace fs = std::filesystem;

namespace viz {

std::string llvmDouble(double d) {
    // Hex form is exact for every double, unlike decimal.
    uint64_t bits;
    std::memcpy(&bits, &d, sizeof bits);
    char buf[32];
    std::snprintf(buf, sizeof buf, "0x%016" PRIX64, bits);
    return buf;
}

// The value a variable of type t starts with when it has no initialiser: zero, or for a
// struct, each field's default value (e.g. "i32 count = 5;") and zero for the rest.
// An empty function value: no captures (byte 15 = 0xff marks them as inline), no manage function,
// and an action that reports the call of an empty function and exits.
static const char* kEmptyFn =
    "{ [16 x i8] c\"\\00\\00\\00\\00\\00\\00\\00\\00\\00\\00\\00\\00\\00\\00\\00\\FF\", ptr null, ptr @vizc_fn_empty }";

// Bytes as they're written inside c"...".
static std::string irBytes(const std::string& bytes) {
    std::string out;
    for (unsigned char ch : bytes) {
        if (ch >= 32 && ch < 127 && ch != '"' && ch != '\\') out += static_cast<char>(ch);
        else {
            char buf[4];
            std::snprintf(buf, sizeof buf, "\\%02X", ch);
            out += buf;
        }
    }
    return out;
}

static std::string fieldDefault(const FieldDecl& f);
static std::string constText(const ConstValue& cv, const Type* t);
static bool isZeroField(const FieldDecl& f);

// Whether a value of type t starts with every byte 0.
static bool isZeroDefault(const Type* t) {
    if (t->isFunction()) return false;
    if (t->isArray()) return isZeroDefault(t->elem);
    if (!t->isStruct() || t->structDecl->isUnion) return true;
    for (auto& f : t->structDecl->fields)
        if (!isZeroField(f)) return false;
    return true;
}

static bool isZeroField(const FieldDecl& f) {
    if (f.type.isRef) return true;
    if (f.init && f.init->kind == ExprKind::InitList) return false;
    ConstValue cv;
    if (f.init && evalConstant(*f.init, cv, nullptr)) return cv.isFloat ? cv.f == 0 && !std::signbit(cv.f) : cv.i == 0;
    return isZeroDefault(f.type.type);
}

static std::string defaultValue(const Type* t) {
    if (t->isFunction()) return kEmptyFn;
    if (t->isString() || t->isDynArray() || t->isHashTable() || t->isPointer() || t->isHandle() || t->isRawPtr() ||
        t->isSync() || t->isInterface())
        return "zeroinitializer"; // empty: size 0, no buffer (a pointer: points at nothing; a file: not open)
    if (t->isArray()) { // every element starts at its default; all-zero elements need no list
        if (isZeroDefault(t->elem)) return "zeroinitializer";
        std::string d = defaultValue(t->elem);
        std::string s = "[";
        for (uint64_t i = 0; i < t->count; ++i) s += (i ? ", " : "") + t->elem->llvmName + " " + d;
        return s + "]";
    }
    if (!t->isStruct()) return t->isFloat() ? "0.0" : "0";
    if (isZeroDefault(t)) return "zeroinitializer"; // and so does a union, always
    std::string s = "{ ";
    const StructDecl* sd = t->structDecl;
    for (size_t i = 0; i < sd->fields.size(); ++i)
        s += (i ? ", " : "") + (sd->fields[i].type.isRef ? std::string("ptr null") // a reference field starts empty
                                                         : sd->fields[i].type.type->llvmName + " " + fieldDefault(sd->fields[i]));
    return sd->fields.empty() ? "{}" : s + " }";
}

// A { ... } of constants for a struct or static array of plain data.
static std::string constList(const Expr& e, const Type* t) {
    if (e.kind != ExprKind::InitList) {
        ConstValue cv;
        return evalConstant(e, cv, nullptr) ? constText(cv, t) : "zeroinitializer";
    }
    auto& items = static_cast<const InitListExpr&>(e).items;
    if (t->isArray()) {
        std::string s = "[";
        for (size_t i = 0; i < items.size(); ++i) s += (i ? ", " : "") + t->elem->llvmName + " " + constList(*items[i], t->elem);
        return s + "]";
    }
    if (!t->isStruct() || t->structDecl->isUnion) return "zeroinitializer"; // Sema allows only {} for these
    auto& fields = t->structDecl->fields;
    std::string s = "{ ";
    for (size_t i = 0; i < fields.size(); ++i)
        s += (i ? ", " : "") + (fields[i].type.isRef ? std::string("ptr null") // Sema allows only nullptr here
                                                     : fields[i].type.type->llvmName + " " +
                                                           (i < items.size() ? constList(*items[i], fields[i].type.type)
                                                                             : fieldDefault(fields[i])));
    return fields.empty() ? "{}" : s + " }";
}

// A field's starting value: its default (e.g. "i32 count = 5;"), or its type's.
static std::string fieldDefault(const FieldDecl& f) {
    if (f.init && f.init->kind == ExprKind::InitList) return constList(*f.init, f.type.type);
    ConstValue cv;
    if (f.init && evalConstant(*f.init, cv, nullptr)) return constText(cv, f.type.type);
    return defaultValue(f.type.type);
}

// A constant of type t: a number, or for a rawptr (cast<rawptr>(n)) the address n.
static std::string constText(const ConstValue& cv, const Type* t) {
    if (cv.isFloat) return llvmDouble(cv.f);
    if (t && t->isRawPtr()) return cv.i == 0 ? std::string("null") : "inttoptr (i64 " + std::to_string(cv.i) + " to ptr)";
    return std::to_string(cv.i);
}

static bool isAggregate(const Type* t) { return t->isStruct() || t->isArray(); }

// Whether working out e's value or address might call a function of the program's.
static bool mayCall(const Expr& e) {
    switch (e.kind) {
    case ExprKind::IntLit:
    case ExprKind::EnumValue:
    case ExprKind::VarRef:
    case ExprKind::This: return false;
    case ExprKind::Member: return mayCall(*static_cast<const MemberExpr&>(e).object);
    case ExprKind::Index: return mayCall(*static_cast<const IndexExpr&>(e).object) || mayCall(*static_cast<const IndexExpr&>(e).index);
    case ExprKind::Unary: return mayCall(*static_cast<const UnaryExpr&>(e).operand);
    case ExprKind::Cast: return mayCall(*static_cast<const CastExpr&>(e).operand);
    case ExprKind::Binary: return mayCall(*static_cast<const BinaryExpr&>(e).lhs) || mayCall(*static_cast<const BinaryExpr&>(e).rhs);
    default: return true;
    }
}

// i8/i16 values are extended to 32 bits at calls, as the C ABI expects (needed on non-Windows targets).
static std::string ext(const Type* t) {
    if (t->isBool()) return " zeroext";
    if (t->isEnum()) t = t->elem; // an enum : u8 is passed like a u8
    if (!t->isInteger() || t->bits >= 32) return "";
    return t->isSigned ? " signext" : " zeroext";
}

// Does the lambda capture anything that owns heap memory?
static bool ownsCaptures(const LambdaExpr& l) {
    for (auto& c : l.captures)
        if (c.value && needsDrop(c.sym.type)) return true;
    return false;
}

static std::string retExt(const Type* t) {
    std::string e = ext(t);
    return e.empty() ? e : e.substr(1) + " "; // return attributes go before the type
}

std::string IrGen::newLabel(const char* prefix) { return std::string(prefix) + "." + std::to_string(++labelCounter_); }

void IrGen::startBlock(const std::string& label) {
    body_ << label << ":\n";
    curBlock_ = label;
    terminated_ = false;
}

std::string IrGen::tmp() { return "%.t" + std::to_string(++tmpCounter_); }

std::string IrGen::alignSuffix(const Type* t) const {
    return t->align ? ", align " + std::to_string(t->align) : "";
}

// --target c64: the IR so far is right apart from alignments (the code above writes x64's, and nothing is aligned on
// a 6502: a wrong one would let LLVM miscompile address arithmetic) and main, whose C type there is i16 main().
static std::string lowerForC64(const std::string& ir) {
    std::string out;
    out.reserve(ir.size());
    bool quoted = false, define = false;
    for (size_t i = 0; i < ir.size();) {
        if (ir[i] == '"') quoted = !quoted;
        if (!quoted && ir.compare(i, 7, " align ") == 0 && std::isdigit(static_cast<unsigned char>(ir[i + 7]))) {
            out += " align 1";
            for (i += 7; std::isdigit(static_cast<unsigned char>(ir[i])); ++i) {}
            continue;
        }
        if (!quoted && ir.compare(i, 6, "@main(") == 0) {
            out += "@vizc_main(";
            i += 6;
            continue;
        }
        if (!quoted && (i == 0 || ir[i - 1] == '\n') && ir.compare(i, 7, "define ") == 0) define = true;
        if (!quoted && define && (ir.compare(i, 8, " comdat ") == 0 || ir.compare(i, 3, " {\n") == 0)) {
            out += " optsize"; // the link-time optimiser goes by this, not by -Os
            define = false;
        }
        out += ir[i++];
    }
    return out;
}

std::string IrGen::generate(const Module& m, const std::string& sourceName, const std::string& triple) {
    module_ = &m;
    sourceName_ = sourceName;
    for (auto& s : m.builtinStructs)
        if (s->name == "reflect_type") reflectStruct_ = &s->type;
    if (dbg_) {
        cu_ = "!" + std::to_string(++metaCounter_);
        for (auto* l : m.lambdas) lambdaOf_[l->fn.get()] = l;
    }
    out_ << "; Generated by vizcomp from " << sourceName << "\n";
    out_ << "source_filename = \"" << sourceName << "\"\n";
    if (gC64) out_ << "target datalayout = \"e-m:e-p:16:8-p1:8:8-i16:8-i32:8-i64:8-f32:8-f64:8-a:8-Fi8-n8\"\n";
    if (!triple.empty()) out_ << "target triple = \"" << triple << "\"\n";
    if (gC64) out_ << "declare void @vizc_c64_print16(i16, i32)\ndeclare void @vizc_c64_print32(i32, i32)\n";
    out_ << "\n";

    // --profile: an id for every function and method (lambdas aren't named, so they have none).
    if (heatIds_) {
        auto location = [&](SourceLoc loc) {
            std::error_code ec;
            return fs::absolute(diag_.fileName(loc.file), ec).lexically_normal().string() + "\t" + std::to_string(loc.line) + "\n";
        };
        auto give = [&](const FuncDecl& fn) {
            if (fn.isExtern || fn.isLambda) return;
            int id = static_cast<int>(heatIds_->size());
            if (heatIds_->emplace(fn.irName, id).second) {
                std::string name = fn.owner ? fn.owner->name + "." + fn.name : fn.name;
                graph_->functions += std::to_string(id) + "\t" + name + "\t" + location(fn.loc);
            }
        };
        for (auto& fn : m.funcs) give(*fn);
        for (auto& s : m.structs) {
            if (s->isInterface) continue; // signatures have no bodies or runtime ids
            if (graph_->declarations.insert(s->name).second)
                graph_->structs += s->name + "\t" + location(s->loc);
            for (auto& meth : s->methods) give(*meth);
        }
    }

    for (auto& s : m.structs) emitStructType(*s);
    if (m.usesReflection)
        for (auto& s : m.builtinStructs) emitStructType(*s);
    if (!m.structs.empty() || m.usesReflection) out_ << "\n";
    out_ << "%vizc.ptr = type { ptr, ptr } ; object, its reflect_type\n";
    out_ << "declare void @vizc_loop_step_fail(i64, i32) noreturn\n";
    if (debug_) out_ << "declare void @vizc_ref_fail(ptr) noreturn\n";
    if (profile_ || m.usesHeatMap) // the runtime's heat_map: size, capacity, data
        out_ << "@vizc_heat_map = external global { i32, i32, ptr }, align 8\n";
    if (m.usesProfileMap) // the runtime's profile_map, like heat_map
        out_ << "@vizc_profile_map = external global { i32, i32, ptr }, align 8\n";
    if (m.usesCallMap) // the runtime's call_map, like profile_map
        out_ << "@vizc_call_map = external global { i32, i32, ptr }, align 8\n";
    if (m.usesSpikeMap) // the runtime's spike_map, like profile_map
        out_ << "@vizc_spike_map = external global { i32, i32, ptr }, align 8\n";
    if (profile_) // the current frame's totals, one i64 per function
        out_ << "declare i64 @vizc_profile_enter(i32)\ndeclare void @vizc_profile_exit(i32, i64)\n";
    if (profile_) // the live inspector's breakpoints
        out_ << "@vizc_break_map = external global ptr, align 8\ndeclare void @vizc_break_frame(i32, ptr, i32)\n";
    usesNew_ = m.usesNew;
    usesSync_ = m.usesSync;
    if (usesSync_)
        out_ << "%vizc.sem = type { ptr, ptr, i32, i32 } ; lock, condition variable, count, max\n"
                "%vizc.mutex = type { ptr, i32, i32 } ; lock, owning thread's index + 1 (0: none), times locked\n"
                "declare void @vizc_mutex_lock(ptr)\ndeclare void @vizc_mutex_unlock(ptr, ptr)\ndeclare i32 @vizc_mutex_trylock(ptr)\n"
                "declare void @vizc_sem_signal(ptr, i32)\ndeclare i32 @vizc_sem_wait(ptr, i32)\n"
                "declare void @vizc_thread_start(ptr, ptr, ptr, i32, ptr)\ndeclare void @vizc_thread_start_fn(ptr, ptr, i32, ptr)\n"
                "declare i32 @vizc_thread_join(ptr, i32)\ndeclare i32 @vizc_thread_result(ptr)\n"
                "declare i32 @vizc_thread_running(ptr)\ndeclare void @vizc_thread_drop(ptr)\ndeclare void @vizc_threads_wait()\n"
                "declare void @vizc_threads_init()\n";
    if (usesNew_ && debug_)
        out_ << "declare ptr @vizc_new_dbg(i64, ptr, ptr)\ndeclare void @vizc_delete_check(ptr, ptr)\n"
                "declare void @vizc_delete_dbg(ptr)\ndeclare void @vizc_new_report()\n";
    else if (usesNew_ && profile_) // a header on each object, for the inspector's heap view, without debug's checks
        out_ << "declare ptr @vizc_new_dbg(i64, ptr, ptr)\ndeclare void @vizc_delete_dbg(ptr)\n";
    else if (usesNew_)
        out_ << "declare ptr @vizc_new(i64)\ndeclare void @vizc_delete(ptr)\n";
    if (m.usesTypedNew) out_ << "declare void @vizc_new_typed(ptr, ptr, ptr, i32)\n";
    if (m.usesPointerMethods) out_ << "declare void @vizc_ptr_member(ptr, ptr, i32)\ndeclare void @vizc_ptr_item(ptr, ptr, i32)\n";
    out_ << "\n";

    // Dynamic arrays and the runtime functions arrays use.
    if (m.usesArrays || m.usesStrings) { // a string is laid out like an array<u8>
        out_ << "%vizc.arr = type { i32, i32, ptr } ; size, capacity, data\n"
                "declare void @vizc_arr_init(ptr, i32, i64)\n"
                "declare void @vizc_arr_copy(ptr, ptr, i64, ptr)\n"
                "declare void @vizc_arr_release(ptr, i64, ptr)\n"
                "declare void @vizc_bounds_fail(i64, i64) noreturn\n"
                "declare void @vizc_arr_setsize(ptr, i32, i64, ptr)\n"
                "declare void @vizc_arr_setcapacity(ptr, i32, i64, ptr)\n"
                "declare ptr @vizc_arr_insert_slot(ptr, i32, i64)\n"
                "declare void @vizc_arr_remove(ptr, i32, i64, ptr, i32)\n"
                "declare void @vizc_arr_clear(ptr, i64, ptr)\n"
                "declare ptr @vizc_ht_insert_slot(ptr, i64, i64, i64, ptr)\n"
                "declare ptr @vizc_ht_find(ptr, i64, i64, i64)\n"
                "declare ptr @vizc_ht_find_ref(ptr, i64, i64, i64)\n"
                "declare i32 @vizc_ht_remove(ptr, i64, i64, i64, ptr)\n"
                "declare void @vizc_ht_clear(ptr, i64, i64, ptr)\n"
                "declare void @vizc_ht_release(ptr, i64, i64, ptr)\n"
                "declare void @vizc_ht_copy(ptr, ptr, i64, i64, ptr)\n"
                "declare ptr @vizc_ht_next(ptr, ptr, i64, i64)\n\n";
    }
    // The debugging built-ins: breakpoint(), assert(...), dump(x), stacktrace().
    out_ << "declare i32 @vizc_debugger_present()\ndeclare void @llvm.debugtrap()\n"
            "declare void @vizc_assert_fail(ptr, ptr) noreturn\ndeclare void @vizc_dump(ptr, ptr, ptr)\n"
            "declare void @vizc_stacktrace(ptr)\n"
            "declare void @vizc_inspect_add(ptr, ptr, ptr, ptr)\ndeclare void @vizc_inspect_remove(ptr, ptr)\n";
    out_ << "declare void @vizc_each_drop(ptr, i64, i64, ptr)\n"
            "declare void @vizc_each_clone(ptr, ptr, i64, i64, ptr)\n"
            "declare void @vizc_sort(ptr, i64, i64, ptr, ptr)\n"
            "declare void @llvm.memcpy.p0.p0.i64(ptr, ptr, i64, i1)\n"
            "declare void @llvm.memmove.p0.p0.i64(ptr, ptr, i64, i1)\n"
            "declare void @llvm.memset.p0.i64(ptr, i8, i64, i1)\n\n";

    // String literals: a constant holds the bytes (plus a 0 that is never counted in a string's size).
    if (m.usesStrings) {
        for (auto* s : m.strings) {
            out_ << s->irName << " = private unnamed_addr constant [" << s->value.size() + 1 << " x i8] c\""
                 << irBytes(s->value) << "\\00\", align 1\n";
        }
        out_ << "declare void @vizc_str_set(ptr, ptr, i64)\n"
                "declare void @vizc_str_copy(ptr, ptr)\n"
                "declare void @vizc_str_append(ptr, ptr, i64)\n"
                "declare void @vizc_str_append_str(ptr, ptr)\n"
                "declare void @vizc_str_release(ptr)\n"
                "declare i64 @vizc_str_hash(ptr)\n"
                "declare i64 @vizc_hash_bytes(ptr, i64)\n"
                "declare void @vizc_str_lower(ptr)\n"
                "declare i32 @vizc_str_endswith(ptr, ptr, i64)\n"
                "declare i32 @vizc_str_endswith_str(ptr, ptr)\n"
                "declare i32 @vizc_str_equals(ptr, ptr, i64)\n"
                "declare ptr @vizc_str_cstr(ptr)\n"
                "declare i32 @vizc_enum_from_str(ptr, ptr, ptr)\n"
                "%vizc.fmtspec = type { i32, i32, i8, i8, i8, i8, i8, i8 } ; width, precision, fill, align, sign, #, 0, type\n"
                "declare void @vizc_fmt_int(ptr, i64, i32, ptr)\n"
                "declare void @vizc_fmt_float(ptr, double, ptr)\n"
                "declare void @vizc_fmt_str(ptr, ptr, ptr)\n"
                "declare void @vizc_fmt_bool(ptr, i32, ptr)\n"
                "declare void @vizc_fmt_enum(ptr, i64, i32, ptr, ptr)\n"
                "declare void @vizc_fmt_print(ptr)\n"
                "declare i32 @vizc_fmt_fprint(ptr, ptr)\n\n";
    }

    if (m.usesReflection) emitReflection(m);
    globalsType_ = m.globalsStruct ? &m.globalsStruct->type : nullptr;

    // Function values and the capture blocks of lambdas.
    if (!m.funcTypes.empty() || !m.hiddenFuncTypes.empty()) {
        out_ << "%vizc.fn = type { [16 x i8], ptr, ptr } ; captures (or heap ptr + size), manage, action\n";
        for (auto* l : m.lambdas) {
            if (l->envType.empty()) continue;
            out_ << l->envType << " = type { ";
            bool first = true;
            for (auto& c : l->captures) {
                if (!c.value) continue;
                out_ << (first ? "" : ", ") << c.sym.type->llvmName;
                first = false;
            }
            out_ << " } ; " << l->dataSize << " bytes, " << (l->onHeap ? "on the heap" : "inline") << "\n";
        }
        out_ << "\n";
        out_ << "declare ptr @vizc_fn_alloc(i64)\n"
                "declare void @vizc_fn_release(ptr)\n"
                "declare void @vizc_fn_copy(ptr, ptr)\n"
                "declare void @vizc_fn_assign(ptr, ptr)\n"
                "declare void @vizc_fn_empty()\n\n";
    }

    for (auto& g : m.globals) emitGlobal(*g);
    if (!m.globals.empty()) out_ << "\n";

    for (auto& fn : m.funcs)
        if (fn->isExtern && (m.usesStrings || !fn->isRuntime || fn->name.rfind(".str_", 0) != 0)) emitDeclaration(*fn);
    out_ << "\n";

    for (auto& s : m.structs)
        for (auto& meth : s->methods) emitFunction(*meth);
    for (auto* l : m.lambdas) {
        emitFunction(*l->fn);
        if (ownsCaptures(*l)) emitCaptureManager(*l);
    }
    const FuncDecl* mainFn = nullptr;
    for (auto& fn : m.funcs) {
        if (fn->isExtern) continue;
        emitFunction(*fn);
        if (fn->name == "main") mainFn = fn.get();
    }
    if (mainFn) emitEntryPoint(mainFn->mainTakesArgs);
    emitVTables(m); // before the helpers: a vtable can ask for a struct's drop function
    emitHelpers();
    if (usesInitZero_) out_ << "define internal void @vizc.init.zero(ptr %p) {\nentry:\n  ret void\n}\n\n";
    emitSortThunks();
    for (size_t i = 0; i < fmtSpecs_.size(); ++i) {
        const FormatSpec& s = fmtSpecs_[i];
        out_ << "@.fmtspec." << i << " = private unnamed_addr constant %vizc.fmtspec { i32 " << s.width << ", i32 "
             << s.precision << ", i8 " << static_cast<int>(static_cast<signed char>(s.fill)) << ", i8 " << int(s.align)
             << ", i8 " << int(s.sign) << ", i8 " << int(s.alt) << ", i8 " << int(s.zero) << ", i8 " << int(s.type)
             << " }, align 4\n";
    }
    for (size_t i = 0; i < refMessages_.size(); ++i) {
        const std::string& msg = refMessages_[i];
        out_ << "@.refmsg." << i << " = private unnamed_addr constant [" << msg.size() + 1 << " x i8] c\"";
        for (unsigned char ch : msg) {
            if (ch >= 32 && ch < 127 && ch != '"' && ch != '\\') out_ << ch;
            else {
                char buf[4];
                std::snprintf(buf, sizeof buf, "\\%02X", ch);
                out_ << buf;
            }
        }
        out_ << "\\00\", align 1\n";
    }
    if (dbg_) emitDebugMetadata();
    emitAliasTags();
    return gC64 ? lowerForC64(out_.str()) : out_.str();
}

// mainCRTStartup is the linker's default entry point name for a console exe. In C programs the
// C runtime supplies it; VIZC programs get this one, which calls main and exits with its result.
// main(array<string> args) gets the command-line arguments, which the runtime builds before main and frees after.
void IrGen::emitEntryPoint(bool takesArgs) {
    if (gC64) { // llvm-mos's startup code calls main; returning from it goes back to BASIC
        out_ << "define dso_local i16 @\"main\"() {\nentry:\n  %code = call i32 @main()\n"
                "  %r = trunc i32 %code to i16\n  ret i16 %r\n}\n";
        return;
    }
    if (gAmiga) { // the runtime's main calls this, after setting up the heap and output
        if (takesArgs) out_ << "declare void @vizc_args_init(ptr)\ndeclare void @vizc_args_free(ptr)\n";
        out_ << "define dso_local i32 @vizc_start() {\nentry:\n";
        if (usesSync_) out_ << "  call void @vizc_threads_init()\n";
        if (takesArgs) out_ << "  %args = alloca %vizc.arr\n  call void @vizc_args_init(ptr %args)\n  %code = call i32 @main(ptr %args)\n"
                               "  call void @vizc_args_free(ptr %args)\n";
        else out_ << "  %code = call i32 @main()\n";
        if (usesSync_) out_ << "  call void @vizc_threads_wait()\n"; // threads still running finish first
        if (usesNew_ && debug_) out_ << "  call void @vizc_new_report()\n";
        out_ << "  ret i32 %code\n}\n";
        return;
    }
    out_ << "declare dllimport void @ExitProcess(i32) noreturn nounwind\n";
    if (takesArgs) out_ << "declare void @vizc_args_init(ptr)\ndeclare void @vizc_args_free(ptr)\n";
    if (profile_) out_ << "declare void @vizc_heat_init(i32)\n";
    if (profile_) out_ << "declare void @vizc_profile_init(i32)\n";
    if (profile_) out_ << "declare void @vizc_graph_init(ptr, ptr, ptr)\n";
    if (profile_) out_ << "declare void @vizc_inspect_start(ptr, ptr, ptr)\n";
    out_ << "\n";
    out_ << "define dso_local void @mainCRTStartup() noreturn nounwind {\n"
            "entry:\n"
            "";
    if (usesSync_) out_ << "  call void @vizc_threads_init()\n"; // the TLS slot and the main thread's context
    if (profile_) out_ << "  call void @vizc_heat_init(i32 " << kHeatCountPlaceholder << ")\n"; // one byte per function
    if (profile_) out_ << "  call void @vizc_profile_init(i32 " << kHeatCountPlaceholder << ")\n"; // one i64 per function
    if (profile_) out_ << "  call void @vizc_graph_init(ptr @vizc.catalog, ptr @vizc.structs, ptr @vizc.edges)\n";
    if (profile_ && globalsType_) // the live inspector's thread, serving \\.\pipe\vizc-<pid>-<program>
        out_ << "  call void @vizc_inspect_start(ptr @vizc.globals, ptr " << reflectName(globalsType_)
             << ", ptr @vizc.reflect_types)\n";
    if (takesArgs)
        out_ << "  %args = alloca %vizc.arr, align 8\n"
                "  call void @vizc_args_init(ptr %args)\n"
                "  %code = call i32 @main(ptr %args)\n";
    else out_ << "  %code = call i32 @main()\n";
    if (usesSync_) out_ << "  call void @vizc_threads_wait()\n"; // threads still running finish first
    if (takesArgs) out_ << "  call void @vizc_args_free(ptr %args)\n";
    if (usesNew_ && debug_) out_ << "  call void @vizc_new_report()\n"; // lists new objects never deleted
    out_ << "  call void @ExitProcess(i32 %code)\n"
            "  unreachable\n"
            "}\n";
}

// ------------------------------------------------------------------- reflection

std::string IrGen::reflectName(const Type* t) const {
    if (!t) return "null"; // an empty reference
    auto it = reflectIds_.find(t);
    // Every reflect_type is an element of one table, @vizc.rtall, so reflect_types() can list them.
    return "getelementptr inbounds ([" + std::to_string(rtCount_) + " x %reflect_type], ptr @vizc.rtall, i64 0, i64 " +
           std::to_string(it == reflectIds_.end() ? 0 : it->second) + ")";
}

// --profile: the runtime adds the time since entry to the function's total, and takes it off the thread's call stack.
void IrGen::emitProfileExit() {
    if (profileStart_.empty()) return;
    body_ << "  call void @vizc_profile_exit(i32 " << profileId_ << ", i64 " << profileStart_ << ")\n";
}

int IrGen::heatId(const FuncDecl& fn) const {
    if (!heatIds_) return -1;
    auto it = heatIds_->find(fn.irName);
    return it == heatIds_->end() ? -1 : it->second;
}

// ReflectionType's value for a type (see Sema::makeReflectionTypes).
static int reflectKind(const Type* t) {
    if (t->isStruct() && t->structDecl->isUnion) return 23;
    switch (t->kind) {
    case TypeKind::I8: return 0;
    case TypeKind::I16: return 1;
    case TypeKind::I32: return 2;
    case TypeKind::F32: return 3;
    case TypeKind::F64: return 4;
    case TypeKind::Struct: return 5;
    case TypeKind::Enum: return 6;
    case TypeKind::String: return 7;
    case TypeKind::Array: return 8;
    case TypeKind::Function: return 9;
    case TypeKind::U8: return 10;
    case TypeKind::U16: return 11;
    case TypeKind::U32: return 12;
    case TypeKind::I64: return 13;
    case TypeKind::U64: return 14;
    case TypeKind::Bool: return 15;
    case TypeKind::DynArray: return 16;
    case TypeKind::Void: return 17;
    case TypeKind::HashTable: return 18;
    case TypeKind::Pointer: return 19;
    case TypeKind::File: return 20;
    case TypeKind::Dir: return 21;
    case TypeKind::RawPtr: return 22;
    case TypeKind::Atomic: return 24;
    case TypeKind::AtomicFlag: return 25;
    case TypeKind::Mutex: return 26;
    case TypeKind::Semaphore: return 27;
    case TypeKind::Thread: return 28;
    case TypeKind::Interface: return 29;
    default: break;
    }
    return 17;
}

// One constant reflect_type per known type, with its name and (for structs) its members.
void IrGen::emitReflection(const Module& m) {
    for (size_t i = 0; i < m.reflectTypes.size(); ++i) reflectIds_[m.reflectTypes[i]] = i;
    rtCount_ = m.reflectTypes.size();
    std::vector<std::string> table; // each reflect_type's initialiser, in id order
    auto cstr = [&](const std::string& global, const std::string& text) -> std::string {
        if (text.empty()) return "%vizc.arr zeroinitializer"; // the empty string: size 0, no buffer
        std::string bytes; // '"', '\\' and anything unprintable as \XX
        for (unsigned char c : text) {
            if (c < 32 || c > 126 || c == '"' || c == '\\') {
                const char* hex = "0123456789ABCDEF";
                bytes += '\\';
                bytes += hex[c >> 4];
                bytes += hex[c & 15];
            } else bytes += static_cast<char>(c);
        }
        out_ << global << " = private unnamed_addr constant [" << text.size() + 1 << " x i8] c\"" << bytes
             << "\\00\", align 1\n";
        return "%vizc.arr { i32 " + std::to_string(text.size()) + ", i32 " + std::to_string(text.size()) + ", ptr " + global + " }";
    };
    // A source file's full path, as a string constant shared by every method declared in it.
    std::map<int, std::string> files;
    auto filePath = [&](int file) -> std::string {
        auto it = files.find(file);
        if (it != files.end()) return it->second;
        std::error_code ec;
        std::string path = fs::absolute(diag_.fileName(file), ec).lexically_normal().string();
        return files[file] = cstr("@vizc.rtsrc." + std::to_string(file), path);
    };
    // A function's parameters, as an array<reflect_param> constant named prefix.
    auto paramList = [&](const std::vector<Param>& ps, const std::string& prefix) -> std::string {
        if (ps.empty()) return "%vizc.arr zeroinitializer";
        std::string items;
        for (size_t i = 0; i < ps.size(); ++i) {
            const Param& p = ps[i];
            items += (i ? ", " : "") + std::string("%reflect_param { ") + cstr(prefix + "n." + std::to_string(i), p.name) +
                     ", ptr " + reflectName(p.type.type) + ", i1 " + (p.type.isRef ? "true" : "false") + " }";
        }
        std::string n = std::to_string(ps.size());
        out_ << prefix << " = private constant [" << n << " x %reflect_param] [" << items << "], align 8\n";
        return "%vizc.arr { i32 " + n + ", i32 " + n + ", ptr " + prefix + " }";
    };
    // The globals struct's methods are the file's own and imported functions.
    std::vector<const FuncDecl*> freeFns;
    for (auto& fn : m.funcs)
        if (!fn->isExtern && !fn->isRuntime) freeFns.push_back(fn.get());
    for (size_t id = 0; id < m.reflectTypes.size(); ++id) {
        const Type* t = m.reflectTypes[id];
        std::string sid = std::to_string(id);
        std::string name = cstr("@vizc.rtn." + sid, t->name);
        std::string members = "%vizc.arr zeroinitializer";
        size_t shown = 0; // the fields reflection lists: not reflect_type's hidden $init and $drop
        if (t->isStruct())
            for (auto& f : t->structDecl->fields) shown += f.name[0] != '$';
        if (t->isStruct() && shown) {
            auto& fields = t->structDecl->fields;
            std::string list;
            for (size_t i = 0; i < fields.size(); ++i) {
                if (fields[i].name[0] == '$') continue;
                std::string fname = cstr("@vizc.rtmn." + sid + "." + std::to_string(i), fields[i].name);
                list += (list.empty() ? "" : ", ") + std::string("%reflect_member { ") + fname + ", ptr " +
                        reflectName(fields[i].type.type) + ", i32 " + std::to_string(fieldOffset(t, i)) + ", i1 " +
                        (fields[i].type.isRef ? "true" : "false") + " }";
            }
            std::string n = std::to_string(shown);
            out_ << "@vizc.rtm." << sid << " = private constant [" << n << " x %reflect_member] [" << list
                 << "], align 8\n";
            members = "%vizc.arr { i32 " + n + ", i32 " + n + ", ptr @vizc.rtm." + sid + " }";
        }
        // Enums: their entries.
        std::string entries = "%vizc.arr zeroinitializer";
        if (t->isEnum() && !t->enumDecl->entries.empty()) {
            auto& list = t->enumDecl->entries;
            std::string items;
            for (size_t i = 0; i < list.size(); ++i)
                items += (i ? ", " : "") + std::string("%reflect_enum_entry { ") +
                         cstr("@vizc.rten." + sid + "." + std::to_string(i), list[i].name) + ", i64 " +
                         std::to_string(list[i].value) + " }";
            std::string n = std::to_string(list.size());
            out_ << "@vizc.rte." << sid << " = private constant [" << n << " x %reflect_enum_entry] [" << items
                 << "], align 8\n";
            entries = "%vizc.arr { i32 " + n + ", i32 " + n + ", ptr @vizc.rte." + sid + " }";
        }
        // Function types: the return type and parameters.
        const Type* ret = nullptr; // empty unless a function type
        std::string params = "%vizc.arr zeroinitializer";
        if (t->isFunction()) {
            const FuncDecl& sig = t->funcDecl->sig;
            ret = sig.ret.type ? sig.ret.type : Type::voidTy();
            if (!sig.params.empty()) {
                std::string items;
                for (size_t i = 0; i < sig.params.size(); ++i) {
                    const Param& p = sig.params[i];
                    items += (i ? ", " : "") + std::string("%reflect_param { ") +
                             cstr("@vizc.rtpn." + sid + "." + std::to_string(i), p.name) + ", ptr " +
                             reflectName(p.type.type) + ", i1 " + (p.type.isRef ? "true" : "false") + " }";
                }
                std::string n = std::to_string(sig.params.size());
                out_ << "@vizc.rtp." << sid << " = private constant [" << n << " x %reflect_param] [" << items
                     << "], align 8\n";
                params = "%vizc.arr { i32 " + n + ", i32 " + n + ", ptr @vizc.rtp." + sid + " }";
            }
        }
        // Structs and interfaces: their methods (name, heat_map id, return type, parameters); globals: the functions.
        // An interface's methods have no body, so no heat_map id.
        std::string methods = "%vizc.arr zeroinitializer";
        if (t->isStruct() || t->isInterface()) {
            std::vector<const FuncDecl*> list;
            if (t->structDecl == m.globalsStruct) list = freeFns;
            else
                for (auto& meth : t->structDecl->methods) list.push_back(meth.get());
            if (!list.empty()) {
                std::string items;
                for (size_t i = 0; i < list.size(); ++i) {
                    const FuncDecl& fn = *list[i];
                    std::string mid = sid + "." + std::to_string(i);
                    items += (i ? ", " : "") + std::string("%reflect_method { ") + cstr("@vizc.rtfn." + mid, fn.name) +
                             ", i32 " + std::to_string(heatId(fn)) + ", ptr " +
                             reflectName(fn.ret.type ? fn.ret.type : Type::voidTy()) + ", i1 " +
                             (fn.ret.isRef ? "true" : "false") + ", " + paramList(fn.params, "@vizc.rtfp." + mid) + ", " +
                             filePath(fn.loc.file) + ", i32 " + std::to_string(fn.loc.line) + " }";
                }
                std::string n = std::to_string(list.size());
                out_ << "@vizc.rtf." << sid << " = private constant [" << n << " x %reflect_method] [" << items
                     << "], align 8\n";
                methods = "%vizc.arr { i32 " + n + ", i32 " + n + ", ptr @vizc.rtf." + sid + " }";
            }
        }
        // Arrays and hashtables: their item type; atomic<T>: T.
        const Type* item = (t->isArray() || t->isDynArray() || t->isHashTable() || t->isAtomic()) ? t->elem : nullptr;
        table.push_back("%reflect_type { i32 " + sid + ", " + name + ", i32 " + std::to_string(reflectKind(t)) + ", i32 " +
                        std::to_string(typeSize(t)) + ", i32 " + std::to_string(t->isArray() ? t->count : 0) + ", ptr " +
                        reflectName(item) + ", " + members + ", " + entries + ", ptr " + reflectName(ret) + ", " + params +
                        ", i1 " + (t->isHashTable() && t->elemIsRef ? "true" : "false") + ", " + methods + ", ptr " +
                        initFn(t) + ", ptr " + typedDropFn(t) + " }");
    }
    std::string n = std::to_string(table.size());
    out_ << "@vizc.rtall = private constant [" << n << " x %reflect_type] [";
    for (size_t i = 0; i < table.size(); ++i) out_ << (i ? ",\n    " : "\n    ") << table[i];
    out_ << "\n], align 8\n";
    // reflect_types(): the table as an array<reflect_type>.
    out_ << "@vizc.reflect_types = private constant %vizc.arr { i32 " << n << ", i32 " << n
         << ", ptr @vizc.rtall }, align 8\n";
    // globals: a reference to each global, in field order.
    if (m.globalsStruct) {
        out_ << "@vizc.globals = private constant %vizc.globals { ";
        for (size_t i = 0; i < m.globalsVars.size(); ++i) out_ << (i ? ", " : "") << "ptr " << m.globalsVars[i]->sym.irName;
        out_ << (m.globalsVars.empty() ? "}" : " }") << ", align 8\n";
    }
    out_ << "\n";
}

// A struct's fields as LLVM fields. A union is its size in blocks of its alignment: every field is read and
// written at its start (see fieldAddr), so LLVM only needs the size and alignment right.
void IrGen::emitStructType(const StructDecl& s) {
    if (s.isUnion) {
        unsigned align = typeAlign(&s.type), size = typeSize(&s.type);
        out_ << s.type.llvmName << " = type { [" << size / align << " x i" << align * 8 << "] }\n";
        return;
    }
    out_ << s.type.llvmName << " = type { ";
    for (size_t i = 0; i < s.fields.size(); ++i) {
        if (i) out_ << ", ";
        out_ << (s.fields[i].type.isRef ? std::string("ptr") : s.fields[i].type.type->llvmName); // a reference is a pointer
    }
    out_ << (s.fields.empty() ? "}" : " }") << "\n";
}

void IrGen::emitGlobal(const GlobalVarDecl& g) {
    const Type* t = g.type.type;
    // A global from an imported file is shared by every file that imports it: one copy survives linking.
    std::string linkage = g.imported ? "linkonce_odr dso_local global " : "dso_local global ";
    std::string comdat = g.imported ? ", comdat" : "";
    if (g.imported) out_ << comdatName(g.sym.irName) << " = comdat any\n";
    if (g.sym.isRef) { // holds the address of the global it refers to
        out_ << g.sym.irName << " = " << linkage << "ptr "
             << (!g.init                             ? std::string("null")
                 : g.init->kind == ExprKind::VarRef ? static_cast<const VarRefExpr&>(*g.init).sym->irName
                                                    : constInit(*g.init, g.init->type)) // a constant address
             << comdat
             << ", align 8" << dbgGlobal(g) << "\n";
        return;
    }
    std::string init = defaultValue(t);
    if (g.init) init = constInit(*g.init, t);
    out_ << g.sym.irName << " = " << linkage << t->llvmName << " " << init << comdat << alignSuffix(t) << dbgGlobal(g)
         << "\n";
}

// The COMDAT for a symbol: @name becomes $name (and @"name" becomes $"name").
std::string IrGen::comdatName(const std::string& irName) { return "$" + irName.substr(1); }

static bool isSret(const TypeRef& t);
static std::string retIrType(const TypeRef& t);

std::string IrGen::signature(const FuncDecl& fn, bool withNames) {
    std::string s = retIrType(fn.ret) + " " + fn.irName + "(";
    bool first = true;
    if (isSret(fn.ret)) { // a struct returned through a hidden pointer to the caller's slot comes first, as in C
        s += "ptr dead_on_unwind noalias writable sret(" + fn.ret.type->llvmName + ") align " +
             std::to_string(typeAlign(fn.ret.type)) + (withNames ? " %sret" : "");
        first = false;
    }
    if (fn.owner || fn.isLambda) {
        if (!first) s += ", ";
        const char* self = fn.isLambda ? "ptr noundef %env" : "ptr noundef %this";
        s += withNames ? self : "ptr noundef";
        first = false;
    }
    for (auto& p : fn.params) {
        if (!first) s += ", ";
        first = false;
        s += paramIrType(p.type);
        if (withNames) s += " " + p.sym.irName + ".in";
    }
    return s + ")";
}

// A struct (or union) passed by value travels as C passes it on Windows x64: one of 1, 2, 4 or 8 bytes in an
// integer register (this gives its LLVM type, e.g. "i64"); any other size as a pointer to a copy the caller
// made (""). VIZC functions use the same convention, so they can be called from C and C can call them.
static std::string structRegister(const Type* t) {
    unsigned n = typeSize(t);
    return n == 1 || n == 2 || n == 4 || n == 8 ? "i" + std::to_string(n * 8) : "";
}

// A type whose values a call builds in memory: a struct, or one that owns heap memory (a string, array<T>,
// hashtable or function value, which are only ever returned by value, not passed).
static bool builtInMemory(const Type* t) {
    return t->isStruct() || t->isString() || t->isDynArray() || t->isHashTable() || t->isFunction();
}

static bool isMemoryValue(const TypeRef& t) { return !t.isRef && t.type && builtInMemory(t.type); }

// Such a return value too large for a register: the caller passes the address to build it at (sret).
static bool isSret(const TypeRef& t) { return isMemoryValue(t) && structRegister(t.type).empty(); }

// A return type's LLVM type: a struct comes back in a register (iN), or through sret (void).
static std::string retIrType(const TypeRef& t) {
    if (t.isRef) return "ptr"; // T& f(): the address of the object, or null for an empty reference
    if (isMemoryValue(t)) {
        std::string reg = structRegister(t.type);
        return reg.empty() ? "void" : reg;
    }
    return retExt(t.type) + t.type->llvmName;
}

// A call of a VIZC function, method, function value or extern whose result is built in memory (not a built-in's).
static bool isValueCall(const Expr& e) {
    if (!e.type || !builtInMemory(e.type) || isRefCall(e)) return false;
    if (e.kind == ExprKind::Call) return static_cast<const CallExpr&>(e).builtin == CallExpr::Builtin::None;
    if (e.kind != ExprKind::MethodCall) return false;
    auto& c = static_cast<const MethodCallExpr&>(e);
    return c.fn && c.arrayMethod == MethodCallExpr::ArrayMethod::None &&
           c.hashMethod == MethodCallExpr::HashMethod::None && c.stringMethod == MethodCallExpr::StringMethod::None;
}

// A parameter's LLVM type and attributes: an address for a reference or a struct too large for a register.
// A struct in a register isn't noundef, as its padding bytes may be undefined (clang does the same).
std::string IrGen::paramIrType(const TypeRef& t) {
    if (t.isRef) return "ptr noundef"; // references pass an address
    if (isMemoryValue(t)) {
        std::string reg = structRegister(t.type);
        return reg.empty() ? "ptr noundef" : reg;
    }
    return t.type->llvmName + ext(t.type) + " noundef";
}

void IrGen::emitDeclaration(const FuncDecl& fn) { out_ << "declare " << signature(fn, false) << "\n"; }

void IrGen::emitFunction(const FuncDecl& fn) {
    allocas_.str("");
    body_.str("");
    tmpCounter_ = 0;
    fnTemps_.clear(); // slots are named by the counter, so these names come round again
    exprTemps_.clear();
    labelCounter_ = 0;
    curBlock_ = "entry";
    terminated_ = false;
    owned_.clear();
    curRet_ = &fn.ret;

    subprogram_.clear();
    if (dbg_) {
        std::string name = fn.owner ? fn.owner->name + "." + fn.name : fn.name;
        if (fn.isLambda) name = fn.irName.substr(1);
        if (!name.empty() && name[0] == '"') name = name.substr(1, name.size() - 2);
        beginDebugFunction(fn, name);
        fnBodyBlock_ = true;
        if (fn.owner) { // this: a pointer to the object, kept in a slot the debugger can read
            allocas_ << "  %this.dbg = alloca ptr, align 8\n";
            body_ << "  store ptr %this, ptr %this.dbg, align 8\n";
            std::string pt = meta("!DIDerivedType(tag: DW_TAG_pointer_type, baseType: " + diType(&fn.owner->type) +
                                  ", size: 64)");
            dbgDeclare("%this.dbg", "this", pt, fn.loc, 1, "DIFlagArtificial | DIFlagObjectPointer");
        }
        auto lit = lambdaOf_.find(&fn);
        if (fn.isLambda && lit != lambdaOf_.end() && !lit->second->envType.empty()) {
            // captures: a pointer to the lambda's copies of what it captured, as a struct of them
            const LambdaExpr& l = *lit->second;
            std::string sid = "!" + std::to_string(++metaCounter_), elems;
            unsigned off = 0, maxAlign = 1;
            std::vector<const Capture*> order;
            for (auto& c : l.captures)
                if (c.value) order.push_back(&c);
            std::sort(order.begin(), order.end(),
                      [](const Capture* a, const Capture* b) { return a->sym.captureIndex < b->sym.captureIndex; });
            for (auto* c : order) {
                const Type* ct = c->sym.type;
                unsigned al = typeAlign(ct) ? typeAlign(ct) : 1;
                off = (off + al - 1) / al * al;
                maxAlign = al > maxAlign ? al : maxAlign;
                elems += (elems.empty() ? "" : ", ") +
                         meta("!DIDerivedType(tag: DW_TAG_member, name: \"" + c->name + "\", scope: " + sid +
                              ", baseType: " + diType(ct) + ", size: " + std::to_string(typeSize(ct) * 8) +
                              ", offset: " + std::to_string(off * 8) + ")");
                off += typeSize(ct);
            }
            off = (off + maxAlign - 1) / maxAlign * maxAlign;
            std::string fileId = diFile(fn.loc.file);
            meta_ << sid << " = distinct !DICompositeType(tag: DW_TAG_structure_type, name: \"" << name
                  << ".captures\", file: " << fileId << ", size: " << off * 8 << ", elements: !{" << elems
                  << "}, identifier: \"" << name << ".captures\")\n";
            allocas_ << "  %env.dbg = alloca ptr, align 8\n";
            body_ << "  store ptr %env, ptr %env.dbg, align 8\n";
            std::string pt = meta("!DIDerivedType(tag: DW_TAG_pointer_type, baseType: " + sid + ", size: 64)");
            dbgDeclare("%env.dbg", "captures", pt, fn.loc, 1, "DIFlagArtificial");
        }
    }
    profileStart_.clear();
    profileId_ = -1;
    if (int id = heatId(fn); id >= 0 && profile_) { // --profile: counts the call, puts it on the thread's call
        profileStart_ = tmp();                         // stack, stops at a breakpoint, and gives the time at entry
        body_ << "  " << profileStart_ << " = call i64 @vizc_profile_enter(i32 " << id << ")\n";
        profileId_ = id;
    }
    if (int id = heatId(fn); id >= 0 && profile_) { // heat_map[id] = 255, through the runtime's buffer pointer
        std::string buf = tmp(), slot = tmp();
        body_ << "  " << buf << " = load ptr, ptr getelementptr inbounds ({ i32, i32, ptr }, ptr @vizc_heat_map, i32 0, i32 2), align 8\n"
              << "  " << slot << " = getelementptr inbounds i8, ptr " << buf << ", i64 " << id << "\n"
              << "  store i8 -1, ptr " << slot << ", align 1\n";
    }
    // Parameters live in stack slots like any local; LLVM's mem2reg cleans this up.
    owned_.emplace_back(); // the parameters' scope: a struct passed by value is this function's to free
    int argNo = (fn.owner || fn.isLambda) ? 1 : 0;
    for (auto& p : fn.params) {
        ++argNo;
        if (isMemoryValue(p.type)) {
            // Its own copy: from the register's bytes, or from the copy the caller made (which the caller
            // doesn't free: whatever it owns now belongs to this function, and is freed when it returns).
            const Type* t = p.type.type;
            allocas_ << "  " << p.sym.irName << " = alloca " << t->llvmName << alignSuffix(t) << "\n";
            std::string reg = structRegister(t);
            if (!reg.empty())
                body_ << "  store " << reg << " " << p.sym.irName << ".in, ptr " << p.sym.irName << alignSuffix(t) << "\n";
            else
                body_ << "  call void @llvm.memcpy.p0.p0.i64(ptr " << p.sym.irName << ", ptr " << p.sym.irName
                      << ".in, i64 " << typeSize(t) << ", i1 false)\n";
            if (needsDrop(t)) owned_.back().push_back({p.sym.irName, t});
            dbgDeclareVar(p.sym, p.loc, argNo);
            continue;
        }
        std::string ty = p.sym.isRef ? "ptr" : p.type.type->llvmName;
        std::string align = p.sym.isRef ? ", align 8" : alignSuffix(p.type.type);
        allocas_ << "  " << p.sym.irName << " = alloca " << ty << align << "\n";
        body_ << "  store " << ty << " " << p.sym.irName << ".in, ptr " << p.sym.irName << align << "\n";
        dbgDeclareVar(p.sym, p.loc, argNo);
    }

    // --profile: a breakpoint on this function stops it here, once its parameters are in their slots, and
    // hands the runtime their addresses (this first) for the inspector's Auto view. Only a load and a branch otherwise.
    if (int id = heatId(fn); id >= 0 && profile_ && !fn.isLambda) {
        std::string map = tmp(), slot = tmp(), on = tmp(), hit = tmp(), stop = newLabel("break.stop"),
                    go = newLabel("break.go");
        body_ << "  " << map << " = load ptr, ptr @vizc_break_map, align 8\n"
              << "  " << slot << " = getelementptr inbounds i8, ptr " << map << ", i64 " << id << "\n"
              << "  " << on << " = load atomic i8, ptr " << slot << " monotonic, align 1\n"
              << "  " << hit << " = icmp ne i8 " << on << ", 0\n"
              << "  br i1 " << hit << ", label %" << stop << ", label %" << go << "\n";
        startBlock(stop);
        std::vector<std::string> addrs;
        if (fn.owner) addrs.push_back("%this");
        for (auto& p : fn.params) addrs.push_back(p.sym.irName);
        std::string frame = "null";
        if (!addrs.empty()) {
            frame = "%break.frame";
            allocas_ << "  %break.frame = alloca [" << addrs.size() << " x ptr], align 8\n";
            for (size_t i = 0; i < addrs.size(); ++i) {
                std::string at = tmp();
                body_ << "  " << at << " = getelementptr inbounds [" << addrs.size() << " x ptr], ptr %break.frame, i64 0, i64 "
                      << i << "\n  store ptr " << addrs[i] << ", ptr " << at << ", align 8\n";
            }
        }
        body_ << "  call void @vizc_break_frame(i32 " << id << ", ptr " << frame << ", i32 " << addrs.size() << ")\n"
              << "  br label %" << go << "\n";
        startBlock(go);
    }
    emitStmt(*fn.body);
    if (!terminated_) releaseScopes(0); // falling off the end of a void function
    owned_.pop_back();
    if (!terminated_) {
        if (fn.ret.type->isVoid()) {
            emitProfileExit();
            body_ << "  ret void\n";
        }
        else body_ << "  unreachable\n"; // Sema already reported the missing return
    }
    std::string body = subprogram_.empty() ? body_.str() : attachLocations(body_.str());
    std::string dbgSuffix = subprogram_.empty() ? "" : " !dbg " + subprogram_;

    if (fn.imported && !fn.isLambda) { // every importer has a copy: the linker keeps one
        out_ << comdatName(fn.irName) << " = comdat any\n";
        out_ << "define linkonce_odr dso_local " << signature(fn, true) << " comdat" << dbgSuffix << " {\nentry:\n"
             << allocas_.str() << body << "}\n\n";
        subprogram_.clear();
        return;
    }
    out_ << (fn.isLambda ? "define internal " : "define dso_local ") << signature(fn, true) << dbgSuffix << " {\nentry:\n"
         << allocas_.str() << body << "}\n\n";
    subprogram_.clear();
}

// ----------------------------------------------------------------- statements

void IrGen::emitStmt(const Stmt& s) {
    if (terminated_) return; // unreachable code after return
    emitStmtKind(s);
    if (!terminated_) freeExprTemps();
}

// Frees the results that the expression just emitted used in place (make().name), newest first, down to `mark`.
// They live until the statement using them ends, or for a condition, until it's been worked out.
void IrGen::freeExprTemps(size_t mark) {
    while (exprTemps_.size() > mark) {
        auto t = exprTemps_.back();
        exprTemps_.pop_back();
        emitDrop(t.first, t.second);
    }
}

void IrGen::emitStmtKind(const Stmt& s) {
    if (s.kind != StmtKind::Block) dbgMark(s.loc);
    switch (s.kind) {
    case StmtKind::Block: {
        bool scope = !fnBodyBlock_;
        fnBodyBlock_ = false;
        if (scope) dbgPushScope(s.loc);
        owned_.emplace_back();
        for (auto& st : static_cast<const BlockStmt&>(s).stmts) emitStmt(*st);
        if (!terminated_) releaseScopes(owned_.size() - 1);
        owned_.pop_back();
        if (scope) dbgPopScope();
        break;
    }
    case StmtKind::VarDecl: {
        auto& d = static_cast<const VarDeclStmt&>(s);
        const Type* t = d.sym.type;
        if (d.sym.isRef) { // the slot holds the address of the object it refers to, or 0 when empty
            allocas_ << "  " << d.sym.irName << " = alloca ptr, align 8\n";
            std::string target = d.init ? addrNoRefCheck(*d.init) : "null";
            body_ << "  store ptr " << target << ", ptr " << d.sym.irName << ", align 8\n";
            dbgDeclareVar(d.sym, d.loc);
            break;
        }
        allocas_ << "  " << d.sym.irName << " = alloca " << t->llvmName << alignSuffix(t) << "\n";
        dbgDeclareVar(d.sym, d.loc);
        // Locals without an initialiser start at their type's default: zero, empty, or a struct's field defaults.
        if (d.init && d.initIsBind) emitPointerBind(*d.init, d.sym.irName, t->isRawPtr()); // pointer p := object;
        else if (d.init) emitValueInto(*d.init, d.sym.irName);
        else emitDefaultInto(d.sym.irName, t);
        if (needsDrop(t)) owned_.back().push_back({d.sym.irName, t}); // freed when its block ends
        break;
    }
    case StmtKind::Assign: {
        auto& a = static_cast<const AssignStmt&>(s);
        bool refVar = a.target->kind == ExprKind::VarRef && static_cast<const VarRefExpr&>(*a.target).sym->isRef;
        if (a.isBind && isRefField(*a.target)) { // node.next := object; stores its address in the field
            auto& m = static_cast<const MemberExpr&>(*a.target);
            std::string target = addrNoRefCheck(*a.value);
            std::string slot = fieldAddr(m.object->type, emitAddr(*m.object), m.fieldIndex);
            body_ << "  store ptr " << target << ", ptr " << slot << ", align 8\n";
            break;
        }
        if (a.isBind && !refVar) { // p := object; for a pointer variable, field or element
            std::string dst = emitAddr(*a.target);
            emitPointerBind(*a.value, dst, a.target->type->isRawPtr());
            break;
        }
        if (a.isBind) { // store the new target's address in the reference's own slot
            std::string target = addrNoRefCheck(*a.value);
            body_ << "  store ptr " << target << ", ptr " << static_cast<const VarRefExpr&>(*a.target).sym->irName
                  << ", align 8\n";
            break;
        }
        const Type* t = a.target->type;
        if (!a.compound.empty() && t->isString()) { // s += x appends in place
            const Expr& v = *static_cast<const BinaryExpr&>(*a.value).rhs;
            if (v.kind != ExprKind::StringLit && mayCall(v)) { // first, as a call could move the array s is in
                std::string part = tempString();
                emitStringInto(v, part);
                std::string dst = emitAddr(*a.target);
                body_ << "  call void @vizc_str_append_str(ptr " << dst << ", ptr " << part << ")\n";
                body_ << "  call void @vizc_str_release(ptr " << part << ")\n";
            } else
                appendString(emitAddr(*a.target), v);
            break;
        }
        if (!a.compound.empty()) { // x op= v: x's address once, then load, operate and store
            std::string addr = emitAddr(*a.target);
            if (a.value->kind == ExprKind::Call) { // a struct's operator: its result is built aside, then moved in
                std::string saved = compoundAddr_, res = tempSlot(t);
                compoundAddr_ = addr;
                emitValueInto(*a.value, res);
                compoundAddr_ = saved;
                if (needsDrop(t)) emitDrop(addr, t);
                emitMove(addr, res, t);
                break;
            }
            std::string saved = compoundAddr_;
            const bool vol = isVolatile(*a.target), savedVol = compoundVolatile_;
            compoundAddr_ = addr;
            compoundVolatile_ = vol;
            std::string v = emitExpr(*a.value);
            compoundAddr_ = saved;
            compoundVolatile_ = savedVol;
            body_ << "  store " << (vol ? "volatile " : "") << t->llvmName << " " << v << ", ptr " << addr << alignSuffix(t) << dataTag() << "\n";
            break;
        }
        if (needsDrop(t) || a.value->kind == ExprKind::InitList || a.value->kind == ExprKind::Lambda) {
            // Build the new value aside first, since it may read the target (s = s + "x", a = { a[1], a[0] }),
            // then free what the target held and move the new value in.
            std::string tmpv = tempSlot(t);
            emitValueInto(*a.value, tmpv);
            std::string dst = emitAddr(*a.target);
            if (needsDrop(t)) emitDrop(dst, t);
            emitMove(dst, tmpv, t);
            break;
        }
        if (isAggregate(t)) {
            // The value is worked out before the target's address. If that address takes a call, which could
            // change the value or move the array it's in, the value is copied aside first.
            std::string src;
            if (!isValueCall(*a.value) && mayCall(*a.target)) {
                src = tempSlot(t);
                emitValueInto(*a.value, src);
            } else
                src = emitAddr(*a.value);
            std::string dst = emitAddr(*a.target);
            emitCopy(dst, src, t, true); // a = a, or two fields of a union
            break;
        }
        std::string v = emitExpr(*a.value);
        std::string addr = emitAddr(*a.target);
        body_ << "  store " << (isVolatile(*a.target) ? "volatile " : "") << t->llvmName << " " << v << ", ptr " << addr << alignSuffix(t) << dataTag() << "\n";
        break;
    }
    case StmtKind::Delete: emitDelete(static_cast<const DeleteStmt&>(s)); break;
    case StmtKind::Switch: emitSwitch(static_cast<const SwitchStmt&>(s)); break;
    case StmtKind::Continue: { // like break, but to the innermost loop's next pass
        size_t k = breakTargets_.size();
        while (breakTargets_[k - 1].continueLabel.empty()) --k;
        BreakTarget& t = breakTargets_[k - 1];
        releaseScopes(t.depth);
        body_ << "  br label %" << t.continueLabel << "\n";
        terminated_ = true;
        break;
    }
    case StmtKind::Break: { // releases what the scopes inside the switch or loop own, then jumps past its end
        BreakTarget& t = breakTargets_.back();
        releaseScopes(t.depth);
        body_ << "  br label %" << t.label << "\n";
        t.used = true;
        terminated_ = true;
        break;
    }
    case StmtKind::Lock: { // lock (m) { ... }: a scope whose only owned value unlocks m when it ends, however it ends
        auto& l = static_cast<const LockStmt&>(s);
        std::string m = emitAddr(*l.mutex), slot = tempSlot(Type::lockGuard());
        freeExprTemps();
        body_ << "  call void @vizc_mutex_lock(ptr " << m << ")\n";
        body_ << "  store ptr " << m << ", ptr " << slot << ", align 8\n";
        owned_.emplace_back();
        owned_.back().push_back({slot, Type::lockGuard()});
        emitStmt(*l.body);
        if (!terminated_) releaseScopes(owned_.size() - 1);
        owned_.pop_back();
        break;
    }
    case StmtKind::Return: {
        auto& r = static_cast<const ReturnStmt&>(s);
        if (r.value && curRet_->isRef) { // return x; from a T& function: x's address (null for an empty one)
            std::string v = addrNoRefCheck(*r.value);
            freeExprTemps();
            releaseScopes(0);
            emitProfileExit();
            body_ << "  ret ptr " << v << "\n";
        } else if (r.value && isMemoryValue(*curRet_)) {
            // A struct, string, array...: built in the caller's slot (sret), or in a slot here and returned in a register.
            const Type* t = curRet_->type;
            std::string reg = structRegister(t);
            std::string dst = reg.empty() ? std::string("%sret") : tempSlot(t);
            const VarSymbol* local = nullptr;
            if (r.value->kind == ExprKind::VarRef) local = static_cast<const VarRefExpr&>(*r.value).sym;
            if (local && needsDrop(t) && !local->isRef && (local->storage == VarSymbol::Storage::Local ||
                                                           local->storage == VarSymbol::Storage::Param)) {
                // return v; moves a local out: its bytes are copied, and it's left empty, so freeing it frees nothing
                emitCopy(dst, local->irName, t);
                emitZero(local->irName, t);
            } else {
                emitValueInto(*r.value, dst); // a copy (cloning what it owns), a { ... } list, or a call's result
            }
            freeExprTemps();
            releaseScopes(0);
            emitProfileExit();
            if (reg.empty()) {
                body_ << "  ret void\n";
            } else {
                std::string v = tmp();
                body_ << "  " << v << " = load " << reg << ", ptr " << dst << alignSuffix(t) << "\n";
                body_ << "  ret " << reg << " " << v << "\n";
            }
        } else if (r.value) {
            std::string v = emitExpr(*r.value);
            freeExprTemps();
            releaseScopes(0);
            emitProfileExit();
            body_ << "  ret " << r.value->type->llvmName << " " << v << "\n";
        } else {
            freeExprTemps();
            releaseScopes(0);
            emitProfileExit();
            body_ << "  ret void\n";
        }
        terminated_ = true;
        break;
    }
    case StmtKind::If: {
        // Each condition branches to its body or to the next test; bodies that finish fall through to the end.
        auto& is = static_cast<const IfStmt&>(s);
        std::string end = newLabel("if.end");
        bool reachesEnd = false;
        for (size_t i = 0; i < is.branches.size(); ++i) {
            auto& br = is.branches[i];
            bool lastTest = i + 1 == is.branches.size();
            std::string cond = emitExpr(*br.cond);
            freeExprTemps();
            std::string then = newLabel("if.then");
            std::string next = !lastTest ? newLabel("if.elif") : is.elseBody ? newLabel("if.else") : end;
            if (next == end) reachesEnd = true;
            body_ << "  br i1 " << cond << ", label %" << then << ", label %" << next << "\n";
            startBlock(then);
            emitStmt(*br.body);
            if (!terminated_) {
                body_ << "  br label %" << end << "\n";
                reachesEnd = true;
            }
            if (next != end) startBlock(next);
        }
        if (is.elseBody) {
            emitStmt(*is.elseBody);
            if (!terminated_) {
                body_ << "  br label %" << end << "\n";
                reachesEnd = true;
            }
        }
        if (reachesEnd) startBlock(end);
        else terminated_ = true; // every branch returned
        break;
    }
    case StmtKind::Iterate: {
        // A hidden i64 counter drives the loop; each pass copies it into the index variable, so the body
        // can change its index or item without changing which element comes next. A dynamic array's size
        // and data pointer are read again on every pass, because the body may resize it.
        // A hashtable is walked slot by slot with a hidden cursor; the index counts the items seen.
        auto& it = static_cast<const IterateStmt&>(s);
        const Type* at = it.array->type;
        const Type* et = at->elem;
        std::string base = emitAddr(*it.array); // the array (or its header) stays put, so this is computed once
        owned_.emplace_back(std::move(exprTemps_)); // a returned array is kept until the loop ends
        exprTemps_.clear();
        std::string ctr = "%.iter" + std::to_string(++labelCounter_);
        allocas_ << "  " << ctr << " = alloca i64, align 8\n";
        std::string cursor;
        if (at->isHashTable()) {
            cursor = ctr + ".cursor";
            allocas_ << "  " << cursor << " = alloca i32, align 4\n";
            body_ << "  store i32 0, ptr " << cursor << ", align 4\n";
        }
        allocas_ << "  " << it.indexSym.irName << " = alloca i32, align 4\n";
        if (it.itemSym.isRef) allocas_ << "  " << it.itemSym.irName << " = alloca ptr, align 8\n";
        else allocas_ << "  " << it.itemSym.irName << " = alloca " << et->llvmName << alignSuffix(et) << "\n";
        dbgDeclareVar(it.indexSym, s.loc);
        dbgDeclareVar(it.itemSym, s.loc);
        std::string cond = newLabel("iter.cond"), bodyL = newLabel("iter.body"), next = newLabel("iter.next"),
                    end = newLabel("iter.end");
        body_ << "  store i64 0, ptr " << ctr << ", align 8\n";
        body_ << "  br label %" << cond << "\n";
        startBlock(cond);
        std::string i = tmp(), c = tmp();
        body_ << "  " << i << " = load i64, ptr " << ctr << ", align 8\n";
        std::string slot;
        if (at->isHashTable()) {
            unsigned ss, io;
            htLayout(at, ss, io);
            slot = tmp();
            body_ << "  " << slot << " = call ptr @vizc_ht_next(ptr " << base << ", ptr " << cursor << ", i64 " << ss
                  << ", i64 " << io << ")\n";
            body_ << "  " << c << " = icmp ne ptr " << slot << ", null\n";
        } else {
            std::string count;
            if (at->isArray()) count = std::to_string(at->count);
            else {
                std::string size = tmp();
                count = tmp();
                body_ << "  " << size << " = load i32, ptr " << base << ", align 8" << headerTag() << "\n";
                body_ << "  " << count << " = zext i32 " << size << " to i64\n";
            }
            body_ << "  " << c << " = icmp ult i64 " << i << ", " << count << "\n";
        }
        body_ << "  br i1 " << c << ", label %" << bodyL << ", label %" << end << "\n";
        startBlock(bodyL);
        std::string i32v = tmp(), p = tmp();
        body_ << "  " << i32v << " = trunc i64 " << i << " to i32\n";
        body_ << "  store i32 " << i32v << ", ptr " << it.indexSym.irName << ", align 4\n";
        if (at->isHashTable()) {
            if (at->elemIsRef) body_ << "  " << p << " = load ptr, ptr " << slot << ", align 8\n"; // the reference held
            else p = slot;
        } else if (at->isArray()) {
            body_ << "  " << p << " = getelementptr inbounds " << at->llvmName << ", ptr " << base << ", i64 0, i64 " << i
                  << "\n";
        } else {
            std::string dataPtr = tmp(), data = tmp();
            body_ << "  " << dataPtr << " = getelementptr inbounds %vizc.arr, ptr " << base << ", i32 0, i32 2\n";
            body_ << "  " << data << " = load ptr, ptr " << dataPtr << ", align 8" << headerTag() << "\n";
            body_ << "  " << p << " = getelementptr inbounds " << et->llvmName << ", ptr " << data << ", i64 " << i << "\n";
        }
        // A copied item that owns heap memory is the pass's own, freed when the pass ends (or a break leaves).
        breakTargets_.push_back({end, owned_.size(), false, next});
        owned_.emplace_back();
        if (it.itemSym.isRef) {
            body_ << "  store ptr " << p << ", ptr " << it.itemSym.irName << ", align 8\n";
        } else {
            emitClone(it.itemSym.irName, p, et);
            if (needsDrop(et)) owned_.back().push_back({it.itemSym.irName, et});
        }
        emitStmt(*it.body);
        breakTargets_.pop_back();
        if (!terminated_) {
            releaseScopes(owned_.size() - 1);
            body_ << "  br label %" << next << "\n";
        }
        owned_.pop_back();
        startBlock(next);
        std::string i2 = tmp(), i3 = tmp();
        body_ << "  " << i2 << " = load i64, ptr " << ctr << ", align 8\n";
        body_ << "  " << i3 << " = add i64 " << i2 << ", 1\n";
        body_ << "  store i64 " << i3 << ", ptr " << ctr << ", align 8\n";
        body_ << "  br label %" << cond << "\n";
        startBlock(end);
        releaseScopes(owned_.size() - 1);
        owned_.pop_back();
        break;
    }
    case StmtKind::Loop: {
        // first, last and step are evaluated once. `step` is the size of each step (countdown's step negated),
        // and a hidden counter drives the loop and is copied into the index each pass. The loop stops when the
        // distance left to `last` is less than a step, so it never steps past the type's max or min.
        auto& lp = static_cast<const LoopStmt&>(s);
        const Type* t = lp.indexSym.type;
        std::string ty = t->llvmName, al = alignSuffix(t);
        std::string first = emitExpr(*lp.first);
        std::string last = emitExpr(*lp.last);
        std::string step = lp.step ? emitExpr(*lp.step) : "1";
        freeExprTemps();
        if (!lp.stepChecked) { // a step known only when it runs: above 0 for countup, below 0 for countdown
            std::string ok = tmp(), wide = tmp();
            std::string good = newLabel("loop.step.ok"), bad = newLabel("loop.step.fail");
            const char* cmp = lp.down ? "slt " : t->isSigned ? "sgt " : "ne ";
            body_ << "  " << ok << " = icmp " << cmp << ty << " " << step << ", 0\n";
            body_ << "  br i1 " << ok << ", label %" << good << ", label %" << bad << "\n";
            startBlock(bad);
            if (t->bits < 64)
                body_ << "  " << wide << " = " << (t->isSigned ? "sext " : "zext ") << ty << " " << step << " to i64\n";
            else
                wide = step;
            body_ << "  call void @vizc_loop_step_fail(i64 " << wide << ", i32 " << (lp.down ? 1 : 0) << ")\n  unreachable\n";
            startBlock(good);
            if (lp.down) { // its size; INT_MIN's size, 2^(N-1), is right when compared unsigned
                std::string size = tmp();
                body_ << "  " << size << " = sub " << ty << " 0, " << step << "\n";
                step = size;
            }
        }
        std::string ctr = "%.loop" + std::to_string(++labelCounter_);
        allocas_ << "  " << ctr << " = alloca " << ty << al << "\n";
        allocas_ << "  " << lp.indexSym.irName << " = alloca " << ty << al << "\n";
        dbgDeclareVar(lp.indexSym, s.loc);
        std::string bodyL = newLabel("loop.body"), next = newLabel("loop.next"), end = newLabel("loop.end");
        std::string any = tmp();
        const char* inRange = lp.down ? (t->isSigned ? "sge " : "uge ") : (t->isSigned ? "sle " : "ule ");
        body_ << "  store " << ty << " " << first << ", ptr " << ctr << al << "\n";
        body_ << "  " << any << " = icmp " << inRange << ty << " " << first << ", " << last << "\n";
        body_ << "  br i1 " << any << ", label %" << bodyL << ", label %" << end << "\n";
        startBlock(bodyL);
        std::string i = tmp();
        body_ << "  " << i << " = load " << ty << ", ptr " << ctr << al << "\n";
        body_ << "  store " << ty << " " << i << ", ptr " << lp.indexSym.irName << al << "\n";
        breakTargets_.push_back({end, owned_.size(), false, next});
        emitStmt(*lp.body);
        breakTargets_.pop_back();
        if (!terminated_) body_ << "  br label %" << next << "\n";
        startBlock(next);
        std::string i2 = tmp(), left = tmp(), done = tmp(), i3 = tmp();
        body_ << "  " << i2 << " = load " << ty << ", ptr " << ctr << al << "\n";
        // The distance left fits unsigned, since the counter never passes last.
        if (lp.down) body_ << "  " << left << " = sub " << ty << " " << i2 << ", " << last << "\n";
        else body_ << "  " << left << " = sub " << ty << " " << last << ", " << i2 << "\n";
        body_ << "  " << done << " = icmp ult " << ty << " " << left << ", " << step << "\n";
        std::string more = newLabel("loop.more");
        body_ << "  br i1 " << done << ", label %" << end << ", label %" << more << "\n";
        startBlock(more);
        body_ << "  " << i3 << " = " << (lp.down ? "sub " : "add ") << ty << " " << i2 << ", " << step << "\n";
        body_ << "  store " << ty << " " << i3 << ", ptr " << ctr << al << "\n";
        body_ << "  br label %" << bodyL << "\n";
        startBlock(end);
        break;
    }
    case StmtKind::While: {
        auto& w = static_cast<const WhileStmt&>(s);
        std::string cond = newLabel("while.cond"), bodyL = newLabel("while.body"), end = newLabel("while.end");
        body_ << "  br label %" << cond << "\n";
        startBlock(cond);
        std::string c = emitExpr(*w.cond);
        freeExprTemps();
        body_ << "  br i1 " << c << ", label %" << bodyL << ", label %" << end << "\n";
        startBlock(bodyL);
        breakTargets_.push_back({end, owned_.size(), false, cond});
        emitStmt(*w.body);
        breakTargets_.pop_back();
        if (!terminated_) body_ << "  br label %" << cond << "\n";
        startBlock(end);
        break;
    }
    case StmtKind::Expr: {
        const Expr& e = *static_cast<const ExprStmt&>(s).expr;
        if (isRefCall(e)) { // find(x); on its own: just the call
            emitRefCall(e);
            break;
        }
        if (isValueCall(e)) { // make(); on its own: the result is freed at once
            std::string slot = emitValueCall(e, nullptr);
            if (needsDrop(e.type)) emitDrop(slot, e.type);
            break;
        }
        if (e.type && e.type->isString() && e.kind != ExprKind::Call) {
            std::string t = tempString(); // e.g. "a" + s; on its own: build it and free it
            emitStringInto(e, t);
            body_ << "  call void @vizc_str_release(ptr " << t << ")\n";
            break;
        }
        emitExpr(e);
        break;
    }
    }
}

// switch (v) { case a: ... default: ... };  An integer or enum switch is an LLVM switch on the value. A string
// switch first compares the string with each case's literal, picking the number of the case that matches (or -1),
// then switches on that. Each case's body ends by jumping past the switch; break; does the same from inside it.
void IrGen::emitSwitch(const SwitchStmt& sw) {
    std::string end = newLabel("switch.end");
    std::vector<std::string> labels;
    std::string defaultLabel = end;
    for (auto& c : sw.cases) {
        labels.push_back(newLabel(c.isDefault ? "switch.default" : "switch.case"));
        if (c.isDefault) defaultLabel = labels.back();
    }
    const Type* t = sw.value->type;
    std::ostringstream arms;
    if (t->isString()) {
        std::vector<std::string> temps;
        std::string p = stringPtr(*sw.value, temps);
        std::string pick = "-1";
        for (size_t k = 0; k < sw.cases.size(); ++k)
            for (auto& v : sw.cases[k].values) {
                auto& lit = static_cast<const StringLitExpr&>(*v);
                std::string eq = tmp(), hit = tmp(), sel = tmp();
                body_ << "  " << eq << " = call i32 @vizc_str_equals(ptr " << p << ", ptr " << lit.irName << ", i64 "
                      << lit.value.size() << ")\n";
                body_ << "  " << hit << " = icmp ne i32 " << eq << ", 0\n";
                body_ << "  " << sel << " = select i1 " << hit << ", i32 " << k << ", i32 " << pick << "\n";
                pick = sel;
            }
        for (auto& tmpStr : temps) body_ << "  call void @vizc_str_release(ptr " << tmpStr << ")\n";
        freeExprTemps();
        for (size_t k = 0; k < sw.cases.size(); ++k)
            if (!sw.cases[k].values.empty()) arms << " i32 " << k << ", label %" << labels[k];
        body_ << "  switch i32 " << pick << ", label %" << defaultLabel << " [" << arms.str() << " ]\n";
    } else {
        std::string v = emitExpr(*sw.value);
        freeExprTemps();
        for (size_t k = 0; k < sw.cases.size(); ++k)
            for (int64_t c : sw.cases[k].consts) arms << " " << t->llvmName << " " << c << ", label %" << labels[k];
        // One line, so a debug location can go on the end of it.
        body_ << "  switch " << t->llvmName << " " << v << ", label %" << defaultLabel << " [" << arms.str() << " ]\n";
    }
    bool reachesEnd = defaultLabel == end;
    breakTargets_.push_back({end, owned_.size()});
    for (size_t k = 0; k < sw.cases.size(); ++k) {
        startBlock(labels[k]);
        emitStmt(*sw.cases[k].body);
        if (!terminated_) {
            body_ << "  br label %" << end << "\n";
            reachesEnd = true;
        }
    }
    if (breakTargets_.back().used) reachesEnd = true;
    breakTargets_.pop_back();
    if (reachesEnd) startBlock(end);
    else terminated_ = true; // every case returned
}

// ---------------------------------------------------------------- expressions

std::string IrGen::addrNoRefCheck(const Expr& e) {
    skipRefCheck_ = true; // applies to e itself; anything inside e (r.field's r) is still checked
    std::string a = emitAddr(e);
    skipRefCheck_ = false;
    return a;
}

// debug: stop with "empty reference 'name' used at file(line,col)" if ptr is 0.
void IrGen::refCheck(const std::string& ptr, const Expr& e, const std::string& name) {
    std::string ok = tmp();
    std::string good = newLabel("ref.ok"), bad = newLabel("ref.empty");
    size_t id = refMessages_.size();
    std::string file = e.loc.file ? diag_.fileName(e.loc.file) : sourceName_;
    file = file.substr(file.find_last_of("/\\") + 1); // just its name, like the main file's
    refMessages_.push_back("vizc: empty reference '" + name + "' used at " + file + "(" +
                           std::to_string(e.loc.line) + "," + std::to_string(e.loc.col) + ")\n");
    body_ << "  " << ok << " = icmp ne ptr " << ptr << ", null\n";
    body_ << "  br i1 " << ok << ", label %" << good << ", label %" << bad << "\n";
    body_ << bad << ":\n";
    body_ << "  call void @vizc_ref_fail(ptr @.refmsg." << id << ")\n  unreachable\n";
    startBlock(good);
}

// A constant C string for the runtime's messages.
std::string IrGen::message(const std::string& text) {
    refMessages_.push_back(text);
    return "@.refmsg." + std::to_string(refMessages_.size() - 1);
}

std::string IrGen::where(const SourceLoc& loc) {
    std::string file = loc.file ? diag_.fileName(loc.file) : sourceName_;
    file = file.substr(file.find_last_of("/\\") + 1); // just its name, like the main file's
    return file + "(" + std::to_string(loc.line) + "," + std::to_string(loc.col) + ")";
}

// new(type): the runtime makes a zeroed object of the reflect_type's size and calls its $init, giving a pointer to it typed
// as `type`, or an empty pointer if `type` is empty or can't be made (void, a function type, reflection data). With
// --debug or --profile it has the same header as new T's objects, so delete, the leak report and the heap view work.
std::string IrGen::emitTypedNew(const NewExpr& n) {
    std::string rt = addrNoRefCheck(*n.typeExpr), slot = tempSlot(Type::pointer());
    bool header = debug_ || profile_;
    body_ << "  call void @vizc_new_typed(ptr " << slot << ", ptr " << rt << ", ptr "
          << (header ? message("made with new(type) at " + where(n.loc)) : std::string("null")) << ", i32 "
          << (header ? 1 : 0) << ")\n";
    return slot;
}

// p.member(i) and p.item(i): the runtime works them out from p's reflect_type.
std::string IrGen::emitPointerMethod(const MethodCallExpr& c) {
    std::string v = emitExpr(*c.object), src = tempSlot(Type::pointer());
    body_ << "  store %vizc.ptr " << v << ", ptr " << src << ", align 8\n";
    std::string i = emitExpr(*c.args[0]), out = tempSlot(Type::pointer());
    body_ << "  call void @vizc_ptr_" << (c.pointerMethod == MethodCallExpr::PointerMethod::Member ? "member" : "item")
          << "(ptr " << out << ", ptr " << src << ", i32 " << i << ")\n";
    return out;
}

// new T: a zeroed block from the runtime (in a debug build, with a header naming it, for delete's checks and the
// leak report), then T's default value or the { ... } list built in it.
std::string IrGen::emitNew(const NewExpr& n) {
    const Type* t = n.type;
    unsigned size = std::max(typeSize(t), 1u);
    std::string p = tmp();
    if (debug_ || profile_)
        body_ << "  " << p << " = call ptr @vizc_new_dbg(i64 " << size << ", ptr "
              << message(t->name + " made with new at " + where(n.loc)) << ", ptr "
              << (profile_ ? reflectName(t) : std::string("null")) << ")\n";
    else
        body_ << "  " << p << " = call ptr @vizc_new(i64 " << size << ")\n";
    if (n.init) emitValueInto(*n.init, p);
    else emitNonZeroDefaults(p, t); // the runtime zeroed the rest
    return p;
}

// delete r; frees what the object owns, then the object, then empties r. A pointer's object is freed by its
// reflect_type, which names its type. Deleting an empty reference or pointer does nothing.
void IrGen::emitDelete(const DeleteStmt& d) {
    const Expr& e = *d.target;
    bool viaRef = (e.kind == ExprKind::VarRef && static_cast<const VarRefExpr&>(e).sym->isRef) || isRefField(e);
    if (e.type->isInterface() && !viaRef) { // delete s; frees the object through its vtable's drop function (slot 1)
        std::string slot = emitAddr(e), v = tmp(), obj = tmp(), vt = tmp();
        body_ << "  " << v << " = load %vizc.ptr, ptr " << slot << ", align 8\n";
        body_ << "  " << obj << " = extractvalue %vizc.ptr " << v << ", 0\n";
        body_ << "  " << vt << " = extractvalue %vizc.ptr " << v << ", 1\n";
        if (debug_) body_ << "  call void @vizc_delete_check(ptr " << obj << ", ptr " << message("delete at " + where(d.loc)) << ")\n";
        std::string has = tmp(), dropLabel = newLabel("del.drop"), callLabel = newLabel("del.call"), end = newLabel("del.end");
        body_ << "  " << has << " = icmp ne ptr " << vt << ", null\n";
        body_ << "  br i1 " << has << ", label %" << dropLabel << ", label %" << end << "\n";
        startBlock(dropLabel);
        std::string fslot = tmp(), fn = tmp(), any = tmp();
        body_ << "  " << fslot << " = getelementptr inbounds ptr, ptr " << vt << ", i64 1\n";
        body_ << "  " << fn << " = load ptr, ptr " << fslot << ", align 8\n";
        body_ << "  " << any << " = icmp ne ptr " << fn << ", null\n";
        body_ << "  br i1 " << any << ", label %" << callLabel << ", label %" << end << "\n";
        startBlock(callLabel);
        body_ << "  call void " << fn << "(ptr " << obj << ")\n";
        body_ << "  br label %" << end << "\n";
        startBlock(end);
        body_ << "  call void " << (debug_ || profile_ ? "@vizc_delete_dbg" : "@vizc_delete") << "(ptr " << obj << ")\n";
        body_ << "  store %vizc.ptr zeroinitializer, ptr " << slot << ", align 8\n";
        return;
    }
    std::string slot; // where the reference's address (or the pointer) is held, to empty it after
    if (e.kind == ExprKind::VarRef) {
        slot = static_cast<const VarRefExpr&>(e).sym->irName;
    } else if (isRefField(e)) {
        auto& m = static_cast<const MemberExpr&>(e);
        slot = fieldAddr(m.object->type, emitAddr(*m.object), m.fieldIndex);
    } else {
        slot = emitAddr(e); // a pointer: { object, reflect_type }
    }
    bool isPointer = e.type->isPointer() && !(e.kind == ExprKind::VarRef && static_cast<const VarRefExpr&>(e).sym->isRef) &&
                     !isRefField(e);
    std::string obj = tmp();
    body_ << "  " << obj << " = load ptr, ptr " << slot << ", align 8\n";
    std::string msg = debug_ ? message("delete at " + where(d.loc)) : "";
    if (debug_) body_ << "  call void @vizc_delete_check(ptr " << obj << ", ptr " << msg << ")\n"; // before dropping
    // Free what it owns: for a reference, by its type; for a pointer, with the $drop function of the reflect_type it holds
    // (null if there's nothing to free), which works whichever file's reflection data that is.
    if (isPointer && reflectStruct_) {
        std::string rtPtr = tmp(), rt = tmp(), has = tmp(), fn = tmp(), any = tmp();
        std::string typeLabel = newLabel("del.type"), callLabel = newLabel("del.call"), end = newLabel("del.end");
        body_ << "  " << rtPtr << " = getelementptr inbounds %vizc.ptr, ptr " << slot << ", i32 0, i32 1\n";
        body_ << "  " << rt << " = load ptr, ptr " << rtPtr << ", align 8\n";
        body_ << "  " << has << " = icmp ne ptr " << rt << ", null\n"; // an empty pointer has no type
        body_ << "  br i1 " << has << ", label %" << typeLabel << ", label %" << end << "\n";
        startBlock(typeLabel);
        std::string fslot = fieldAddr(reflectStruct_, rt, reflectStruct_->structDecl->findField("$drop"));
        body_ << "  " << fn << " = load ptr, ptr " << fslot << ", align 8\n";
        body_ << "  " << any << " = icmp ne ptr " << fn << ", null\n";
        body_ << "  br i1 " << any << ", label %" << callLabel << ", label %" << end << "\n";
        startBlock(callLabel);
        body_ << "  call void " << fn << "(ptr " << obj << ")\n";
        body_ << "  br label %" << end << "\n";
        startBlock(end);
    } else if (!isPointer && needsDrop(e.type)) {
        std::string end = newLabel("del.end"), nonNull = tmp(), dropLabel = newLabel("del.drop");
        body_ << "  " << nonNull << " = icmp ne ptr " << obj << ", null\n";
        body_ << "  br i1 " << nonNull << ", label %" << dropLabel << ", label %" << end << "\n";
        startBlock(dropLabel);
        emitDrop(obj, e.type);
        body_ << "  br label %" << end << "\n";
        startBlock(end);
    }
    body_ << "  call void " << (debug_ || profile_ ? "@vizc_delete_dbg" : "@vizc_delete") << "(ptr " << obj << ")\n";
    if (isPointer) body_ << "  store %vizc.ptr zeroinitializer, ptr " << slot << ", align 8\n";
    else body_ << "  store ptr null, ptr " << slot << ", align 8\n";
}

// The methods of atomic<T>, atomic_flag, mutex, semaphore and thread. Atomics are LLVM atomic instructions,
// all sequentially consistent; the rest call the runtime.
std::string IrGen::emitSyncMethod(const MethodCallExpr& c) {
    using SM = MethodCallExpr::SyncMethod;
    const Type* t = c.object->type;
    std::string obj = emitAddr(*c.object), r = tmp();
    std::string ty = t->llvmName, al = ", align " + std::to_string(std::max(1u, t->bits / 8));
    bool isBool = t->isAtomic() && t->elem->isBool();
    auto arg = [&](size_t i) { // an atomic's operand, a bool widened to its byte
        std::string v = emitExpr(*c.args[i]);
        if (!isBool) return v;
        std::string w = tmp();
        body_ << "  " << w << " = zext i1 " << v << " to i8\n";
        return w;
    };
    auto result = [&](const std::string& v) { // a bool's byte back to a bool
        if (!isBool) return v;
        std::string b = tmp();
        body_ << "  " << b << " = icmp ne i8 " << v << ", 0\n";
        return b;
    };
    auto rmw = [&](const char* op, const std::string& v) {
        std::string o = tmp();
        body_ << "  " << o << " = atomicrmw " << op << " ptr " << obj << ", " << ty << " " << v << " seq_cst" << al << "\n";
        return o;
    };
    auto toBool = [&](const std::string& i32v) {
        std::string b = tmp();
        body_ << "  " << b << " = icmp ne i32 " << i32v << ", 0\n";
        return b;
    };
    switch (c.syncMethod) {
    case SM::Load:
    case SM::Test:
        body_ << "  " << r << " = load atomic " << ty << ", ptr " << obj << " seq_cst" << al << "\n";
        if (c.syncMethod == SM::Test) {
            std::string b = tmp();
            body_ << "  " << b << " = icmp ne i8 " << r << ", 0\n";
            return b;
        }
        return result(r);
    case SM::Store: {
        std::string v = arg(0);
        body_ << "  store atomic " << ty << " " << v << ", ptr " << obj << " seq_cst" << al << "\n";
        return "";
    }
    case SM::Clear: body_ << "  store atomic i8 0, ptr " << obj << " seq_cst, align 1\n"; return "";
    case SM::Exchange: return result(rmw("xchg", arg(0)));
    case SM::Add: return rmw("add", arg(0));
    case SM::Sub: return rmw("sub", arg(0));
    case SM::And: return rmw("and", arg(0));
    case SM::Or: return rmw("or", arg(0));
    case SM::Xor: return rmw("xor", arg(0));
    case SM::TestAndSet: {
        std::string o = rmw("xchg", "1"), b = tmp();
        body_ << "  " << b << " = icmp ne i8 " << o << ", 0\n";
        return b;
    }
    case SM::CompareExchange: {
        std::string expected = arg(0), desired = arg(1), ok = tmp();
        body_ << "  " << r << " = cmpxchg ptr " << obj << ", " << ty << " " << expected << ", " << ty << " " << desired
              << " seq_cst seq_cst" << al << "\n";
        body_ << "  " << ok << " = extractvalue { " << ty << ", i1 } " << r << ", 1\n";
        return ok;
    }
    case SM::Lock: body_ << "  call void @vizc_mutex_lock(ptr " << obj << ")\n"; return "";
    case SM::Unlock:
        body_ << "  call void @vizc_mutex_unlock(ptr " << obj << ", ptr " << (debug_ ? message("at " + where(c.loc)) : "null")
              << ")\n";
        return "";
    case SM::TryLock: body_ << "  " << r << " = call i32 @vizc_mutex_trylock(ptr " << obj << ")\n"; return toBool(r);
    case SM::Signal:
    {
        std::string n = c.args.empty() ? "1" : emitExpr(*c.args[0]);
        body_ << "  call void @vizc_sem_signal(ptr " << obj << ", i32 " << n << ")\n";
    }
        return "";
    case SM::Wait:
    {
        std::string ms = c.args.empty() ? "-1" : emitExpr(*c.args[0]);
        body_ << "  " << r << " = call i32 @vizc_sem_wait(ptr " << obj << ", i32 " << ms << ")\n";
    }
        return c.args.empty() ? "" : toBool(r);
    case SM::Join: {
        if (c.args.empty()) {
            body_ << "  " << r << " = call i32 @vizc_thread_join(ptr " << obj << ", i32 -1)\n";
            std::string v = tmp();
            body_ << "  " << v << " = call i32 @vizc_thread_result(ptr " << obj << ")\n";
            return v;
        }
        std::string ms = emitExpr(*c.args[0]);
        body_ << "  " << r << " = call i32 @vizc_thread_join(ptr " << obj << ", i32 " << ms << ")\n";
        return toBool(r);
    }
    case SM::Running: body_ << "  " << r << " = call i32 @vizc_thread_running(ptr " << obj << ")\n"; return toBool(r);
    case SM::Start: {
        std::string name = "null";
        if (c.args.size() == 2) {
            name = tempSlot(Type::string());
            emitValueInto(*c.args[1], name);
        }
        if (c.startMethod) { // t.start(w.run): run(&w) on the new thread
            auto& m = static_cast<const MemberExpr&>(*c.args[0]);
            std::string self = emitAddr(*m.object);
            body_ << "  call void @vizc_thread_start(ptr " << obj << ", ptr " << c.startMethod->irName << ", ptr " << self
                  << ", i32 " << (c.startMethod->ret.type->isVoid() ? 0 : 1) << ", ptr " << name << ")\n";
        } else { // a lambda or function value: the runtime keeps its own copy
            const Type* ft = c.args[0]->type;
            std::string fn;
            if (c.args[0]->kind == ExprKind::Lambda) {
                fn = tempSlot(ft);
                emitValueInto(*c.args[0], fn);
            } else {
                fn = emitAddr(*c.args[0]);
            }
            body_ << "  call void @vizc_thread_start_fn(ptr " << obj << ", ptr " << fn << ", i32 "
                  << (ft->funcDecl->sig.ret.type->isVoid() ? 0 : 1) << ", ptr " << name << ")\n";
            if (c.args[0]->kind == ExprKind::Lambda) body_ << "  call void @vizc_fn_release(ptr " << fn << ")\n";
        }
        if (name != "null") body_ << "  call void @vizc_str_release(ptr " << name << ")\n";
        return "";
    }
    default: return "";
    }
}

// T& f(): the call, giving the address the function returned (null for an empty reference).
// breakpoint(): stops here if a debugger is attached. assert(cond[, msg]): in a debug build, stops the program with
// the message, the place and the stack if cond is false (a release build doesn't evaluate it). dump(x): prints x
// through its reflect_type. stacktrace() on its own: built and dropped.
std::string IrGen::emitDebugBuiltin(const CallExpr& c) {
    using B = CallExpr::Builtin;
    switch (c.builtin) {
    case B::Breakpoint: {
        std::string d = tmp(), b = tmp(), stop = newLabel("bp.stop"), go = newLabel("bp.go");
        body_ << "  " << d << " = call i32 @vizc_debugger_present()\n";
        body_ << "  " << b << " = icmp ne i32 " << d << ", 0\n";
        body_ << "  br i1 " << b << ", label %" << stop << ", label %" << go << "\n";
        startBlock(stop);
        body_ << "  call void @llvm.debugtrap()\n";
        body_ << "  br label %" << go << "\n";
        startBlock(go);
        return "";
    }
    case B::Assert: {
        if (!debug_) return "";
        std::string cond = emitExpr(*c.args[0]);
        std::string fail = newLabel("assert.fail"), ok = newLabel("assert.ok");
        body_ << "  br i1 " << cond << ", label %" << ok << ", label %" << fail << "\n";
        startBlock(fail);
        std::string msg = "null";
        if (c.args.size() == 2) {
            std::vector<std::string> temps; // never freed: the program stops
            size_t mark = exprTemps_.size();
            msg = stringPtr(*c.args[1], temps);
            exprTemps_.resize(mark);
        }
        body_ << "  call void @vizc_assert_fail(ptr " << message("at " + where(c.loc)) << ", ptr " << msg << ")\n";
        body_ << "  unreachable\n";
        startBlock(ok);
        return "";
    }
    case B::Dump: {
        const Expr& x = *c.args[0];
        std::string addr;
        std::vector<std::string> temps;
        if (x.type->isString()) addr = stringPtr(x, temps);
        else if (x.addressable() || isAggregate(x.type) || needsDrop(x.type)) addr = addrNoRefCheck(x);
        else {
            addr = tempSlot(x.type);
            emitValueInto(x, addr);
        }
        std::string label = c.label.empty() ? "null" : message(c.label);
        body_ << "  call void @vizc_dump(ptr " << addr << ", ptr " << reflectName(x.type) << ", ptr " << label << ")\n";
        for (auto& t : temps) body_ << "  call void @vizc_str_release(ptr " << t << ")\n";
        return "";
    }
    case B::Inspect:
    case B::Uninspect: {
        const Expr& x = *c.args[0];
        std::string addr = addrNoRefCheck(x);
        if (c.builtin == B::Uninspect) {
            body_ << "  call void @vizc_inspect_remove(ptr " << addr << ", ptr " << reflectName(x.type) << ")\n";
            return "";
        }
        std::vector<std::string> temps;
        std::string name = c.args.size() == 2 ? stringPtr(*c.args[1], temps) : "null";
        std::string label = c.label.empty() ? "null" : message(c.label);
        body_ << "  call void @vizc_inspect_add(ptr " << addr << ", ptr " << reflectName(x.type) << ", ptr " << label
              << ", ptr " << name << ")\n";
        for (auto& t : temps) body_ << "  call void @vizc_str_release(ptr " << t << ")\n";
        return "";
    }
    case B::Stacktrace: { // on its own: made and dropped
        std::string t = tempString();
        emitStringInto(c, t);
        body_ << "  call void @vizc_str_release(ptr " << t << ")\n";
        return "";
    }
    default: return "";
    }
}

std::string IrGen::emitRefCall(const Expr& e) {
    if (e.kind == ExprKind::Call) {
        auto& c = static_cast<const CallExpr&>(e);
        return emitCall(*c.fn, nullptr, c.args);
    }
    auto& c = static_cast<const MethodCallExpr&>(e);
    if (c.object->type->isFunction()) return emitFnCall(c);
    if (c.object->type->isInterface()) return emitIfaceCall(c);
    std::string self = emitAddr(*c.object);
    return emitCall(*c.fn, &self, c.args);
}

std::string IrGen::emitAddr(const Expr& e) {
    // A debug build checks a reference each time it's used. Binding one (:=, or passing it on to a
    // reference parameter) and testing .valid only copy or compare its address, so they don't check.
    bool check = debug_ && !skipRefCheck_;
    skipRefCheck_ = false;
    if (isValueCall(e)) { // make().x: the result, in a slot of its own, freed when the statement ends
        std::string slot = emitValueCall(e, nullptr);
        if (needsDrop(e.type)) exprTemps_.push_back({slot, e.type});
        return slot;
    }
    if (isRefCall(e)) { // find(x).y: the object the returned reference refers to
        std::string p = emitRefCall(e);
        if (check) refCheck(p, e, "the result of the call");
        return p;
    }
    if (e.kind == ExprKind::CompoundTarget) return compoundAddr_;
    if (e.kind == ExprKind::New) {
        auto& n = static_cast<const NewExpr&>(e);
        return n.typeExpr ? emitTypedNew(n) : emitNew(n);
    }
    if (e.kind == ExprKind::MethodCall &&
        static_cast<const MethodCallExpr&>(e).pointerMethod != MethodCallExpr::PointerMethod::None)
        return emitPointerMethod(static_cast<const MethodCallExpr&>(e));
    switch (e.kind) {
    case ExprKind::VarRef: {
        const VarSymbol* sym = static_cast<const VarRefExpr&>(e).sym;
        if (sym->storage == VarSymbol::Storage::Capture) { // the lambda's copy, in its capture block
            std::string t = tmp();
            body_ << "  " << t << " = getelementptr inbounds " << sym->envType << ", ptr %env, i32 0, i32 "
                  << sym->captureIndex << "\n";
            return t;
        }
        if (!sym->isRef) return sym->irName;
        std::string t = tmp(); // a reference: load the address it holds
        body_ << "  " << t << " = load ptr, ptr " << sym->irName << ", align 8\n";
        if (check) refCheck(t, e, sym->name);
        return t;
    }
    case ExprKind::This: return "%this";
    case ExprKind::NullPtr: return "null"; // bound to a reference: an empty one
    case ExprKind::Index: {
        auto& ix = static_cast<const IndexExpr&>(e);
        const Type* at = ix.object->type;
        std::string base = emitAddr(*ix.object);
        std::string idx = emitExpr(*ix.index);
        const Type* it = ix.index->type;
        if (it->bits < 64) { // indexes are i64; a negative signed index fails the unsigned bounds check
            std::string w = tmp();
            body_ << "  " << w << " = " << (it->isSigned ? "sext " : "zext ") << it->llvmName << " " << idx << " to i64\n";
            idx = w;
        }
        std::string p = tmp();
        if (at->isArray()) {
            if (!ix.constIndex) boundsCheck(idx, std::to_string(at->count));
            body_ << "  " << p << " = getelementptr inbounds " << at->llvmName << ", ptr " << base << ", i64 0, i64 " << idx
                  << "\n";
            return p;
        }
        // Dynamic (array<T> or string): check against the size, then index the data buffer.
        std::string size = tmp(), size64 = tmp(), dataPtr = tmp(), data = tmp();
        body_ << "  " << size << " = load i32, ptr " << base << ", align 8" << headerTag() << "\n";
        body_ << "  " << size64 << " = zext i32 " << size << " to i64\n";
        boundsCheck(idx, size64);
        body_ << "  " << dataPtr << " = getelementptr inbounds %vizc.arr, ptr " << base << ", i32 0, i32 2\n";
        body_ << "  " << data << " = load ptr, ptr " << dataPtr << ", align 8" << headerTag() << "\n";
        body_ << "  " << p << " = getelementptr inbounds " << at->elem->llvmName << ", ptr " << data << ", i64 " << idx
              << "\n";
        return p;
    }
    case ExprKind::Member: {
        auto& m = static_cast<const MemberExpr&>(e);
        if (m.pointerType) { // p.type: the reflect_type stored in the pointer (null when it's empty)
            std::string v = emitExpr(*m.object), t;
            if (m.object->type->isInterface()) t = ifaceType(v); // s.type: the one its vtable starts with
            else {
                t = tmp();
                body_ << "  " << t << " = extractvalue %vizc.ptr " << v << ", 1\n";
            }
            if (check) refCheck(t, e, "type");
            return t;
        }
        std::string base = emitAddr(*m.object);
        std::string t = fieldAddr(m.object->type, base, m.fieldIndex);
        if (m.object->type->isStruct() && m.object->type->structDecl->fields[m.fieldIndex].type.isRef) {
            std::string p = tmp(); // a reference field (reflection data only) holds the address it refers to
            body_ << "  " << p << " = load ptr, ptr " << t << ", align 8\n";
            if (check) refCheck(p, e, m.member);
            return p;
        }
        return t;
    }
    case ExprKind::Reflect: {
        auto& r = static_cast<const ReflectExpr&>(e);
        return r.symbol.empty() ? reflectName(r.target) : r.symbol;
    }
    case ExprKind::PtrDeref: { // T &r := p; p's object if its reflect_type is T's, otherwise empty
        auto& d = static_cast<const PtrDerefExpr&>(e);
        std::string v = emitExpr(*d.pointer);
        if (d.pointer->type->isRawPtr()) { // T &r := p; with a rawptr: p's address, unchecked
            if (check) refCheck(v, e, "rawptr");
            return v;
        }
        std::string obj = tmp(), rt, same = tmp(), r = tmp();
        body_ << "  " << obj << " = extractvalue %vizc.ptr " << v << ", 0\n";
        if (d.pointer->type->isInterface()) rt = ifaceType(v); // Circle &c := s;
        else {
            rt = tmp();
            body_ << "  " << rt << " = extractvalue %vizc.ptr " << v << ", 1\n";
        }
        body_ << "  " << same << " = icmp eq ptr " << rt << ", " << reflectName(e.type) << "\n";
        body_ << "  " << r << " = select i1 " << same << ", ptr " << obj << ", ptr null\n";
        if (check) refCheck(r, e, "pointer");
        return r;
    }
    case ExprKind::MethodCall: { // table.find(hash): the item, or null (an empty reference)
        auto& c = static_cast<const MethodCallExpr&>(e);
        const Type* ht = c.object->type;
        unsigned ss, io;
        htLayout(ht, ss, io);
        std::string h = emitExpr(*c.args[0]);
        std::string base = emitAddr(*c.object);
        std::string p = tmp();
        body_ << "  " << p << " = call ptr @vizc_ht_find" << (ht->elemIsRef ? "_ref" : "") << "(ptr " << base << ", i64 "
              << h << ", i64 " << ss << ", i64 " << io << ")\n";
        if (check) refCheck(p, e, "find(...)");
        return p;
    }
    default: return "undef"; // Sema guarantees lvalues
    }
}

std::string IrGen::emitCast(const std::string& v, const Type* from, const Type* to) {
    if (from->typedefBase) from = from->typedefBase; // a typedef is held exactly as its base type
    if (to->typedefBase) to = to->typedefBase;
    if (from->isEnum()) from = from->elem; // an enum is held as its integer type (i32 unless declared)
    if (to->isEnum()) to = to->elem;
    if (from == to) return v;
    if (from->isRawPtr() || to->isRawPtr()) { // rawptr <-> i64/u64: the address as a number
        std::string t = tmp();
        body_ << "  " << t << " = " << (to->isRawPtr() ? "inttoptr " + from->llvmName + " " : std::string("ptrtoint ptr ")) << v << " to "
              << to->llvmName << "\n";
        return t;
    }
    if (to->isBool()) { // non-zero is true
        std::string t = tmp();
        body_ << "  " << t << " = icmp ne " << from->llvmName << " " << v << ", 0\n";
        return t;
    }
    if (from->isBool()) { // true is 1
        std::string t = tmp();
        body_ << "  " << t << " = zext i1 " << v << " to " << to->llvmName << "\n";
        return t;
    }
    const char* op = nullptr;
    if (from->isInteger() && to->isInteger() && from->bits == to->bits) return v; // i32 <-> u32: same bits
    if (from->isInteger() && to->isInteger()) op = from->bits < to->bits ? (from->isSigned ? "sext" : "zext") : "trunc";
    else if (from->isInteger() && to->isFloat()) op = from->isSigned ? "sitofp" : "uitofp";
    else if (from->isFloat() && to->isInteger()) op = to->isSigned ? "fptosi" : "fptoui";
    else if (from->isFloat() && to->isFloat()) op = from->bits < to->bits ? "fpext" : "fptrunc";
    if (!op) return v;
    std::string t = tmp();
    body_ << "  " << t << " = " << op << " " << from->llvmName << " " << v << " to " << to->llvmName << "\n";
    return t;
}

std::string IrGen::emitCall(const FuncDecl& fn, const std::string* thisPtr, const std::vector<ExprPtr>& args,
                             const std::string* dst, const std::string* callee) {
    std::vector<std::string> vals, temps, ops;
    // Direct calls only, before LLVM can inline or eliminate them. An interface or
    // function value contributes its concrete destination at run time.
    if (graph_ && profileId_ >= 0 && !callee && !fn.isRuntime)
        graph_->calls.emplace(profileId_, fn.irName);
    const bool reads = fn.isRuntime && fn.name.rfind(".str_", 0) == 0;
    for (size_t i = 0; i < args.size(); ++i)
        vals.push_back(reads && args[i]->kind == ExprKind::StringLit ? literalString(static_cast<const StringLitExpr&>(*args[i]))
                                                                     : callArg(fn.params[i], *args[i], temps));
    if (thisPtr) ops.push_back("ptr noundef " + *thisPtr);
    for (size_t i = 0; i < args.size(); ++i) ops.push_back(paramIrType(fn.params[i].type) + " " + vals[i]);
    return emitCallTo(fn.ret, callee ? *callee : fn.irName, ops, temps, dst);
}

// s.m(args): s's object is 'this', and the method is slot 2 + m's index in s's vtable (see emitVTables). The struct's
// own method is called, so the heat map and profiler count it there.
std::string IrGen::emitIfaceCall(const MethodCallExpr& c, const std::string* dst) {
    const StructDecl* in = c.object->type->structDecl;
    size_t index = 0;
    while (index < in->methods.size() && in->methods[index].get() != c.fn) ++index;
    std::string v = emitExpr(*c.object), self = tmp();
    body_ << "  " << self << " = extractvalue %vizc.ptr " << v << ", 0\n";
    if (debug_) refCheck(self, *c.object, "interface value");
    std::string vt = tmp(), slot = tmp(), fp = tmp();
    body_ << "  " << vt << " = extractvalue %vizc.ptr " << v << ", 1\n";
    body_ << "  " << slot << " = getelementptr inbounds ptr, ptr " << vt << ", i64 " << index + 2 << "\n";
    body_ << "  " << fp << " = load ptr, ptr " << slot << ", align 8\n";
    return emitCall(*c.fn, &self, c.args, dst, &fp);
}

// The reflect_type an interface value's vtable starts with, or null for an empty value (whose vtable is null, so
// an empty vtable stands in for it).
std::string IrGen::ifaceType(const std::string& value) {
    usesIfaces_ = true;
    std::string vt = tmp(), none = tmp(), table = tmp(), rt = tmp();
    body_ << "  " << vt << " = extractvalue %vizc.ptr " << value << ", 1\n";
    body_ << "  " << none << " = icmp eq ptr " << vt << ", null\n";
    body_ << "  " << table << " = select i1 " << none << ", ptr @vizc.vt.empty, ptr " << vt << "\n";
    body_ << "  " << rt << " = load ptr, ptr " << table << ", align 8\n";
    return rt;
}

std::string IrGen::vtableName(const StructDecl& s, const StructDecl& iface) const {
    return "@\"vizc.vt." + s.name + "." + iface.name + "\"";
}

// One constant vtable per (struct, interface) pair the file converts with: the struct's reflect_type, the function
// that frees what one owns (for delete; null for plain data), then the struct's method for each of the interface's
// methods, in the interface's order. Each file has its own copies; the methods are shared.
void IrGen::emitVTables(const Module& m) {
    if (m.vtables.empty() && !usesIfaces_) return;
    out_ << "@vizc.vt.empty = private unnamed_addr constant [2 x ptr] zeroinitializer, align 8\n";
    for (auto& [sd, in] : m.vtables) {
        out_ << vtableName(*sd, *in) << " = private unnamed_addr constant [" << in->methods.size() + 2 << " x ptr] [ptr "
             << reflectName(&sd->type) << ", ptr " << dropFn(&sd->type);
        for (auto& want : in->methods) {
            const FuncDecl* have = sd->findMethod(want->name);
            out_ << ", ptr " << (have ? have->irName : std::string("null"));
        }
        out_ << "], align 8\n";
    }
    out_ << "\n";
}

// Emits a call whose operands are ready, then frees the string temporaries made for it. Returns the result, or
// for a struct the address holding it: dst, or a fresh slot. A struct comes back in a register (stored there)
// or is built there by the callee (sret, a hidden first argument).
std::string IrGen::emitCallTo(const TypeRef& ret, const std::string& callee, std::vector<std::string> ops,
                              const std::vector<std::string>& temps, const std::string* dst) {
    bool isStruct = isMemoryValue(ret);
    std::string slot = isStruct ? (dst ? *dst : tempSlot(ret.type)) : std::string();
    if (isSret(ret))
        ops.insert(ops.begin(), "ptr dead_on_unwind writable sret(" + ret.type->llvmName + ") align " +
                                    std::to_string(typeAlign(ret.type)) + " " + slot);
    std::string rt = retIrType(ret);
    std::string call = "call " + rt + " " + callee + "(";
    for (size_t i = 0; i < ops.size(); ++i) call += (i ? ", " : "") + ops[i];
    call += ")";
    std::string t;
    if (rt == "void") {
        body_ << "  " << call << "\n";
    } else {
        t = tmp();
        body_ << "  " << t << " = " << call << "\n";
    }
    if (isStruct && !isSret(ret)) body_ << "  store " << rt << " " << t << ", ptr " << slot << alignSuffix(ret.type) << "\n";
    for (auto& tmpStr : temps)
        if (ret.isRef) // the reference could be to a temporary argument, so that lasts as long as it's used
            exprTemps_.push_back({tmpStr, fnTemps_.count(tmpStr) ? fnTemps_[tmpStr] : Type::string()});
        else body_ << "  call void " << (fnTemps_.count(tmpStr) ? "@vizc_fn_release" : "@vizc_str_release") << "(ptr " << tmpStr
              << ")\n";
    return isStruct ? slot : t;
}

// A call whose result is built in memory (isValueCall), built at dst or a fresh slot; returns its address.
std::string IrGen::emitValueCall(const Expr& e, const std::string* dst) {
    if (e.kind == ExprKind::Call) {
        auto& c = static_cast<const CallExpr&>(e);
        return emitCall(*c.fn, nullptr, c.args, dst);
    }
    auto& c = static_cast<const MethodCallExpr&>(e);
    if (c.object->type->isFunction()) return emitFnCall(c, dst);
    if (c.object->type->isInterface()) return emitIfaceCall(c, dst);
    std::string self = emitAddr(*c.object);
    return emitCall(*c.fn, &self, c.args, dst);
}

// A string that uses a literal's own bytes, for the runtime's functions that only read it (s == "x"), so nothing is
// allocated. A capacity of 0 says that the bytes aren't on the heap.
std::string IrGen::literalString(const StringLitExpr& s) {
    std::string slot = tempSlot(Type::string()), data = tmp();
    body_ << "  store i64 " << (gAmiga ? (uint64_t)s.value.size() << 32 : s.value.size()) << ", ptr " << slot << ", align 8\n"; // the size, then the capacity
    body_ << "  " << data << " = getelementptr inbounds i8, ptr " << slot << ", i64 8\n";
    body_ << "  store ptr " << (s.value.empty() ? "null" : s.irName) << ", ptr " << data << ", align 8\n";
    return slot;
}

// An argument's operand. A string temporary passed to a string& parameter is built in a temporary
// slot that the caller releases after the call.
std::string IrGen::callArg(const Param& p, const Expr& arg, std::vector<std::string>& temps) {
    if (isMemoryValue(p.type)) {
        // A struct by value. In a register: its bytes, loaded as an integer (it's plain data, as anything
        // that owns memory is at least 16 bytes). Otherwise: a fresh copy for the callee, which frees it.
        const Type* t = p.type.type;
        std::string reg = structRegister(t);
        std::string src;
        if (!reg.empty() && arg.addressable()) src = emitAddr(arg);
        else {
            src = "%.arg" + std::to_string(++tmpCounter_);
            allocas_ << "  " << src << " = alloca " << t->llvmName << alignSuffix(t) << "\n";
            emitValueInto(arg, src); // { ... } lists, and copies (cloning whatever the struct owns)
        }
        if (reg.empty()) return src;
        std::string v = tmp();
        body_ << "  " << v << " = load " << reg << ", ptr " << src << alignSuffix(t) << "\n";
        return v;
    }
    if (!p.type.isRef) return emitExpr(arg);
    if (arg.addressable()) return addrNoRefCheck(arg); // passing a reference on (even an empty one) isn't a use
    if (arg.kind == ExprKind::Lambda) { // a lambda argument: a function value made for the call
        std::string f = tempSlot(arg.type);
        emitValueInto(arg, f);
        fnTemps_[f] = arg.type;
        temps.push_back(f);
        return f;
    }
    if (!arg.type->isString()) return emitAddr(arg); // a result passed straight on: (a + b) * c, total(scores())
    std::string t = tempString();
    emitStringInto(arg, t);
    temps.push_back(t);
    return t;
}

std::string IrGen::emitExpr(const Expr& e) {
    if ((e.kind == ExprKind::New && static_cast<const NewExpr&>(e).typeExpr) ||
        (e.kind == ExprKind::MethodCall &&
         static_cast<const MethodCallExpr&>(e).pointerMethod != MethodCallExpr::PointerMethod::None)) {
        std::string slot = emitAddr(e), v = tmp(); // a pointer, made in a slot
        body_ << "  " << v << " = load %vizc.ptr, ptr " << slot << ", align 8\n";
        return v;
    }
    if (isRefCall(e)) { // the value of the object a returned reference refers to
        std::string p = emitAddr(e), v = tmp();
        body_ << "  " << v << " = load " << e.type->llvmName << ", ptr " << p << alignSuffix(e.type) << "\n";
        return v;
    }
    if (isValueCall(e)) { // a result in a slot, then loaded
        std::string slot = emitValueCall(e, nullptr), v = tmp();
        body_ << "  " << v << " = load " << e.type->llvmName << ", ptr " << slot << alignSuffix(e.type) << "\n";
        return v;
    }
    switch (e.kind) {
    case ExprKind::IntLit: return std::to_string(static_cast<const IntLitExpr&>(e).value);
    case ExprKind::FloatLit: return llvmDouble(static_cast<const FloatLitExpr&>(e).value);
    case ExprKind::StringLit: break; // strings are built in place by emitStringInto
    case ExprKind::InitList: break;  // arrays are built in place by emitArrayInto / emitDynArrayInto
    case ExprKind::BoolLit: return static_cast<const BoolLitExpr&>(e).value ? "true" : "false";
    case ExprKind::NullPtr: // an empty pointer or interface value, or null
        return e.type->isPointer() || e.type->isInterface() ? defaultValue(e.type) : "null";
    case ExprKind::Iface: {
        auto& c = static_cast<const IfaceExpr&>(e);
        std::string obj, second;
        if (c.toPointer) { // pointer p := s; { s's object, its struct's reflect_type }
            std::string v = emitExpr(*c.operand);
            obj = tmp();
            body_ << "  " << obj << " = extractvalue %vizc.ptr " << v << ", 0\n";
            second = ifaceType(v);
        } else { // Shape s := object; { its address, the vtable }, or empty for an empty reference
            obj = addrNoRefCheck(*c.operand);
            std::string none = tmp();
            second = tmp();
            usesIfaces_ = true;
            body_ << "  " << none << " = icmp eq ptr " << obj << ", null\n";
            body_ << "  " << second << " = select i1 " << none << ", ptr null, ptr "
                  << vtableName(*c.impl, *c.type->structDecl) << "\n";
        }
        std::string v1 = tmp(), v2 = tmp();
        body_ << "  " << v1 << " = insertvalue %vizc.ptr undef, ptr " << obj << ", 0\n";
        body_ << "  " << v2 << " = insertvalue %vizc.ptr " << v1 << ", ptr " << second << ", 1\n";
        return v2;
    }

    case ExprKind::VarRef:
    case ExprKind::This:
    case ExprKind::Index:
    case ExprKind::Reflect:
    case ExprKind::PtrDeref:
    case ExprKind::Member: {
        if (e.kind == ExprKind::Member && static_cast<const MemberExpr&>(e).arrayProp >= 0) {
            auto& m = static_cast<const MemberExpr&>(e);
            const Type* at = m.object->type;
            if (at->isArray()) return std::to_string(at->count); // a static array's size is a constant
            std::string base = emitAddr(*m.object);
            std::string p = tmp(), v = tmp();
            body_ << "  " << p << " = getelementptr inbounds %vizc.arr, ptr " << base << ", i32 0, i32 " << m.arrayProp << "\n";
            body_ << "  " << v << " = load i32, ptr " << p << ", align 4\n";
            if (m.arrayProp == 1 && !at->isHashTable()) { // a global's starting buffer holds its size, and says 0
                std::string sp = tmp(), size = tmp(), big = tmp(), cap = tmp();
                body_ << "  " << sp << " = getelementptr inbounds %vizc.arr, ptr " << base << ", i32 0, i32 0\n"
                      << "  " << size << " = load i32, ptr " << sp << ", align 4\n"
                      << "  " << big << " = icmp sgt i32 " << size << ", " << v << "\n"
                      << "  " << cap << " = select i1 " << big << ", i32 " << size << ", i32 " << v << "\n";
                return cap;
            }
            return v;
        }
        std::string addr = emitAddr(e);
        std::string t = tmp();
        body_ << "  " << t << " = load " << (isVolatile(e) ? "volatile " : "") << e.type->llvmName << ", ptr " << addr
              << alignSuffix(e.type) << "\n";
        return t;
    }

    case ExprKind::Unary: {
        auto& u = static_cast<const UnaryExpr&>(e);
        std::string v = emitExpr(*u.operand);
        std::string t = tmp();
        if (u.op == Tok::Bang) body_ << "  " << t << " = xor i1 " << v << ", true\n";
        else if (u.op == Tok::Tilde) body_ << "  " << t << " = xor " << e.type->llvmName << " " << v << ", -1\n";
        else if (e.type->isFloat()) body_ << "  " << t << " = fneg " << e.type->llvmName << " " << v << "\n";
        else body_ << "  " << t << " = sub " << e.type->llvmName << " 0, " << v << "\n";
        return t;
    }

    case ExprKind::Binary: {
        auto& b = static_cast<const BinaryExpr&>(e);
        if (b.op == Tok::AndAnd || b.op == Tok::OrOr) return emitLogical(b);
        std::string l = emitExpr(*b.lhs);
        std::string r = emitExpr(*b.rhs);
        const Type* opTy = b.lhs->type;
        const char* cmp = nullptr;
        if (opTy->isFloat()) { // ordered comparisons, except != which is true for nan
            switch (b.op) {
            case Tok::EqEq: cmp = "fcmp oeq"; break;
            case Tok::NotEq: cmp = "fcmp une"; break;
            case Tok::Less: cmp = "fcmp olt"; break;
            case Tok::Greater: cmp = "fcmp ogt"; break;
            case Tok::LessEq: cmp = "fcmp ole"; break;
            case Tok::GreaterEq: cmp = "fcmp oge"; break;
            default: break;
            }
        } else {
            bool s = opTy->isSigned;
            switch (b.op) {
            case Tok::EqEq: cmp = "icmp eq"; break;
            case Tok::NotEq: cmp = "icmp ne"; break;
            case Tok::Less: cmp = s ? "icmp slt" : "icmp ult"; break;
            case Tok::Greater: cmp = s ? "icmp sgt" : "icmp ugt"; break;
            case Tok::LessEq: cmp = s ? "icmp sle" : "icmp ule"; break;
            case Tok::GreaterEq: cmp = s ? "icmp sge" : "icmp uge"; break;
            default: break;
            }
        }
        if (cmp) {
            std::string t = tmp();
            body_ << "  " << t << " = " << cmp << " " << opTy->llvmName << " " << l << ", " << r << "\n";
            return t;
        }
        const Type* ty = b.type;
        if (b.op == Tok::Shl || b.op == Tok::Shr) {
            // LLVM's shifts are poison at the width or more, so those give 0 (or the sign for a signed >>).
            std::string amt = r, big = tmp(), safe = tmp(), t = tmp(), res = tmp();
            if (ty->bits > 8) {
                amt = tmp();
                body_ << "  " << amt << " = zext i8 " << r << " to " << ty->llvmName << "\n";
            }
            bool sign = b.op == Tok::Shr && ty->isSigned;
            body_ << "  " << big << " = icmp uge " << ty->llvmName << " " << amt << ", " << ty->bits << "\n";
            body_ << "  " << safe << " = select i1 " << big << ", " << ty->llvmName << " " << (sign ? ty->bits - 1 : 0)
                  << ", " << ty->llvmName << " " << amt << "\n";
            body_ << "  " << t << " = " << (b.op == Tok::Shl ? "shl" : sign ? "ashr" : "lshr") << " " << ty->llvmName
                  << " " << l << ", " << safe << "\n";
            if (sign) return t;
            body_ << "  " << res << " = select i1 " << big << ", " << ty->llvmName << " 0, " << ty->llvmName << " " << t
                  << "\n";
            return res;
        }
        bool f = ty->isFloat();
        const char* op = "add";
        switch (b.op) {
        case Tok::Plus: op = f ? "fadd" : "add"; break;
        case Tok::Minus: op = f ? "fsub" : "sub"; break;
        case Tok::Star: op = f ? "fmul" : "mul"; break;
        case Tok::Slash: op = f ? "fdiv" : (ty->isSigned ? "sdiv" : "udiv"); break;
        case Tok::Percent: op = f ? "frem" : (ty->isSigned ? "srem" : "urem"); break;
        case Tok::Pipe: op = "or"; break;
        case Tok::Amp: op = "and"; break;
        case Tok::Caret: op = "xor"; break;
        default: break;
        }
        std::string t = tmp();
        body_ << "  " << t << " = " << op << " " << ty->llvmName << " " << l << ", " << r << "\n";
        return t;
    }

    case ExprKind::Cast: {
        auto& c = static_cast<const CastExpr&>(e);
        // A literal operand can be converted at compile time.
        if (c.operand->kind == ExprKind::IntLit && c.type->isFloat()) {
            auto& lit = static_cast<const IntLitExpr&>(*c.operand);
            double d = lit.type->kind == TypeKind::U64 ? static_cast<double>(static_cast<uint64_t>(lit.value))
                                                       : static_cast<double>(lit.value);
            if (c.type->kind == TypeKind::F32) d = static_cast<double>(static_cast<float>(d));
            return llvmDouble(d);
        }
        std::string v = emitExpr(*c.operand);
        return emitCast(v, c.operand->type, c.type);
    }

    case ExprKind::Call: {
        auto& c = static_cast<const CallExpr&>(e);
        if (c.builtin != CallExpr::Builtin::None) return emitDebugBuiltin(c);
        return emitCall(*c.fn, nullptr, c.args);
    }
    case ExprKind::MethodCall: {
        auto& c = static_cast<const MethodCallExpr&>(e);
        if (c.syncMethod != MethodCallExpr::SyncMethod::None) return emitSyncMethod(c);
        if (c.object->type->isFunction()) return emitFnCall(c);
        if (c.arrayMethod != MethodCallExpr::ArrayMethod::None) {
            emitArrayMethod(c);
            return "";
        }
        if (c.hashMethod == MethodCallExpr::HashMethod::Find) { // the item's value
            std::string addr = emitAddr(e);
            std::string t = tmp();
            body_ << "  " << t << " = load " << e.type->llvmName << ", ptr " << addr << alignSuffix(e.type) << "\n";
            return t;
        }
        if (c.hashMethod != MethodCallExpr::HashMethod::None) return emitHashMethod(c);
        if (c.stringMethod != MethodCallExpr::StringMethod::None) return emitStringMethod(c);
        if (c.object->type->isInterface()) return emitIfaceCall(c);
        std::string self = emitAddr(*c.object);
        return emitCall(*c.fn, &self, c.args);
    }
    case ExprKind::Lambda: break; // only stored into variables, by emitLambdaInto
    case ExprKind::CompoundTarget: { // x's value in x op= v, from the address the assignment worked out
        std::string t = tmp();
        body_ << "  " << t << " = load " << (compoundVolatile_ ? "volatile " : "") << e.type->llvmName << ", ptr " << compoundAddr_ << alignSuffix(e.type) << "\n";
        return t;
    }
    case ExprKind::EnumValue: return std::to_string(static_cast<const EnumValueExpr&>(e).value);
    case ExprKind::Format: { // print(fmt, args...): build the text, then print and free it
        auto& f = static_cast<const FormatExpr&>(e);
        std::string t = tempString();
        emitFormatInto(f, t);
        if (f.file) { // fprint(f, fmt, args...): write it to the file and free it
            std::string fp = emitAddr(*f.file), r = tmp();
            body_ << "  " << r << " = call i32 @vizc_fmt_fprint(ptr " << fp << ", ptr " << t << ")\n";
            return r;
        }
        body_ << "  call void @vizc_fmt_print(ptr " << t << ")\n";
        return "";
    }
    case ExprKind::Valid: {
        const Expr& ref = *static_cast<const ValidExpr&>(e).ref;
        if (ref.type->isHandle() || ref.type->isRawPtr()) { // f.is_open(), p.valid: is the handle or pointer non-null?
            std::string v = emitExpr(ref), t = tmp();
            body_ << "  " << t << " = icmp ne ptr " << v << ", null\n";
            return t;
        }
        if (ref.type->isPointer() || ref.type->isInterface()) { // p.valid, s.valid: is its object's address non-zero?
            std::string v = emitExpr(ref), obj = tmp(), t = tmp();
            body_ << "  " << obj << " = extractvalue %vizc.ptr " << v << ", 0\n";
            body_ << "  " << t << " = icmp ne ptr " << obj << ", null\n";
            return t;
        }
        std::string p = addrNoRefCheck(ref); // the address the reference holds
        std::string t = tmp();
        body_ << "  " << t << " = icmp ne ptr " << p << ", null\n";
        return t;
    }
    }
    return "undef";
}

// ------------------------------------------------------------- function values

std::string IrGen::bytePtr(const std::string& base, int offset) {
    std::string t = tmp();
    body_ << "  " << t << " = getelementptr inbounds i8, ptr " << base << ", i64 " << offset << "\n";
    return t;
}

// Releases the function values of the open blocks, innermost first, down to block `downTo`.
void IrGen::releaseScopes(size_t downTo) {
    for (size_t i = owned_.size(); i-- > downTo;)
        for (auto it = owned_[i].rbegin(); it != owned_[i].rend(); ++it)
            emitDrop(it->first, it->second);
}

// Builds a function value at `dst` (which holds nothing that needs releasing).
// manage(captures, from): makes captures (a new block) a copy of from's, cloning what they own; with a null
// from, frees what they own. The runtime calls it to copy and release function values.
void IrGen::emitCaptureManager(const LambdaExpr& l) {
    allocas_.str("");
    body_.str("");
    tmpCounter_ = 0;
    auto each = [&](bool clone) {
        for (auto& c : l.captures) {
            if (!c.value || !needsDrop(c.sym.type)) continue;
            auto field = [&](const char* base) {
                std::string p = tmp();
                body_ << "  " << p << " = getelementptr inbounds " << l.envType << ", ptr " << base << ", i32 0, i32 "
                      << c.sym.captureIndex << "\n";
                return p;
            };
            std::string d = field("%d");
            if (clone) emitClone(d, field("%s"), c.sym.type);
            else emitDrop(d, c.sym.type);
        }
        body_ << "  ret void\n";
    };
    body_ << "  %drop = icmp eq ptr %s, null\n  br i1 %drop, label %free, label %copy\nfree:\n";
    each(false);
    body_ << "copy:\n  call void @llvm.memcpy.p0.p0.i64(ptr %d, ptr %s, i64 " << l.dataSize << ", i1 false)\n";
    each(true);
    out_ << "define internal void " << l.fn->irName << ".manage(ptr %d, ptr %s) {\nentry:\n"
         << allocas_.str() << body_.str() << "}\n\n";
}

void IrGen::emitLambdaInto(const LambdaExpr& l, const std::string& dst) {
    std::string env = dst;
    if (!l.onHeap) {
        // Up to 15 bytes of captures live in the value itself; byte 15 = 0xff says so.
        body_ << "  store %vizc.fn " << kEmptyFn << ", ptr " << dst << ", align 8\n";
    } else {
        env = tmp();
        body_ << "  " << env << " = call ptr @vizc_fn_alloc(i64 " << l.dataSize << ")\n";
        body_ << "  store ptr " << env << ", ptr " << dst << ", align 8\n";
        std::string sizePtr = bytePtr(dst, 8);
        body_ << "  store i64 " << (gAmiga ? l.dataSize << 8 : l.dataSize) << ", ptr " << sizePtr << ", align 8\n";
    }
    for (auto& c : l.captures) {
        if (!c.value) continue;
        std::string p = tmp();
        body_ << "  " << p << " = getelementptr inbounds " << l.envType << ", ptr " << env << ", i32 0, i32 "
              << c.sym.captureIndex << "\n";
        emitValueInto(*c.value, p);
    }
    std::string managePtr = bytePtr(dst, 16);
    body_ << "  store ptr " << (ownsCaptures(l) ? l.fn->irName + ".manage" : "null") << ", ptr " << managePtr << ", align 8\n";
    std::string actionPtr = bytePtr(dst, gAmiga ? 20 : 24);
    body_ << "  store ptr " << l.fn->irName << ", ptr " << actionPtr << ", align 8\n";
}

// cb(args): the captures are at the value itself (byte 15 = 0xff) or in the heap block it points to;
// the action at bytes 24..31 is called with them as its first argument.
std::string IrGen::emitFnCall(const MethodCallExpr& c, const std::string* dst) {
    const FuncDecl& sig = *c.fn;
    std::vector<std::string> vals, temps; // arguments first, so they see (and can't invalidate) the value we call
    for (size_t i = 0; i < c.args.size(); ++i) vals.push_back(callArg(sig.params[i], *c.args[i], temps));
    std::string fnv = emitAddr(*c.object);
    std::string markerPtr = bytePtr(fnv, 15);
    std::string marker = tmp(), isInline = tmp(), heap = tmp(), env = tmp();
    body_ << "  " << marker << " = load i8, ptr " << markerPtr << ", align 1\n";
    body_ << "  " << isInline << " = icmp eq i8 " << marker << ", -1\n";
    body_ << "  " << heap << " = load ptr, ptr " << fnv << ", align 8\n";
    body_ << "  " << env << " = select i1 " << isInline << ", ptr " << fnv << ", ptr " << heap << "\n";
    std::string actionPtr = bytePtr(fnv, gAmiga ? 20 : 24);
    std::string action = tmp();
    body_ << "  " << action << " = load ptr, ptr " << actionPtr << ", align 8\n";
    std::vector<std::string> ops = {"ptr noundef " + env};
    for (size_t i = 0; i < c.args.size(); ++i) ops.push_back(paramIrType(sig.params[i].type) + " " + vals[i]);
    return emitCallTo(sig.ret, action, ops, temps, dst);
}

// a && b, a || b: the right side is only evaluated when it decides the result.
std::string IrGen::emitLogical(const BinaryExpr& b) {
    bool isAnd = b.op == Tok::AndAnd;
    std::string l = emitExpr(*b.lhs);
    std::string lBlock = curBlock_;
    std::string rhs = newLabel(isAnd ? "and.rhs" : "or.rhs");
    std::string end = newLabel(isAnd ? "and.end" : "or.end");
    if (isAnd) body_ << "  br i1 " << l << ", label %" << rhs << ", label %" << end << "\n";
    else body_ << "  br i1 " << l << ", label %" << end << ", label %" << rhs << "\n";
    startBlock(rhs);
    size_t mark = exprTemps_.size();
    std::string r = emitExpr(*b.rhs);
    freeExprTemps(mark); // only made when the right side is evaluated
    std::string rBlock = curBlock_;
    body_ << "  br label %" << end << "\n";
    startBlock(end);
    std::string t = tmp();
    body_ << "  " << t << " = phi i1 [ " << (isAnd ? "false" : "true") << ", %" << lBlock << " ], [ " << r << ", %"
          << rBlock << " ]\n";
    return t;
}

// ----------------------------------------------------------------------- arrays

std::string IrGen::tempSlot(const Type* t) {
    std::string s = "%.a" + std::to_string(++tmpCounter_);
    allocas_ << "  " << s << " = alloca " << t->llvmName << ", align " << typeAlign(t) << "\n";
    return s;
}

// a.set_size(n), a.set_capacity(n), a.insert(i, v), a.append(v), a.remove(i), a.remove_unordered(i), a.clear(), a.free()
void IrGen::emitArrayMethod(const MethodCallExpr& c) {
    using AM = MethodCallExpr::ArrayMethod;
    const Type* et = c.object->type->elem;
    std::string es = std::to_string(typeSize(et));
    switch (c.arrayMethod) {
    case AM::SetSize:
    case AM::SetCapacity: {
        std::string n = emitExpr(*c.args[0]);
        std::string arr = emitAddr(*c.object);
        body_ << "  call void @vizc_arr_" << (c.arrayMethod == AM::SetSize ? "setsize" : "setcapacity") << "(ptr " << arr
              << ", i32 " << n << ", i64 " << es << ", ptr " << dropFn(et) << ")\n";
        return;
    }
    case AM::Insert:
    case AM::Append: {
        // The value is computed first, so it may read the array (a.append(a[0])) before the buffer moves.
        std::string index = c.arrayMethod == AM::Insert ? emitExpr(*c.args[0]) : "";
        const Expr& item = *c.args.back();
        bool built = isAggregate(et) || needsDrop(et) || item.kind == ExprKind::InitList; // built aside, then moved into its slot
        std::string v;
        if (built) {
            v = tempSlot(et);
            emitValueInto(item, v);
        } else
            v = emitExpr(item);
        std::string arr = emitAddr(*c.object);
        if (c.arrayMethod == AM::Append) {
            index = tmp();
            body_ << "  " << index << " = load i32, ptr " << arr << ", align 8\n"; // append = insert at .size
        }
        std::string slot = tmp();
        body_ << "  " << slot << " = call ptr @vizc_arr_insert_slot(ptr " << arr << ", i32 " << index << ", i64 " << es
              << ")\n";
        if (built) emitMove(slot, v, et);
        else body_ << "  store " << et->llvmName << " " << v << ", ptr " << slot << alignSuffix(et) << "\n";
        return;
    }
    case AM::Remove:
    case AM::RemoveUnordered: {
        std::string index = emitExpr(*c.args[0]);
        std::string arr = emitAddr(*c.object);
        body_ << "  call void @vizc_arr_remove(ptr " << arr << ", i32 " << index << ", i64 " << es << ", ptr " << dropFn(et)
              << ", i32 " << (c.arrayMethod == AM::RemoveUnordered ? 1 : 0) << ")\n";
        return;
    }
    case AM::Clear:
    case AM::Free: {
        std::string arr = emitAddr(*c.object);
        body_ << "  call void @vizc_arr_" << (c.arrayMethod == AM::Clear ? "clear" : "release") << "(ptr " << arr
              << ", i64 " << es << ", ptr " << dropFn(et) << ")\n";
        return;
    }
    case AM::Sort: {
        // vizc_sort(data, count, elemSize, &less, thunk): the runtime compares through the thunk, which calls less.
        const Expr& cmp = *c.args[0];
        bool temp = cmp.kind == ExprKind::Lambda; // a lambda passed straight in: a function value made for the call
        std::string fn;
        if (temp) {
            fn = tempSlot(cmp.type);
            emitValueInto(cmp, fn);
        } else
            fn = emitAddr(cmp);
        std::string data, count;
        if (c.object->type->isArray()) {
            data = emitAddr(*c.object);
            count = std::to_string(c.object->type->count);
        } else {
            std::string arr = emitAddr(*c.object), size = tmp(), dataPtr = bytePtr(arr, 8);
            body_ << "  " << size << " = load i32, ptr " << arr << ", align 8\n";
            count = tmp();
            body_ << "  " << count << " = sext i32 " << size << " to i64\n";
            data = tmp();
            body_ << "  " << data << " = load ptr, ptr " << dataPtr << ", align 8" << headerTag() << "\n";
        }
        body_ << "  call void @vizc_sort(ptr " << data << ", i64 " << count << ", i64 " << es << ", ptr " << fn << ", ptr "
              << sortThunk(cmp.type) << ")\n";
        if (temp) body_ << "  call void @vizc_fn_release(ptr " << fn << ")\n";
        return;
    }
    case AM::None: return;
    }
}

// The runtime's sort calls thunk(&less, &x, &y), which returns 1 if less(x, y): it finds the function value's
// captures and action, and passes x and y as less takes them (by reference, or loaded as values).
std::string IrGen::sortThunk(const Type* fnType) {
    auto it = sortThunkNames_.find(fnType);
    if (it != sortThunkNames_.end()) return it->second;
    std::string name = "@vizc.less." + std::to_string(sortThunkNames_.size());
    sortThunkNames_[fnType] = name;
    sortThunks_.push_back({fnType, name});
    return name;
}

void IrGen::emitSortThunks() {
    for (auto& [ft, name] : sortThunks_) {
        const FuncDecl& sig = ft->funcDecl->sig;
        std::ostringstream b;
        b << "define internal i32 " << name << "(ptr %f, ptr %a, ptr %b) {\nentry:\n";
        b << "  %marker.p = getelementptr inbounds i8, ptr %f, i64 15\n"
             "  %marker = load i8, ptr %marker.p, align 1\n"
             "  %inline = icmp eq i8 %marker, -1\n"
             "  %heap = load ptr, ptr %f, align 8\n"
             "  %env = select i1 %inline, ptr %f, ptr %heap\n"
             "  %action.p = getelementptr inbounds i8, ptr %f, i64 " << (gAmiga ? 20 : 24) << "\n"
             "  %action = load ptr, ptr %action.p, align 8\n";
        std::string ops = "ptr noundef %env";
        const char* src[2] = {"%a", "%b"};
        for (size_t i = 0; i < 2; ++i) {
            const TypeRef& p = sig.params[i].type;
            const Type* t = p.type;
            std::string v = std::string("%v") + char('a' + i);
            if (p.isRef) {
                v = src[i];
            } else if (isMemoryValue(p) && structRegister(t).empty()) { // passed as a pointer to a copy of plain data
                b << "  " << v << " = alloca " << t->llvmName << alignSuffix(t) << "\n";
                b << "  call void @llvm.memcpy.p0.p0.i64(ptr " << v << ", ptr " << src[i] << ", i64 " << typeSize(t)
                  << ", i1 false)\n";
            } else {
                std::string lt = isMemoryValue(p) ? structRegister(t) : t->llvmName;
                b << "  " << v << " = load " << lt << ", ptr " << src[i] << alignSuffix(t) << "\n";
            }
            ops += ", " + paramIrType(p) + " " + v;
        }
        b << "  %r = call " << retIrType(sig.ret) << " %action(" << ops << ")\n"
          << "  %z = zext i1 %r to i32\n  ret i32 %z\n}\n\n";
        out_ << b.str();
    }
}

// Fails (reporting the index and size, then exiting) unless 0 <= idx < count, comparing as unsigned i64.
void IrGen::boundsCheck(const std::string& idx, const std::string& count) {
    std::string ok = tmp();
    std::string good = newLabel("idx.ok"), bad = newLabel("idx.fail");
    body_ << "  " << ok << " = icmp ult i64 " << idx << ", " << count << "\n";
    body_ << "  br i1 " << ok << ", label %" << good << ", label %" << bad << "\n";
    body_ << bad << ":\n";
    body_ << "  call void @vizc_bounds_fail(i64 " << idx << ", i64 " << count << ")\n";
    body_ << "  unreachable\n";
    startBlock(good);
}

// Stores each value of a { ... } list into the static array at dst.
void IrGen::emitArrayInto(const InitListExpr& l, const std::string& dst) {
    const Type* at = l.type;
    for (size_t i = 0; i < l.items.size(); ++i) {
        std::string p = tmp();
        body_ << "  " << p << " = getelementptr inbounds " << at->llvmName << ", ptr " << dst << ", i64 0, i64 " << i << "\n";
        emitValueInto(*l.items[i], p);
    }
}

// Allocates a buffer for exactly the list's values (size = capacity = count) and stores them.
void IrGen::emitDynArrayInto(const InitListExpr& l, const std::string& dst) {
    const Type* et = l.type->elem;
    body_ << "  call void @vizc_arr_init(ptr " << dst << ", i32 " << l.items.size() << ", i64 " << typeSize(et) << ")\n";
    if (l.items.empty()) return;
    std::string dataPtr = tmp(), data = tmp();
    body_ << "  " << dataPtr << " = getelementptr inbounds %vizc.arr, ptr " << dst << ", i32 0, i32 2\n";
    body_ << "  " << data << " = load ptr, ptr " << dataPtr << ", align 8" << headerTag() << "\n";
    for (size_t i = 0; i < l.items.size(); ++i) {
        std::string p = tmp();
        body_ << "  " << p << " = getelementptr inbounds " << et->llvmName << ", ptr " << data << ", i64 " << i << "\n";
        emitValueInto(*l.items[i], p);
    }
}

// The starting buffer of a global string or dynamic array: ordinary writable data in the program. Returns the value
// holding it: size count and capacity 0, which tells the runtime that the buffer isn't a heap block (see
// rt_free_buffer). So globals need no code before main, whatever they hold.
std::string IrGen::globalBuffer(size_t count, const std::string& type, const std::string& init, unsigned align) {
    if (count == 0) return "zeroinitializer";
    std::string name = "@vizc.gbuf." + std::to_string(++globalBuffers_), n = std::to_string(count);
    out_ << name << " = private global [" << n << " x " << type << "] " << init << ", align " << align << "\n";
    return "{ i32 " + n + ", i32 0, ptr " + name + " }";
}

// The constant for a global's initialiser, or for a part of its { ... } list.
std::string IrGen::constInit(const Expr& e, const Type* t) {
    if (e.kind == ExprKind::InitList && t->kind == TypeKind::Semaphore) { // a global semaphore = { count, max }
        auto& l = static_cast<const InitListExpr&>(e);
        std::string s = "{ ptr null, ptr null";
        for (size_t i = 0; i < 2; ++i) s += ", i32 " + (i < l.items.size() ? constInit(*l.items[i], Type::i32()) : "0");
        return s + " }";
    }
    if (e.kind == ExprKind::InitList && t->isStruct()) { // fields left out keep their defaults
        auto& l = static_cast<const InitListExpr&>(e);
        auto& fields = t->structDecl->fields;
        if (t->structDecl->isUnion) return "zeroinitializer"; // Sema allows only {} for a global union
        if (fields.empty()) return "{}";
        std::string s = "{ ";
        for (size_t i = 0; i < fields.size(); ++i)
            s += (i ? ", " : "") + (fields[i].type.isRef ? std::string("ptr null") // Sema allows only nullptr here
                                                          : fields[i].type.type->llvmName + " " +
                                                                (i < l.items.size() ? constInit(*l.items[i], fields[i].type.type)
                                                                                    : fieldDefault(fields[i])));
        return s + " }";
    }
    if (e.kind == ExprKind::InitList) {
        auto& l = static_cast<const InitListExpr&>(e);
        std::string s = "[";
        for (size_t i = 0; i < l.items.size(); ++i)
            s += (i ? ", " : "") + t->elem->llvmName + " " + constInit(*l.items[i], t->elem);
        s += "]";
        return t->isDynArray() ? globalBuffer(l.items.size(), t->elem->llvmName, s, std::max(8u, typeAlign(t->elem))) : s;
    }
    if (e.kind == ExprKind::StringLit) {
        auto& bytes = static_cast<const StringLitExpr&>(e).value;
        return globalBuffer(bytes.size(), "i8", "c\"" + irBytes(bytes) + "\"", 1);
    }
    if (e.kind == ExprKind::Lambda) { // it captures nothing (Sema), so only its code is stored
        std::string s = kEmptyFn;
        return s.replace(s.find("@vizc_fn_empty"), 14, static_cast<const LambdaExpr&>(e).fn->irName);
    }
    ConstValue cv;
    if (!evalConstant(e, cv, &diag_)) return "zeroinitializer";
    return constText(cv, t);
}

// ---------------------------------------------------------------------- strings

std::string IrGen::tempString() {
    std::string t = "%.s" + std::to_string(++tmpCounter_);
    allocas_ << "  " << t << " = alloca %vizc.arr, align 8\n";
    return t;
}

// Builds the string value of `e` at `dst`, which holds nothing that needs releasing.
// "a" + s + "b" builds "a" at dst and appends s and "b" to it, with no other temporaries.
void IrGen::emitStringInto(const Expr& e, const std::string& dst) {
    if (isValueCall(e)) { // a function that returns a string builds it there itself
        emitValueCall(e, &dst);
        return;
    }
    if (isRefCall(e)) { // string& f(): copy the string it refers to
        std::string src = emitAddr(e);
        body_ << "  call void @vizc_str_copy(ptr " << dst << ", ptr " << src << ")\n";
        return;
    }
    switch (e.kind) {
    case ExprKind::StringLit: {
        auto& s = static_cast<const StringLitExpr&>(e);
        body_ << "  call void @vizc_str_set(ptr " << dst << ", ptr " << s.irName << ", i64 " << s.value.size() << ")\n";
        return;
    }
    case ExprKind::Binary: {
        auto& b = static_cast<const BinaryExpr&>(e);
        emitStringInto(*b.lhs, dst);
        appendString(dst, *b.rhs);
        return;
    }
    case ExprKind::Format: emitFormatInto(static_cast<const FormatExpr&>(e), dst); return;
    case ExprKind::Call: // stacktrace()
        body_ << "  store %vizc.arr zeroinitializer, ptr " << dst << ", align 8\n";
        body_ << "  call void @vizc_stacktrace(ptr " << dst << ")\n";
        return;
    case ExprKind::MethodCall: {
        auto& c = static_cast<const MethodCallExpr&>(e);
        if (c.stringMethod == MethodCallExpr::StringMethod::Lower) { // a copy, then lowered in place
            emitStringInto(*c.object, dst);
            body_ << "  call void @vizc_str_lower(ptr " << dst << ")\n";
            return;
        }
        std::string src = emitAddr(e); // table.find(hash)
        body_ << "  call void @vizc_str_copy(ptr " << dst << ", ptr " << src << ")\n";
        return;
    }
    default: { // a variable, field or reference: copy it
        std::string src = emitAddr(e);
        body_ << "  call void @vizc_str_copy(ptr " << dst << ", ptr " << src << ")\n";
        return;
    }
    }
}

// The arguments are evaluated once each, left to right, then the pieces are appended to dst (which holds nothing).
void IrGen::emitFormatInto(const FormatExpr& f, const std::string& dst) {
    std::vector<std::string> vals, temps;
    for (size_t i = 0; i < f.args.size(); ++i) {
        const Expr* a = f.args[i].get();
        const Type* t = a->type;
        if (t->isString()) {
            // Its address will do, unless a later argument's call could change it, or move the array it's in.
            bool fixed = true;
            for (size_t k = i + 1; k < f.args.size(); ++k) fixed = fixed && !mayCall(*f.args[k]);
            if (a->addressable() && fixed) vals.push_back(emitAddr(*a));
            else {
                std::string s = tempString();
                emitStringInto(*a, s);
                temps.push_back(s);
                vals.push_back(s);
            }
            continue;
        }
        std::string v = emitExpr(*a);
        if (gC64 && (t->isInteger() || t->isEnum()) && (t->isEnum() ? t->elem : t)->bits < 64) { // 64-bit division is slow
            const Type* base = t->isEnum() ? t->elem : t;
            const Type* as = base->bits > 16 ? (base->isSigned ? Type::i32() : Type::u32())
                                             : (base->isSigned ? Type::i16() : Type::u16());
            vals.push_back(emitCast(v, base, as));
        }
        else if (t->isFloat()) vals.push_back(emitCast(v, t, Type::f64()));
        else if (t->isBool()) {
            std::string w = tmp();
            body_ << "  " << w << " = zext i1 " << v << " to i32\n";
            vals.push_back(w);
        } else if (t->isEnum()) { // its value as an i64, passed with its reflect_type
            const Type* base = t->elem;
            vals.push_back(base->bits < 64 ? emitCast(v, base, base->isSigned ? Type::i64() : Type::u64()) : v);
        }
        else vals.push_back(t->bits < 64 ? emitCast(v, t, t->isSigned ? Type::i64() : Type::u64()) : v);
    }
    body_ << "  store %vizc.arr zeroinitializer, ptr " << dst << ", align 8\n";
    for (auto& p : f.pieces) {
        if (p.text) {
            body_ << "  call void @vizc_str_append(ptr " << dst << ", ptr " << p.text->irName << ", i64 "
                  << p.text->value.size() << ")\n";
            continue;
        }
        std::string spec = "@.fmtspec." + std::to_string(fmtSpecs_.size());
        fmtSpecs_.push_back(p.spec);
        const Type* t = f.args[p.arg]->type;
        const std::string& v = vals[p.arg];
        if (const Type* base = t->isEnum() ? t->elem : t; gC64 && base->isInteger() && base->bits < 64) {
            const FormatSpec& s = p.spec;
            if (s.width || s.sign || s.alt || s.zero || (s.type && s.type != 'd'))
                diag_.error(f.loc, "--target c64 only prints integers with {} so far");
            int bits = base->bits > 16 ? 32 : 16;
            body_ << "  call void @vizc_c64_print" << bits << "(i" << bits << " " << v << ", i32 " << base->isSigned << ")\n";
        }
        else if (t->isString()) body_ << "  call void @vizc_fmt_str(ptr " << dst << ", ptr " << v << ", ptr " << spec << ")\n";
        else if (t->isFloat()) body_ << "  call void @vizc_fmt_float(ptr " << dst << ", double " << v << ", ptr " << spec << ")\n";
        else if (t->isBool()) body_ << "  call void @vizc_fmt_bool(ptr " << dst << ", i32 " << v << ", ptr " << spec << ")\n";
        else if (t->isEnum())
            body_ << "  call void @vizc_fmt_enum(ptr " << dst << ", i64 " << v << ", i32 " << (t->isSigned ? 1 : 0)
                  << ", ptr " << reflectName(t) << ", ptr " << spec << ")\n";
        else
            body_ << "  call void @vizc_fmt_int(ptr " << dst << ", i64 " << v << ", i32 " << (t->isSigned ? 1 : 0)
                  << ", ptr " << spec << ")\n";
    }
    for (auto& s : temps) body_ << "  call void @vizc_str_release(ptr " << s << ")\n";
}

void IrGen::appendString(const std::string& dst, const Expr& e) {
    if (e.kind == ExprKind::StringLit) {
        auto& s = static_cast<const StringLitExpr&>(e);
        body_ << "  call void @vizc_str_append(ptr " << dst << ", ptr " << s.irName << ", i64 " << s.value.size()
              << ")\n";
    } else if (!e.addressable()) { // s + ("b" + t), s + t.lower(): build it aside, append, free
        std::string t = tempString();
        emitStringInto(e, t);
        body_ << "  call void @vizc_str_append_str(ptr " << dst << ", ptr " << t << ")\n";
        body_ << "  call void @vizc_str_release(ptr " << t << ")\n";
    } else {
        std::string src = emitAddr(e);
        body_ << "  call void @vizc_str_append_str(ptr " << dst << ", ptr " << src << ")\n";
    }
}

// --------------------------------------------------------- values that own heap memory


// Builds the value of e at dst, which holds nothing that needs freeing. Values that own heap memory are
// cloned from where they are; { ... } lists, strings and lambdas are built in place.
void IrGen::emitValueInto(const Expr& e, const std::string& dst) {
    const Type* t = e.type;
    if (e.kind == ExprKind::Lambda) {
        emitLambdaInto(static_cast<const LambdaExpr&>(e), dst);
        return;
    }
    if (t->isString()) {
        emitStringInto(e, dst);
        return;
    }
    if (e.kind == ExprKind::InitList) {
        auto& l = static_cast<const InitListExpr&>(e);
        if (t->isArray()) emitArrayInto(l, dst);
        else if (t->isDynArray()) emitDynArrayInto(l, dst);
        else if (t->kind == TypeKind::Semaphore) { // { count, max }
            body_ << "  store %vizc.sem zeroinitializer, ptr " << dst << ", align 8\n";
            for (size_t i = 0; i < l.items.size(); ++i) {
                std::string v = emitExpr(*l.items[i]), p = tmp();
                body_ << "  " << p << " = getelementptr inbounds %vizc.sem, ptr " << dst << ", i32 0, i32 " << i + 2 << "\n";
                body_ << "  store i32 " << v << ", ptr " << p << ", align 4\n";
            }
        }
        else emitStructInto(l, dst);
        return;
    }
    if (isValueCall(e)) { // the call builds its result at dst: nothing to copy
        emitValueCall(e, &dst);
        return;
    }
    if (needsDrop(t)) {
        emitClone(dst, emitAddr(e), t);
        return;
    }
    if (isAggregate(t)) {
        emitCopy(dst, emitAddr(e), t);
        return;
    }
    std::string v = emitExpr(e);
    body_ << "  store " << t->llvmName << " " << v << ", ptr " << dst << alignSuffix(t) << "\n";
}

// pointer := object: its address and the reflect_type of its type. An empty reference gives an empty pointer
// (no type either). pointer := pointer copies it.
void IrGen::emitPointerBind(const Expr& e, const std::string& dst, bool raw) {
    if (raw ? e.type->isRawPtr() : (e.type->isPointer() || e.type->isInterface())) { // a copy, or a conversion
        emitValueInto(e, dst);
        return;
    }
    if (raw) { // rawptr p := object; just its address (null for an empty reference)
        std::string addr = addrNoRefCheck(e); // emits code, so before the store's text
        body_ << "  store ptr " << addr << ", ptr " << dst << ", align 8\n";
        return;
    }
    std::string addr = addrNoRefCheck(e); // pointing at an empty reference isn't a use
    std::string empty = tmp(), rt = tmp(), v1 = tmp(), v2 = tmp();
    body_ << "  " << empty << " = icmp eq ptr " << addr << ", null\n";
    body_ << "  " << rt << " = select i1 " << empty << ", ptr null, ptr " << reflectName(e.type) << "\n";
    body_ << "  " << v1 << " = insertvalue %vizc.ptr undef, ptr " << addr << ", 0\n";
    body_ << "  " << v2 << " = insertvalue %vizc.ptr " << v1 << ", ptr " << rt << ", 1\n";
    body_ << "  store %vizc.ptr " << v2 << ", ptr " << dst << ", align 8\n";
}

// { a, b }: the struct's defaults first, then each listed field in order.
void IrGen::emitStructInto(const InitListExpr& l, const std::string& dst) {
    const Type* t = l.type;
    emitDefaultInto(dst, t);
    for (size_t i = 0; i < l.items.size(); ++i) {
        if (t->structDecl->fields[i].type.isRef) { // a reference field: the item's address
            std::string target = addrNoRefCheck(*l.items[i]);
            std::string p = fieldAddr(t, dst, i);
            body_ << "  store ptr " << target << ", ptr " << p << ", align 8\n";
            continue;
        }
        std::string p = fieldAddr(t, dst, i);
        emitValueInto(*l.items[i], p); // the default of a field that owns memory is empty, so nothing is lost
    }
}

// The address of field `index` of the struct at `base`. A union's fields are all at its start.
std::string IrGen::fieldAddr(const Type* t, const std::string& base, size_t index) {
    if (t->isStruct() && t->structDecl->isUnion) return base;
    std::string p = tmp();
    body_ << "  " << p << " = getelementptr inbounds " << t->llvmName << ", ptr " << base << ", i32 0, i32 " << index
          << "\n";
    return p;
}

// Structs and static arrays are always zeroed and copied as memory, never as one LLVM value: clang's optimiser
// splits such a value into its every field and element, and takes minutes over one of a few hundred KB.

// Type-based alias information for optimised code. A dynamic array or string keeps its size and buffer address in a
// %vizc.arr, which only the runtime and copies of whole values write (with untagged instructions, which may alias
// anything). So the loads of those two (headerTag) can't be changed by assigning a plain value (dataTag), and clang can
// read them once before a loop that writes elements, instead of again after every write.
std::string IrGen::headerTag() { return aliasTag(0); }
std::string IrGen::dataTag() { return aliasTag(1); }

std::string IrGen::aliasTag(int which) {
    if (!optimized_ || gAmiga || gC64) return ""; // Amiga code goes through C, which has no use for it
    if (!aliasTags_) {
        aliasTags_ = metaCounter_ + 1; // the root, the two types, and a tag for each
        metaCounter_ += 5;
    }
    return ", !tbaa !" + std::to_string(aliasTags_ + 3 + which);
}

void IrGen::emitAliasTags() {
    if (!aliasTags_) return;
    auto id = [&](int i) { return "!" + std::to_string(aliasTags_ + i); };
    out_ << "\n" << id(0) << " = !{!\"vizc\"}\n";
    out_ << id(1) << " = !{!\"vizc array header\", " << id(0) << ", i64 0}\n";
    out_ << id(2) << " = !{!\"vizc data\", " << id(0) << ", i64 0}\n";
    out_ << id(3) << " = !{" << id(1) << ", " << id(1) << ", i64 0}\n";
    out_ << id(4) << " = !{" << id(2) << ", " << id(2) << ", i64 0}\n";
}

// Copies the bytes of the value at src to dst. Unless `overlap`, they're separate or the same object.
void IrGen::emitCopy(const std::string& dst, const std::string& src, const Type* t, bool overlap) {
    if (!typeSize(t)) return;
    std::string al = "ptr align " + std::to_string(typeAlign(t)) + " ";
    body_ << "  call void @llvm." << (overlap ? "memmove" : "memcpy") << ".p0.p0.i64(" << al << dst << ", " << al << src
          << ", i64 " << typeSize(t) << ", i1 false)" << (needsDrop(t) ? "" : dataTag()) << "\n";
}

void IrGen::emitZero(const std::string& dst, const Type* t) {
    if (!typeSize(t)) return;
    body_ << "  call void @llvm.memset.p0.i64(ptr align " << typeAlign(t) << " " << dst << ", i8 0, i64 " << typeSize(t)
          << ", i1 false)\n";
}

// Gives the object at dst its type's default value.
void IrGen::emitDefaultInto(const std::string& dst, const Type* t) {
    if (isAggregate(t)) {
        emitZero(dst, t);
        emitNonZeroDefaults(dst, t);
    } else
        body_ << "  store " << t->llvmName << " " << defaultValue(t) << ", ptr " << dst << alignSuffix(t) << "\n";
}

// The same, where every byte at dst is already 0.
void IrGen::emitNonZeroDefaults(const std::string& dst, const Type* t) {
    if (isZeroDefault(t)) return;
    if (t->isStruct()) {
        auto& fields = t->structDecl->fields;
        for (size_t i = 0; i < fields.size(); ++i) {
            if (isZeroField(fields[i])) continue;
            const Type* ft = fields[i].type.type;
            std::string p = fieldAddr(t, dst, i);
            if (isAggregate(ft) && !fields[i].init) emitNonZeroDefaults(p, ft);
            else body_ << "  store " << ft->llvmName << " " << fieldDefault(fields[i]) << ", ptr " << p << alignSuffix(ft) << "\n";
        }
        return;
    }
    if (!t->isArray()) {
        body_ << "  store " << t->llvmName << " " << defaultValue(t) << ", ptr " << dst << alignSuffix(t) << "\n";
        return;
    }
    if (t->count <= 4) {
        for (uint64_t i = 0; i < t->count; ++i) {
            std::string p = tmp();
            body_ << "  " << p << " = getelementptr inbounds " << t->llvmName << ", ptr " << dst << ", i64 0, i64 " << i << "\n";
            emitNonZeroDefaults(p, t->elem);
        }
        return;
    }
    std::string before = curBlock_, loop = newLabel("default.elem"), done = newLabel("default.done");
    std::string i = tmp(), next = tmp(), p = tmp(), more = tmp();
    std::ostringstream outer; // the phi names the block the pass ends in, known only once its body is made
    outer.swap(body_);
    startBlock(loop);
    std::string label = body_.str();
    body_.str("");
    body_ << "  " << p << " = getelementptr inbounds " << t->llvmName << ", ptr " << dst << ", i64 0, i64 " << i << "\n";
    emitNonZeroDefaults(p, t->elem);
    body_ << "  " << next << " = add nuw nsw i64 " << i << ", 1\n";
    body_ << "  " << more << " = icmp ult i64 " << next << ", " << t->count << "\n";
    body_ << "  br i1 " << more << ", label %" << loop << ", label %" << done << "\n";
    std::string pass = body_.str();
    outer.swap(body_);
    body_ << "  br label %" << loop << "\n" << label;
    body_ << "  " << i << " = phi i64 [ 0, %" << before << " ], [ " << next << ", %" << curBlock_ << " ]\n" << pass;
    startBlock(done);
}

// Moves the value at src to dst (a byte copy: src must not be dropped afterwards).
void IrGen::emitMove(const std::string& dst, const std::string& src, const Type* t) {
    if (isAggregate(t)) {
        emitCopy(dst, src, t);
        return;
    }
    std::string v = tmp();
    body_ << "  " << v << " = load " << t->llvmName << ", ptr " << src << alignSuffix(t) << "\n";
    body_ << "  store " << t->llvmName << " " << v << ", ptr " << dst << alignSuffix(t) << "\n";
}

// Frees what the value at p owns.
void IrGen::emitDrop(const std::string& p, const Type* t) {
    switch (t->kind) {
    case TypeKind::String: body_ << "  call void @vizc_str_release(ptr " << p << ")\n"; return;
    case TypeKind::Function: body_ << "  call void @vizc_fn_release(ptr " << p << ")\n"; return;
    case TypeKind::Thread: body_ << "  call void @vizc_thread_drop(ptr " << p << ")\n"; return; // joins it first
    case TypeKind::LockGuard: { // the end of lock (m) { }: unlock m
        std::string m = tmp();
        body_ << "  " << m << " = load ptr, ptr " << p << ", align 8\n";
        body_ << "  call void @vizc_mutex_unlock(ptr " << m << ", ptr null)\n";
        return;
    }
    case TypeKind::DynArray:
        body_ << "  call void @vizc_arr_release(ptr " << p << ", i64 " << typeSize(t->elem) << ", ptr " << dropFn(t->elem)
              << ")\n";
        return;
    case TypeKind::HashTable: {
        unsigned ss, io;
        htLayout(t, ss, io);
        body_ << "  call void @vizc_ht_release(ptr " << p << ", i64 " << ss << ", i64 " << io << ", ptr "
              << (t->elemIsRef ? std::string("null") : dropFn(t->elem)) << ")\n";
        return;
    }
    default:
        if (needsDrop(t)) body_ << "  call void " << dropFn(t) << "(ptr " << p << ")\n";
        return;
    }
}

// dst = a copy of the value at src, where dst holds nothing that needs freeing.
void IrGen::emitClone(const std::string& dst, const std::string& src, const Type* t) {
    switch (t->kind) {
    case TypeKind::String: body_ << "  call void @vizc_str_copy(ptr " << dst << ", ptr " << src << ")\n"; return;
    case TypeKind::Thread: body_ << "  store ptr null, ptr " << dst << ", align 8\n"; return; // never copied (Sema)
    case TypeKind::Function: body_ << "  call void @vizc_fn_copy(ptr " << dst << ", ptr " << src << ")\n"; return;
    case TypeKind::DynArray:
        body_ << "  call void @vizc_arr_copy(ptr " << dst << ", ptr " << src << ", i64 " << typeSize(t->elem) << ", ptr "
              << cloneFn(t->elem) << ")\n";
        return;
    case TypeKind::HashTable: {
        unsigned ss, io;
        htLayout(t, ss, io);
        body_ << "  call void @vizc_ht_copy(ptr " << dst << ", ptr " << src << ", i64 " << ss << ", i64 " << io << ", ptr "
              << (t->elemIsRef ? std::string("null") : cloneFn(t->elem)) << ")\n";
        return;
    }
    default:
        if (needsDrop(t)) body_ << "  call void " << cloneFn(t) << "(ptr " << dst << ", ptr " << src << ")\n";
        else emitMove(dst, src, t); // plain bytes
        return;
    }
}

// The function that drops one value of type t, for the runtime to call on elements: null if there's
// nothing to free.
std::string IrGen::dropFn(const Type* t) {
    if (!needsDrop(t)) return "null";
    if (t->isString()) return "@vizc_str_release";
    if (t->isFunction()) return "@vizc_fn_release";
    if (t->kind == TypeKind::Thread) return "@vizc_thread_drop";
    auto it = dropNames_.find(t);
    if (it != dropNames_.end()) return it->second;
    std::string name = "@vizc.drop." + std::to_string(dropNames_.size());
    dropNames_[t] = name;
    helpers_.push_back({t, HelperKind::Drop, name});
    return name;
}

// new(type) makes any type a local can have, other than function values: not void, the reflection data's own structs
// or the globals struct.
static bool makeableByType(const Type* t, const Module* m) {
    if (t->isVoid() || t->isFunction() || t->kind == TypeKind::LockGuard) return false;
    if ((t->isStruct() || t->isInterface()) && (t->structDecl->builtin || (m && t->structDecl == m->globalsStruct)))
        return false;
    return true;
}

std::string IrGen::initFn(const Type* t) {
    if (!makeableByType(t, module_)) return "null";
    if (isZeroDefault(t)) {
        usesInitZero_ = true;
        return "@vizc.init.zero";
    }
    auto it = initNames_.find(t);
    if (it != initNames_.end()) return it->second;
    std::string name = "@vizc.init." + std::to_string(initNames_.size());
    initNames_[t] = name;
    helpers_.push_back({t, HelperKind::Init, name});
    return name;
}

std::string IrGen::typedDropFn(const Type* t) { return makeableByType(t, module_) ? dropFn(t) : std::string("null"); }

std::string IrGen::cloneFn(const Type* t) {
    if (!needsDrop(t)) return "null";
    if (t->isString()) return "@vizc_str_copy";
    if (t->isFunction()) return "@vizc_fn_copy";
    auto it = cloneNames_.find(t);
    if (it != cloneNames_.end()) return it->second;
    std::string name = "@vizc.clone." + std::to_string(cloneNames_.size());
    cloneNames_[t] = name;
    helpers_.push_back({t, HelperKind::Clone, name});
    return name;
}

// The drop and clone functions of structs and static arrays that own heap memory (and of other types the
// runtime needs one for). Making one can ask for more, e.g. for a struct inside a struct.
void IrGen::emitHelpers() {
    for (size_t h = 0; h < helpers_.size(); ++h) {
        Helper hp = helpers_[h];
        const Type* t = hp.type;
        allocas_.str("");
        body_.str("");
        tmpCounter_ = 0;
        curBlock_ = "entry";
        bool clone = hp.kind == HelperKind::Clone;
        if (hp.kind == HelperKind::Init) { // new(type): the object is zeroed already
            emitNonZeroDefaults("%p", t);
            out_ << "define internal void " << hp.name << "(ptr %p) {\nentry:\n" << allocas_.str() << body_.str()
                 << "  ret void\n}\n\n";
            continue;
        }
        if (t->isStruct()) {
            auto& fields = t->structDecl->fields;
            if (clone)
                body_ << "  call void @llvm.memcpy.p0.p0.i64(ptr %d, ptr %s, i64 " << typeSize(t) << ", i1 false)\n";
            for (size_t i = 0; i < fields.size(); ++i) {
                const Type* ft = fields[i].type.type;
                if (fields[i].type.isRef || !needsDrop(ft)) continue;
                std::string a = tmp();
                body_ << "  " << a << " = getelementptr inbounds " << t->llvmName << ", ptr " << (clone ? "%d" : "%p")
                      << ", i32 0, i32 " << i << "\n";
                if (clone) {
                    std::string b = tmp();
                    body_ << "  " << b << " = getelementptr inbounds " << t->llvmName << ", ptr %s, i32 0, i32 " << i << "\n";
                    emitClone(a, b, ft);
                } else
                    emitDrop(a, ft);
            }
        } else if (t->isArray()) {
            std::string n = std::to_string(t->count), es = std::to_string(typeSize(t->elem));
            if (clone)
                body_ << "  call void @vizc_each_clone(ptr %d, ptr %s, i64 " << n << ", i64 " << es << ", ptr "
                      << cloneFn(t->elem) << ")\n";
            else
                body_ << "  call void @vizc_each_drop(ptr %p, i64 " << n << ", i64 " << es << ", ptr " << dropFn(t->elem)
                      << ")\n";
        } else if (clone)
            emitClone("%d", "%s", t);
        else
            emitDrop("%p", t);
        out_ << "define internal void " << hp.name << (clone ? "(ptr %d, ptr %s)" : "(ptr %p)") << " {\nentry:\n"
             << allocas_.str() << body_.str() << "  ret void\n}\n\n";
    }
}

// --------------------------------------------------------------------- hashtables

// A slot is the i64 hash, a used byte at 8, then the item (a pointer for hashtable<T&>) at itemOffset.
void IrGen::htLayout(const Type* t, unsigned& slotSize, unsigned& itemOffset) const {
    unsigned size = t->elemIsRef ? (gAmiga ? 4 : 8) : typeSize(t->elem);
    unsigned align = t->elemIsRef ? (gAmiga ? 2 : 8) : typeAlign(t->elem);
    itemOffset = (9 + align - 1) / align * align;
    unsigned slotAlign = align > 8 ? align : 8;
    slotSize = (itemOffset + size + slotAlign - 1) / slotAlign * slotAlign;
}

// t.insert(hash, item), t.contains(hash), t.remove(hash), t.clear(), t.free(). (find is an lvalue: emitAddr.)
std::string IrGen::emitHashMethod(const MethodCallExpr& c) {
    using HM = MethodCallExpr::HashMethod;
    const Type* ht = c.object->type;
    const Type* et = ht->elem;
    unsigned ss, io;
    htLayout(ht, ss, io);
    std::string layout = ", i64 " + std::to_string(ss) + ", i64 " + std::to_string(io);
    std::string drop = ht->elemIsRef ? std::string("null") : dropFn(et);
    switch (c.hashMethod) {
    case HM::Insert: {
        // The item is computed first, since it may read the table (t.insert(h2, t.find(h1))) before slots move.
        std::string h = emitExpr(*c.args[0]);
        const Expr& item = *c.args[1];
        std::string v;
        bool built = !ht->elemIsRef && (isAggregate(et) || needsDrop(et) || item.kind == ExprKind::InitList);
        if (ht->elemIsRef) v = emitAddr(item); // the address to refer to
        else if (built) {
            v = tempSlot(et);
            emitValueInto(item, v);
        } else
            v = emitExpr(item);
        std::string base = emitAddr(*c.object);
        std::string slot = tmp();
        body_ << "  " << slot << " = call ptr @vizc_ht_insert_slot(ptr " << base << ", i64 " << h << layout << ", ptr "
              << drop << ")\n";
        if (ht->elemIsRef) body_ << "  store ptr " << v << ", ptr " << slot << ", align 8\n";
        else if (built) emitMove(slot, v, et);
        else body_ << "  store " << et->llvmName << " " << v << ", ptr " << slot << alignSuffix(et) << "\n";
        return "";
    }
    case HM::Contains: {
        std::string h = emitExpr(*c.args[0]);
        std::string base = emitAddr(*c.object);
        std::string p = tmp(), r = tmp();
        body_ << "  " << p << " = call ptr @vizc_ht_find(ptr " << base << ", i64 " << h << layout << ")\n";
        body_ << "  " << r << " = icmp ne ptr " << p << ", null\n";
        return r;
    }
    case HM::Remove: {
        std::string h = emitExpr(*c.args[0]);
        std::string base = emitAddr(*c.object);
        std::string n = tmp(), r = tmp();
        body_ << "  " << n << " = call i32 @vizc_ht_remove(ptr " << base << ", i64 " << h << layout << ", ptr " << drop
              << ")\n";
        body_ << "  " << r << " = icmp ne i32 " << n << ", 0\n";
        return r;
    }
    case HM::Clear:
    case HM::Free: {
        std::string base = emitAddr(*c.object);
        body_ << "  call void @vizc_ht_" << (c.hashMethod == HM::Clear ? "clear" : "release") << "(ptr " << base << layout
              << ", ptr " << drop << ")\n";
        return "";
    }
    default: return "";
    }
}

// The number of bytes in the string at p, as an i64.
std::string IrGen::stringBytes(const std::string& p) {
    std::string size = tmp(), n = tmp();
    body_ << "  " << size << " = load i32, ptr " << p << ", align 8" << headerTag() << "\n";
    body_ << "  " << n << " = zext i32 " << size << " to i64\n";
    return n;
}

// A pointer to the string value of e: e itself when it can be addressed, otherwise a temporary built here
// (added to temps, for the caller to release).
std::string IrGen::stringPtr(const Expr& e, std::vector<std::string>& temps) {
    if (e.addressable()) return emitAddr(e);
    std::string t = tempString();
    emitStringInto(e, t);
    temps.push_back(t);
    return t;
}

// s.size(), s.hash(), s.ends_with(x), and s.lower() where a value is wanted (it's built and freed).
// A literal's size and hash work on its constant directly.
std::string IrGen::emitStringMethod(const MethodCallExpr& c) {
    using SM = MethodCallExpr::StringMethod;
    const Expr& s = *c.object;
    const StringLitExpr* lit = s.kind == ExprKind::StringLit ? static_cast<const StringLitExpr*>(&s) : nullptr;
    if (c.stringMethod == SM::Size && lit) return std::to_string(lit->value.size());
    std::string r = tmp();
    if (c.stringMethod == SM::Hash && lit) {
        body_ << "  " << r << " = call i64 @vizc_hash_bytes(ptr " << lit->irName << ", i64 " << lit->value.size() << ")\n";
        return r;
    }
    if (c.stringMethod == SM::CStr) { // s.cstr(): a 0 after the bytes, and the buffer's address
        std::string a = emitAddr(s);
        body_ << "  " << r << " = call ptr @vizc_str_cstr(ptr " << a << ")\n";
        return r;
    }
    std::vector<std::string> temps;
    if (c.stringMethod == SM::Lower) { // on its own: build it and free it
        std::string t = tempString();
        emitStringInto(c, t);
        body_ << "  call void @vizc_str_release(ptr " << t << ")\n";
        return "";
    }
    std::string p = stringPtr(s, temps);
    switch (c.stringMethod) {
    case SM::Size: {
        std::string n = stringBytes(p);
        body_ << "  " << r << " = trunc i64 " << n << " to i32\n";
        break;
    }
    case SM::Hash: body_ << "  " << r << " = call i64 @vizc_str_hash(ptr " << p << ")\n"; break;
    case SM::EndsWith: {
        const Expr& x = *c.args[0];
        std::string n = tmp();
        if (x.kind == ExprKind::StringLit) {
            auto& xl = static_cast<const StringLitExpr&>(x);
            body_ << "  " << n << " = call i32 @vizc_str_endswith(ptr " << p << ", ptr " << xl.irName << ", i64 "
                  << xl.value.size() << ")\n";
        } else {
            std::string q = stringPtr(x, temps);
            body_ << "  " << n << " = call i32 @vizc_str_endswith_str(ptr " << p << ", ptr " << q << ")\n";
        }
        body_ << "  " << r << " = icmp ne i32 " << n << ", 0\n";
        break;
    }
    case SM::ToEnum: { // MyEnum.from_string(s, e): the runtime looks s up in the enum's reflect_type
        std::string out = emitAddr(*c.args[0]), n = tmp();
        body_ << "  " << n << " = call i32 @vizc_enum_from_str(ptr " << p << ", ptr " << reflectName(c.args[0]->type)
              << ", ptr " << out << ")\n";
        body_ << "  " << r << " = icmp ne i32 " << n << ", 0\n";
        break;
    }
    default: break;
    }
    for (auto& t : temps) body_ << "  call void @vizc_str_release(ptr " << t << ")\n";
    return r;
}

} // namespace viz
