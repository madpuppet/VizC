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
    bool isVolatile = false; // volatile T: every read and write happens, in order (hardware registers)
    // array<T,N> (arrayCount = N) or array<T> (arrayCount = 0): the element type, resolved by Sema.
    std::shared_ptr<TypeRef> elem;
    uint64_t arrayCount = 0;
    bool isHashTable = false; // hashtable<T> or hashtable<T&> (elem->isRef)
    bool isAtomic = false;    // atomic<T>
    // array<T, MyEnum.count>: a size taken from an enum, resolved by Sema
    std::string countEnum, countMember;
};

// A TypeRef for an already-known type.
inline TypeRef typeRefOf(const Type* t, SourceLoc loc = {}, bool isRef = false) {
    TypeRef r;
    r.name = t->name;
    r.loc = loc;
    r.type = t;
    r.isRef = isRef;
    return r;
}

struct VarSymbol {
    // Capture: a lambda's copy of a captured variable, stored in the lambda's capture block.
    enum class Storage { Global, Local, Param, Capture };
    std::string name;
    const Type* type = nullptr;
    Storage storage = Storage::Local;
    bool isRef = false; // a reference: its storage holds the address of the object it refers to
    bool isVolatile = false; // the variable, or what the reference refers to, is volatile
    std::string irName; // "@name" for globals, "%name" / "%name.N" for locals
    unsigned captureIndex = 0; // Capture: field index in the lambda's capture block
    std::string envType;       // Capture: LLVM type of that block, e.g. "%main.lambda.1.env"
};

// ---------------------------------------------------------------- expressions

enum class ExprKind { IntLit, FloatLit, StringLit, BoolLit, Index, InitList, VarRef, This, Member, Unary, Binary, Call, MethodCall, Cast, Lambda, EnumValue, Reflect, Valid, Format, PtrDeref, CompoundTarget, NullPtr, New, Iface };

// What an expression is, beyond its type. Sema works it out once (Sema::category) and IrGen reads it.
enum class ValueCat {
    Value,    // a temporary: a literal, arithmetic, a call, a.size(); it has no address
    LValue,   // storage that can be assigned and referred to: a variable, field, element, reference
    ReadOnly, // storage that can be read and referred to but not changed: reflection data
    Ref,      // a reference that may be empty, such as table.find(h) or a pointer bound to a T&; assignable
};

struct Expr {
    ExprKind kind;
    SourceLoc loc;
    const Type* type = nullptr; // set by Sema
    ValueCat cat = ValueCat::Value; // set by Sema
    // It has an address: IrGen can use emitAddr instead of building a temporary.
    bool addressable() const { return cat != ValueCat::Value; }
    Expr(ExprKind k, SourceLoc l) : kind(k), loc(l) {}
    virtual ~Expr() = default;
};
using ExprPtr = std::unique_ptr<Expr>;

struct IntLitExpr : Expr {
    int64_t value;          // a literal above INT64_MAX holds its u64 bit pattern, with isU64Bits set
    bool isU64Bits = false;
    IntLitExpr(SourceLoc l, int64_t v) : Expr(ExprKind::IntLit, l), value(v) {}
};

struct FloatLitExpr : Expr {
    double value;
    FloatLitExpr(SourceLoc l, double v) : Expr(ExprKind::FloatLit, l), value(v) {}
};

// nullptr: a null rawptr (or handle), an empty pointer, or bound to a reference, an empty reference.
struct NullPtrExpr : Expr {
    explicit NullPtrExpr(SourceLoc l) : Expr(ExprKind::NullPtr, l) {}
};

// new T, or new T { ... }: a new object on the heap, held by a reference or pointer until delete frees it.
// new(type), with a reflect_type& for the type: an object of a type known only when the program runs, as a pointer.
struct NewExpr : Expr {
    TypeRef target;
    ExprPtr init; // a { ... } list, or null for T's default value
    ExprPtr typeExpr; // new(type): the reflect_type& (target and init are unused)
    NewExpr(SourceLoc l, TypeRef t, ExprPtr i) : Expr(ExprKind::New, l), target(std::move(t)), init(std::move(i)) {}
};

struct BoolLitExpr : Expr {
    bool value;
    BoolLitExpr(SourceLoc l, bool v) : Expr(ExprKind::BoolLit, l), value(v) {}
};

struct StringLitExpr : Expr {
    std::string value; // bytes, without the 0 terminator
    std::string irName; // set by Sema: "@.str.N", the constant holding value + "\0"
    StringLitExpr(SourceLoc l, std::string v) : Expr(ExprKind::StringLit, l), value(std::move(v)) {}
};

// MyEnum.entry (type MyEnum), or MyEnum.count / MyEnum.max (type i32): a constant made by Sema.
struct EnumValueExpr : Expr {
    int64_t value;
    EnumValueExpr(SourceLoc l, int64_t v, const Type* t) : Expr(ExprKind::EnumValue, l), value(v) { type = t; }
};

// x.reflect or MyStruct.reflect: the read-only reflect_type of a type (x itself is not evaluated).
// Also the other read-only data the compiler builds, named by `symbol` (an LLVM global) with `type` set:
// reflect_types() (every reflect_type, as an array<reflect_type>), globals (a struct of references to every
// global) and heat_map (the runtime's array<u8>, one byte per function).
struct ReflectExpr : Expr {
    const Type* target;
    std::string symbol;
    ReflectExpr(SourceLoc l, const Type* t, const Type* reflectType) : Expr(ExprKind::Reflect, l), target(t) {
        type = reflectType;
    }
};

// ref.valid: true if the reference refers to something (its pointer isn't 0). Made by Sema.
struct ValidExpr : Expr {
    ExprPtr ref; // a reference variable, or a reference field of reflection data
    ValidExpr(SourceLoc l, ExprPtr r) : Expr(ExprKind::Valid, l), ref(std::move(r)) {}
};

// A pointer bound to a reference of type T (T &r := p;): p's object if p points at a T, otherwise empty.
// Made by Sema.
struct PtrDerefExpr : Expr {
    ExprPtr pointer;
    PtrDerefExpr(SourceLoc l, ExprPtr p, const Type* t) : Expr(ExprKind::PtrDeref, l), pointer(std::move(p)) { type = t; }
};

// An interface conversion, made by Sema:
//   impl set: a struct object as an interface value (Shape s := circle;): { the object's address, the vtable of
//             impl for the interface }; an empty reference gives an empty value.
//   toPointer: an interface value as a pointer (pointer p := s;): { the object's address, its struct's reflect_type }.
struct IfaceExpr : Expr {
    ExprPtr operand;
    const StructDecl* impl = nullptr;
    bool toPointer = false;
    IfaceExpr(SourceLoc l, ExprPtr o, const Type* t) : Expr(ExprKind::Iface, l), operand(std::move(o)) { type = t; }
};

// One {...} in a format string: [[fill]align][sign][#][0][width][.precision][type], as in std::format.
struct FormatSpec {
    int32_t width = 0;
    int32_t precision = -1; // -1: not given
    char fill = ' ';
    char align = 0;         // '<', '>', '^', or 0 for the type's default
    char sign = 0;          // '+', '-', ' ', or 0
    char alt = 0;           // '#'
    char zero = 0;          // '0': pad numbers with zeros after the sign
    char type = 0;          // d x X b B o c, f F e E g G, s, or 0
};

// print(fmt, args...) or string.format(fmt, args...). Sema splits the literal format string into pieces:
// text, or an argument with its spec.
struct FormatExpr : Expr {
    bool toString = false; // string.format: the result is a string; print: void
    ExprPtr file;          // fprint(f, ...): the file (a file&) to write to; the result is a file_error_code
    ExprPtr format;        // the literal format string (kept: the module's string list points at it)
    std::vector<ExprPtr> args;
    struct Piece {
        std::unique_ptr<StringLitExpr> text; // literal text, or null for an argument
        int arg = -1;
        FormatSpec spec;
    };
    std::vector<Piece> pieces;
    FormatExpr(SourceLoc l, bool str) : Expr(ExprKind::Format, l), toString(str) {}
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
    int arrayProp = -1;      // set by Sema for arrays and hashtables: 0 = .size, 1 = .capacity (read-only)
    bool pointerType = false; // set by Sema: p.type, the reflect_type& of what pointer p points at
    MemberExpr(SourceLoc l, ExprPtr o, std::string m)
        : Expr(ExprKind::Member, l), object(std::move(o)), member(std::move(m)) {}
};

// a[i]
struct IndexExpr : Expr {
    ExprPtr object;
    ExprPtr index;
    bool constIndex = false; // Sema checked a constant index against a static array's size
    IndexExpr(SourceLoc l, ExprPtr o, ExprPtr i) : Expr(ExprKind::Index, l), object(std::move(o)), index(std::move(i)) {}
};

// { a, b, c }: initialises an array or a struct (its fields in order; fields left out keep their defaults).
// Nested lists initialise arrays of arrays, struct fields and arrays of structs.
struct InitListExpr : Expr {
    std::vector<ExprPtr> items;
    explicit InitListExpr(SourceLoc l) : Expr(ExprKind::InitList, l) {}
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
    // Debugging built-ins (unless the program has its own function of that name): breakpoint(), assert(cond[, msg]),
    // dump(x) and stacktrace().
    enum class Builtin { None, Breakpoint, Assert, Dump, Stacktrace, Inspect, Uninspect } builtin = Builtin::None;
    std::string label; // dump(x): x as written, when it's a name or a chain of fields ("acct.owner")
    CallExpr(SourceLoc l, std::string c) : Expr(ExprKind::Call, l), callee(std::move(c)) {}
};

// obj.method(args), or obj(args) with method "": calling a function value (a variable of a
// function type such as "Callback").
struct MethodCallExpr : Expr {
    ExprPtr object;
    std::string method; // "" calls the function value itself
    std::vector<ExprPtr> args;
    FuncDecl* fn = nullptr;
    // A dynamic array's built-in method: set_size, set_capacity, insert, append, clear, free.
    enum class ArrayMethod { None, SetSize, SetCapacity, Insert, Append, Remove, RemoveUnordered, Clear, Free, Sort } arrayMethod = ArrayMethod::None;
    // A hashtable's built-in method. find(hash) is a reference to the item, empty if the hash isn't there.
    enum class HashMethod { None, Insert, Find, Contains, Remove, Clear, Free } hashMethod = HashMethod::None;
    // A string's built-in method: size() (bytes, i32), hash() (64-bit FNV-1a, i64), lower() (a new string,
    // ASCII letters lowered), ends_with(suffix) (bool), cstr() (rawptr to the bytes followed by a 0).
    // ToEnum is MyEnum.from_string(s, e): s is the object and e the only argument (bool; e is set if s names an entry).
    enum class StringMethod { None, Size, Hash, Lower, EndsWith, CStr, ToEnum } stringMethod = StringMethod::None;
    // A method of atomic<T>, atomic_flag, mutex, semaphore or thread.
    enum class SyncMethod {
        None, Load, Store, Exchange, CompareExchange, Add, Sub, And, Or, Xor, // atomic<T>
        TestAndSet, Clear, Test,                                             // atomic_flag
        Lock, Unlock, TryLock,                                               // mutex
        Signal, Wait,                                                        // semaphore (wait(ms) too)
        Start, Join, Running                                                 // thread (join(ms) too)
    } syncMethod = SyncMethod::None;
    // A pointer's built-in method: p.member(i), a pointer to field i of its struct (as reflection lists them), and
    // p.item(i), a pointer to item i of its array; each empty if there's no such field or item.
    enum class PointerMethod { None, Member, Item } pointerMethod = PointerMethod::None;
    FuncDecl* startMethod = nullptr; // t.start(w.run): run, a method of w's struct (args[0] is the MemberExpr w.run)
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

struct BlockStmt;

// A variable captured by value: "[a, b]".
struct Capture {
    std::string name;
    SourceLoc loc;
    ExprPtr value; // the captured variable, read in the enclosing function when the lambda is created
    VarSymbol sym; // the lambda's own copy
    unsigned offset = 0;
};

// "[captures] RET (params) { body }". It can only be stored in a variable of a function type.
struct LambdaExpr : Expr {
    std::vector<Capture> captures;
    std::unique_ptr<FuncDecl> fn; // the lambda's body, emitted as "@<outer>.lambda.N(ptr %env, params...)"
    bool hasRet = false;          // return type written explicitly
    std::string envType;          // LLVM type of the capture block; "" when nothing is captured
    unsigned dataSize = 0;        // bytes of captured data
    bool onHeap = false;          // more than 15 bytes: captures live in a heap block
    explicit LambdaExpr(SourceLoc l);
    ~LambdaExpr() override;
};

// ----------------------------------------------------------------- statements

enum class StmtKind { VarDecl, Assign, Return, Expr, Block, If, Iterate, Loop, While, Delete, Lock, Switch, Break, Continue };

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
// In "x op= v", the value is "<x> op v": this node stands for x's current value. IrGen works out x's
// address once, loads it here, and stores the result back, so x's calls and checks run once.
struct CompoundTargetExpr : Expr {
    explicit CompoundTargetExpr(SourceLoc l) : Expr(ExprKind::CompoundTarget, l) {}
};

struct AssignStmt : Stmt {
    ExprPtr target;
    ExprPtr value;
    bool isBind = false;
    std::string compound; // "+=" etc. when written as a compound assignment: value is a BinaryExpr whose
                          // left side is a CompoundTargetExpr
    AssignStmt(SourceLoc l, ExprPtr t, ExprPtr v)
        : Stmt(StmtKind::Assign, l), target(std::move(t)), value(std::move(v)) {}
};

struct ReturnStmt : Stmt {
    ExprPtr value; // may be null
    ReturnStmt(SourceLoc l, ExprPtr v) : Stmt(StmtKind::Return, l), value(std::move(v)) {}
};

// delete r; (a reference variable or field) or delete p; (a pointer): frees an object made with new, and empties r.
struct DeleteStmt : Stmt {
    ExprPtr target;
    DeleteStmt(SourceLoc l, ExprPtr t) : Stmt(StmtKind::Delete, l), target(std::move(t)) {}
};

struct ExprStmt : Stmt {
    ExprPtr expr;
    ExprStmt(SourceLoc l, ExprPtr e) : Stmt(StmtKind::Expr, l), expr(std::move(e)) {}
};

struct BlockStmt : Stmt {
    std::vector<StmtPtr> stmts;
    explicit BlockStmt(SourceLoc l) : Stmt(StmtKind::Block, l) {}
};

// if (c1) { } elif (c2) { } else { };   -- elif and else are optional
struct IfStmt : Stmt {
    struct Branch {
        ExprPtr cond;
        std::unique_ptr<BlockStmt> body;
    };
    std::vector<Branch> branches;          // the if, then each elif
    std::unique_ptr<BlockStmt> elseBody;   // may be null
    explicit IfStmt(SourceLoc l) : Stmt(StmtKind::If, l) {}
};

// iterate<index, item> arr { ... };    item is a copy of each element
// iterate<index, item&> arr { ... };   item refers to each element
// The names are the user's own: the first is always the index (i32, 0..size-1), the second the item.
// iterate arr fn;                      calls fn(index, item) for each element
struct IterateStmt : Stmt {
    std::string indexName, itemName;
    SourceLoc indexLoc, itemLoc;
    bool itemIsRef = false;
    ExprPtr array; // a static or dynamic array that can be addressed (a variable, field, element or reference)
    std::unique_ptr<BlockStmt> body;
    // "iterate arr fn;" calls the function value fn(index, item) for each element. Sema checks fn's
    // signature, then turns it into the block form, with a body that makes that call.
    ExprPtr callback;
    VarSymbol indexSym, itemSym; // set by Sema
    explicit IterateStmt(SourceLoc l) : Stmt(StmtKind::Iterate, l) {}
};

// countup<index> first..last step n { ... };    -- index = first, first+n, ... while <= last; n > 0, default 1
// countdown<index> first..last step n { ... };  -- index = first, first+n, ... while >= last; n < 0, default -1
struct LoopStmt : Stmt {
    bool down = false;         // countdown
    bool hasIndexType = false; // countup<u8 i>: the index's type is given
    TypeRef indexType;
    std::string indexName;
    SourceLoc indexLoc;
    ExprPtr first, last, step; // step may be null
    std::unique_ptr<BlockStmt> body;
    VarSymbol indexSym;        // set by Sema; its type is indexType, or the bounds' integer type
    // Sema proved a constant step has the right sign. For countdown, Sema replaces a constant step with
    // its size (step -2 becomes 2); a variable step stays negative and IrGen negates it after checking it.
    bool stepChecked = false;
    explicit LoopStmt(SourceLoc l) : Stmt(StmtKind::Loop, l) {}
};

// while (cond) { ... };   -- tests cond before every pass
// lock (m) { ... }; locks mutex m, runs the block, and unlocks m however the block ends (return included).
struct LockStmt : Stmt {
    ExprPtr mutex;
    std::unique_ptr<BlockStmt> body;
    explicit LockStmt(SourceLoc l) : Stmt(StmtKind::Lock, l) {}
};

struct WhileStmt : Stmt {
    ExprPtr cond;
    std::unique_ptr<BlockStmt> body;
    explicit WhileStmt(SourceLoc l) : Stmt(StmtKind::While, l) {}
};

// switch (value) { case a: ... case b, c: ... default: ... };
// value is an integer, an enum or a string; each case value is a constant of its type (a literal or an enum
// value; a string literal for a string). A case ends where the next one starts: there's no fall-through.
// Labels with nothing between them share the body that follows (case a: case b: ...), as in C.
// break; leaves the switch, or the innermost loop when outside a switch.
struct SwitchStmt : Stmt {
    struct Case {
        SourceLoc loc;
        std::vector<ExprPtr> values;      // empty for default (unless "case a: default:")
        bool isDefault = false;
        std::unique_ptr<BlockStmt> body;
        std::vector<int64_t> consts;      // set by Sema: each value, for an integer or enum switch
    };
    ExprPtr value;
    std::vector<Case> cases;
    explicit SwitchStmt(SourceLoc l) : Stmt(StmtKind::Switch, l) {}
};

// break; leaves the innermost switch, while, countup, countdown or iterate.
// continue; (isContinue) goes on to the innermost loop's next pass; a switch in between is left.
struct BreakStmt : Stmt {
    explicit BreakStmt(SourceLoc l, bool cont = false) : Stmt(cont ? StmtKind::Continue : StmtKind::Break, l) {}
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
    bool mainTakesArgs = false;
    // From an imported file: every file that imports it gets its own copy, so it's emitted linkonce_odr in a
    // COMDAT and the linker keeps one.
    bool imported = false;
    bool isRuntime = false;          // declared automatically: a vizrt function
    StructDecl* owner = nullptr;     // set for methods
    bool isOperator = false;         // RET operator+(A a, B b) { ... };  name is "operator+"
    bool isLambda = false;           // takes the capture block as its first parameter, %env
    std::string irName;              // "@name" or "@Struct_method"
};

struct FieldDecl {
    TypeRef type;
    std::string name;
    SourceLoc loc;
    ExprPtr init; // optional constant default value
};

struct StructDecl {
    bool builtin = false; // reflect_type and reflect_member: made by the compiler, read-only
    // union Name { ... };  every field starts at offset 0 and the size is the largest field's. A union holds
    // plain data only (nothing that owns memory), since nothing records which field is in use.
    bool isUnion = false;
    // interface Name { RET method(params); ... };  method signatures only (no fields, no bodies). Its type is an
    // interface value: 16 bytes, the object's address and the vtable's (see IrGen::emitVTables).
    bool isInterface = false;
    std::vector<TypeRef> implements;      // struct Circle : Shape, Named { ... };  as written
    std::vector<StructDecl*> interfaces;  // the same, resolved by Sema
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

// "function i32 Callback(i32);" declares a function type. A value of the type is 32 bytes:
//   captures of up to 15 bytes: bytes 0..14 hold them and byte 15 is 0xff
//   more than 15 bytes:         bytes 0..7 point to a heap block holding them, 8..15 are its size
//   bytes 16..23: the manage function (copies or frees captures that own memory), bytes 24..31: the function to call (the action)
struct FuncTypeDecl {
    std::string name;
    SourceLoc loc;
    FuncDecl sig; // return type and parameters; parameter names are optional
    Type type;
};

// enum MyEnum { a, b, c = b };  Entries count up from 0 (or from the value before); "= value" sets one,
// using literals and earlier entries. Stored as 4 bytes.
struct EnumEntry {
    std::string name;
    SourceLoc loc;
    ExprPtr init; // may be null
    int64_t value = 0; // set by Sema
};

struct EnumDecl {
    std::string name;
    SourceLoc loc;
    // enum Name : u8 { ... }: the integer type its values are stored as; empty means i32.
    std::string underlying;
    SourceLoc underlyingLoc;
    std::vector<EnumEntry> entries;
    int64_t maxValue = 0; // set by Sema
    Type type;
    const EnumEntry* find(const std::string& n) const {
        for (auto& e : entries)
            if (e.name == n) return &e;
        return nullptr;
    }
};

// typedef Name : Base; at the top level: a new type that works like Base (an integer, float or rawptr type) but
// doesn't mix with it, or with other typedefs, without a cast.
struct TypedefDecl {
    std::string name;
    SourceLoc loc;
    TypeRef base;
    Type type; // set by Sema
};

struct GlobalVarDecl {
    TypeRef type;
    std::string name;
    SourceLoc loc;
    bool imported = false; // from an imported file: emitted linkonce_odr, so importers share one
    ExprPtr init;
    bool initIsBind = false; // written with ':='
    VarSymbol sym;
};

struct Module {
    // import "file.vc"; at the top level: the files whose declarations this one uses (see main.cpp).
    struct Import {
        std::string path;
        SourceLoc loc;
    };
    std::vector<Import> imports;
    std::vector<std::unique_ptr<StructDecl>> structs;
    std::vector<std::unique_ptr<StructDecl>> interfaces; // interface Name { ... };  (isInterface)
    // The vtables the file uses, one per (struct, interface) pair a struct was converted with, in the order met.
    std::vector<std::pair<const StructDecl*, const StructDecl*>> vtables;
    std::vector<std::unique_ptr<FuncTypeDecl>> funcTypes;
    // Function types the compiler makes for a lambda passed straight to a.sort(); not reflected.
    std::vector<std::unique_ptr<FuncTypeDecl>> hiddenFuncTypes;
    std::vector<std::unique_ptr<EnumDecl>> enums;
    std::vector<std::unique_ptr<TypedefDecl>> typedefs;
    // Reflection: the built-in ReflectionType enum and reflect_type / reflect_member structs, made by Sema.
    std::vector<std::unique_ptr<StructDecl>> builtinStructs;
    std::vector<std::unique_ptr<EnumDecl>> builtinEnums;
    // The implicit 'globals' struct (made by Sema the first time it's used): a reference field for each global
    // the file knows, and the file's functions as its methods in reflection. globalsVars are the globals in field order.
    StructDecl* globalsStruct = nullptr;
    std::vector<const GlobalVarDecl*> globalsVars;
    bool usesHeatMap = false; // heat_map appears
    bool usesProfileMap = false; // profile_map appears
    bool usesCallMap = false;    // call_map appears
    bool usesSpikeMap = false;   // spike_map appears
    // file_open_mode, file_seek_mode, file_error_code and dir_entry_type, used by the filesystem functions.
    // Like any enum, they get reflection data only when a program uses it (printing one by name, .reflect).
    std::vector<std::unique_ptr<EnumDecl>> systemEnums;
    bool usesReflection = false;
    std::vector<const Type*> reflectTypes; // every known type, in id order (filled when usesReflection)
    std::vector<std::unique_ptr<GlobalVarDecl>> globals;
    std::vector<std::unique_ptr<FuncDecl>> funcs;
    std::vector<LambdaExpr*> lambdas; // filled in by Sema; owned by the expressions
    std::vector<StringLitExpr*> strings; // filled in by Sema
    bool usesStrings = false;
    bool usesNew = false; // new or delete appear, so the runtime's vizc_new / vizc_delete are declared
    bool usesTypedNew = false; // new(type) appears, so the runtime's vizc_new_typed is declared
    bool usesPointerMethods = false; // p.member(i) or p.item(i) appear, so vizc_ptr_member / vizc_ptr_item are declared
    bool usesThreads = false; // the words thread, thread_context or thread_function appear (set by the parser)
    bool usesSync = false;    // threads, mutexes, semaphores or atomics are used, so their runtime functions are declared
    bool usesArrays = false;
};

inline LambdaExpr::LambdaExpr(SourceLoc l) : Expr(ExprKind::Lambda, l) {}
inline LambdaExpr::~LambdaExpr() = default;

} // namespace viz
