#pragma once
#include "Ast.h"
#include <set>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

namespace viz {

// Emits textual LLVM IR (.ll). Writing text keeps vizcomp free of any LLVM
// library dependency; clang/llc turn the .ll into object code.
//
// C interop: globals and functions use their plain names, and a method
// `S.m(args)` becomes the C function `S_m(S* this, args)`.
class IrGen {
public:
    // debug: check every use of a reference, and report an empty one by name and line instead of crashing.
    // debugInfo: emit debug metadata (CodeView, for a PDB); optimized: the code is optimised (-O1 and up).
    IrGen(Diagnostics& diag, bool debug = false, bool debugInfo = false, bool optimized = false)
        : diag_(diag), debug_(debug), dbg_(debugInfo), optimized_(optimized) {}
    // A module that defines main also gets the exe's entry point, mainCRTStartup,
    // which calls main and passes its result to ExitProcess (VIZC never uses the C runtime).
    std::string generate(const Module& m, const std::string& sourceName, const std::string& triple);
    // --profile: ids shared by every file of the build, keyed by the function's LLVM name, so a function imported by
    // several files has one id. Each function sets heat_map[id] to 255 when it's called, and adds the ticks from its
    // entry to its exit to the current frame's profile entry. The entry point sizes both with kHeatCountPlaceholder,
    // which vizcomp replaces with the final count once every file is compiled. New objects record their
    // reflect_type, and the entry point starts the live inspector's thread.
    struct Profile {
        std::unordered_map<std::string, int> ids;
        std::string functions, structs;
        std::set<std::pair<int, std::string>> calls; // target symbol may be defined in a later input
        std::set<std::string> declarations;
    };
    void setProfile(Profile* data) {
        graph_ = data;
        heatIds_ = &data->ids;
        profile_ = true;
    }
    static constexpr const char* kHeatCountPlaceholder = "@@VIZC_HEAT_COUNT@@";

private:
    void emitStructType(const StructDecl& s);
    std::string fieldAddr(const Type* t, const std::string& base, size_t index);
    void emitReflection(const Module& m);
    std::string reflectName(const Type* t) const;
    void emitGlobal(const GlobalVarDecl& g);
    void emitFunction(const FuncDecl& fn);
    void emitDeclaration(const FuncDecl& fn);
    void emitEntryPoint(bool takesArgs);
    std::unordered_map<std::string, int>* heatIds_ = nullptr;
    Profile* graph_ = nullptr;
    bool profile_ = false;
    const Type* globalsType_ = nullptr; // the implicit globals struct, if the file has one (for the live inspector)
    int profileId_ = -1;
    std::string profileStart_; // --profile: the function's entry time (an i64 in the entry block), or empty
    void emitProfileExit();    // --profile: before each ret, adds the time since entry to the function's entry
    int heatId(const FuncDecl& fn) const; // -1 without --profile
    size_t rtCount_ = 0; // the number of reflect_types in the table
    std::string signature(const FuncDecl& fn, bool withNames);
    std::string paramIrType(const TypeRef& t); // a parameter's LLVM type, following the C convention for structs

    void emitStmt(const Stmt& s);
    void emitStmtKind(const Stmt& s);
    void freeExprTemps(size_t mark = 0);
    std::string emitExpr(const Expr& e);   // returns an operand: constant or %temp
    std::string emitAddr(const Expr& e);   // returns a ptr operand for an lvalue
    std::string emitCast(const std::string& v, const Type* from, const Type* to);
    // A struct result is built at *dst (or a fresh slot), and its address returned.
    std::string emitCall(const FuncDecl& fn, const std::string* thisPtr, const std::vector<ExprPtr>& args,
                         const std::string* dst = nullptr, const std::string* callee = nullptr);
    // Interfaces: s.m(args) through the vtable, the vtables themselves, and the reflect_type a vtable starts with.
    std::string emitIfaceCall(const MethodCallExpr& c, const std::string* dst = nullptr);
    void emitVTables(const Module& m);
    std::string vtableName(const StructDecl& s, const StructDecl& iface) const;
    std::string ifaceType(const std::string& value); // the reflect_type of an interface value's object, or null
    bool usesIfaces_ = false;
    std::string emitCallTo(const TypeRef& ret, const std::string& callee, std::vector<std::string> ops,
                           const std::vector<std::string>& temps, const std::string* dst);
    std::string emitValueCall(const Expr& e, const std::string* dst);
    void emitLambdaInto(const LambdaExpr& l, const std::string& dst);
    std::string emitFnCall(const MethodCallExpr& c, const std::string* dst = nullptr);
    void emitArrayMethod(const MethodCallExpr& c);
    std::string sortThunk(const Type* fnType); // @vizc.less.N for a.sort(less), made once per function type
    void emitSortThunks();
    void emitCaptureManager(const LambdaExpr& l);
    struct SortThunk { const Type* fnType; std::string name; };
    std::vector<SortThunk> sortThunks_;
    std::unordered_map<const Type*, std::string> sortThunkNames_;
    std::string emitHashMethod(const MethodCallExpr& c);
    void htLayout(const Type* t, unsigned& slotSize, unsigned& itemOffset) const;
    std::string emitStringMethod(const MethodCallExpr& c);
    std::string literalString(const StringLitExpr& s);
    std::string stringPtr(const Expr& e, std::vector<std::string>& temps); // a vizc.str* for any string expression
    std::string stringBytes(const std::string& p);

    // Values that own heap memory (needsDrop): copying clones it, discarding drops it.
    void emitValueInto(const Expr& e, const std::string& dst); // builds e's value at dst, which holds nothing
    void emitStructInto(const InitListExpr& l, const std::string& dst);
    void emitPointerBind(const Expr& e, const std::string& dst, bool raw); // pointer (or rawptr) := object
    void emitDrop(const std::string& p, const Type* t);
    void emitClone(const std::string& dst, const std::string& src, const Type* t);
    void emitMove(const std::string& dst, const std::string& src, const Type* t);
    void emitCopy(const std::string& dst, const std::string& src, const Type* t, bool overlap = false);
    void emitZero(const std::string& dst, const Type* t);
    void emitDefaultInto(const std::string& dst, const Type* t);
    void emitNonZeroDefaults(const std::string& dst, const Type* t);
    std::string dropFn(const Type* t);  // "null", a runtime function or a generated @vizc.drop.N
    std::string cloneFn(const Type* t); // "null", a runtime function or a generated @vizc.clone.N
    // new(type) and delete through a pointer: a reflect_type's hidden $init and $drop (see emitReflection).
    std::string initFn(const Type* t);  // "null" if new(type) can't make one, @vizc.init.zero or a generated @vizc.init.N
    std::string typedDropFn(const Type* t); // dropFn, for the types new(type) can make; otherwise "null"
    bool usesInitZero_ = false;
    const Module* module_ = nullptr;   // the module being generated        // @vizc.init.zero, the $init of every type whose default is all zeros
    void emitHelpers();
    enum class HelperKind { Drop, Clone, Init };
    struct Helper { const Type* type; HelperKind kind; std::string name; };
    std::vector<Helper> helpers_;
    std::unordered_map<const Type*, std::string> dropNames_, cloneNames_, initNames_;
    std::string bytePtr(const std::string& base, int offset);
    void releaseScopes(size_t downTo);
    void emitStringInto(const Expr& e, const std::string& dst);
    void emitFormatInto(const FormatExpr& f, const std::string& dst);
    void appendString(const std::string& dst, const Expr& e);
    std::string tempString();
    std::string tempSlot(const Type* t);
    void emitArrayInto(const InitListExpr& l, const std::string& dst); // static array at dst
    void emitDynArrayInto(const InitListExpr& l, const std::string& dst); // dynamic array at dst (holds nothing)
    void boundsCheck(const std::string& idx, const std::string& count);
    std::string constInit(const Expr& e, const Type* t);
    std::string globalBuffer(size_t count, const std::string& type, const std::string& init, unsigned align);
    int globalBuffers_ = 0;
    std::string callArg(const Param& p, const Expr& arg, std::vector<std::string>& temps);
    std::string tmp();
    std::string alignSuffix(const Type* t) const;
    std::string headerTag(); // ", !tbaa !N" for a load of a dynamic array's or string's size or buffer address
    std::string dataTag();   // ", !tbaa !N" for storing a plain value, which can't be either of those
    std::string aliasTag(int which);
    void emitAliasTags();
    int aliasTags_ = 0; // the first of their metadata nodes, or 0 if none is used

    Diagnostics& diag_;
    bool debug_ = false;

    // Debug information (DebugInfo.cpp).
    bool dbg_ = false, optimized_ = false;
    std::ostringstream meta_;          // metadata nodes, written after everything else
    int metaCounter_ = 0;
    std::string cu_, subprogram_, fnLoc_, diVoidPtr_, diByte_;
    int diFileOfFn_ = 0;
    std::vector<std::string> diScopes_; // the function, then its open blocks
    std::vector<std::string> diGlobals_;
    std::unordered_map<int, std::string> diFiles_;
    std::unordered_map<const Type*, std::string> diTypes_, diRefTypes_;
    std::unordered_map<std::string, std::string> locCache_;
    const Type* reflectStruct_ = nullptr; // reflect_type, for a pointer's type field
    std::string meta(const std::string& node);
    std::string diFile(int file);
    std::string diType(const Type* t);
    std::string diRefType(const Type* t);
    std::string diVoidPtr();
    std::string diByte();
    void beginDebugFunction(const FuncDecl& fn, const std::string& displayName);
    std::string dbgLocation(const SourceLoc& loc);
    void dbgMark(const SourceLoc& loc);
    void dbgPushScope(const SourceLoc& loc);
    void dbgPopScope();
    void dbgDeclare(const std::string& slot, const std::string& name, const std::string& type, const SourceLoc& loc,
                    int argNo = 0, const char* flags = nullptr);
    void dbgDeclareVar(const VarSymbol& sym, const SourceLoc& loc, int argNo = 0);
    std::string attachLocations(const std::string& body);
    void emitDebugMetadata();
    std::string dbgGlobal(const GlobalVarDecl& g);
    std::unordered_map<const FuncDecl*, const LambdaExpr*> lambdaOf_;
    bool fnBodyBlock_ = false; // the next block is a function's body: its scope is the function's
    bool skipRefCheck_ = false;            // the next emitAddr is a binding or .valid, not a use
    std::string sourceName_;
    static std::string comdatName(const std::string& irName);
    std::vector<std::string> refMessages_;
    bool usesNew_ = false;
    std::string message(const std::string& text); // a constant C string (@.refmsg.N) for the runtime
    std::string where(const SourceLoc& loc);      // "file.vc(line,col)"
    std::string emitNew(const NewExpr& n);         // new T: the new object's address
    std::string emitTypedNew(const NewExpr& n);    // new(type): the address of a slot holding the new pointer
    std::string emitPointerMethod(const MethodCallExpr& c); // p.member(i), p.item(i): the address of a slot holding it
    void emitDelete(const DeleteStmt& d);
    std::string emitSyncMethod(const MethodCallExpr& c); // atomics, mutex, semaphore and thread methods
    bool usesSync_ = false;
    std::vector<std::pair<std::string, const Type*>> exprTemps_; // results this statement uses in place, to free
    std::unordered_map<std::string, const Type*> fnTemps_; // call temporaries that are function values, not strings
    std::string emitRefCall(const Expr& e);        // T& f(): the address it returns, unchecked
    std::string emitDebugBuiltin(const CallExpr& c); // breakpoint(), assert(...), dump(x), stacktrace()
    std::vector<FormatSpec> fmtSpecs_;     // each {...} spec, emitted as a constant // debug: the message of each reference check
    std::string addrNoRefCheck(const Expr& e);
    void refCheck(const std::string& ptr, const Expr& e, const std::string& name);
    std::ostringstream out_;
    std::ostringstream allocas_; // hoisted into the entry block
    std::ostringstream body_;
    int tmpCounter_ = 0;
    std::string compoundAddr_; // while emitting x op= v: the address of x
    bool compoundVolatile_ = false; // and whether x is volatile
    std::unordered_map<const Type*, size_t> reflectIds_; // type -> its reflection id
    int labelCounter_ = 0;
    std::string curBlock_; // label of the basic block being emitted (for phi)
    std::string newLabel(const char* prefix);
    void startBlock(const std::string& label);
    std::string emitLogical(const BinaryExpr& b);
    // Function values owned by each open block, released (heap captures freed) when it ends.
    // Values owned by each open block (function values and strings) with the runtime function that releases them.
    std::vector<std::vector<std::pair<std::string, const Type*>>> owned_;
    const TypeRef* curRet_ = nullptr; // the return type of the function being emitted
    // The open switches and loops break; can leave, innermost last: the label after it, the number of owned_
    // scopes open outside it (break releases the rest), and whether a break went there.
    // A loop's continueLabel starts its next pass (empty for a switch).
    struct BreakTarget { std::string label; size_t depth; bool used = false; std::string continueLabel; };
    std::vector<BreakTarget> breakTargets_;
    void emitSwitch(const SwitchStmt& sw);
    bool terminated_ = false;
};

std::string llvmDouble(double d);

} // namespace viz
