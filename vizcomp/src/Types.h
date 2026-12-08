#pragma once
#include <string>

namespace viz {

struct StructDecl;
struct FuncTypeDecl;

enum class TypeKind { Void, U8, I32, F64, Struct, Function };

// Built-in types are singletons; struct and function types are owned by their declarations,
// so types compare by pointer.
struct Type {
    TypeKind kind;
    std::string name;     // VIZC spelling, e.g. "u8" or "MyStruct"
    std::string llvmName; // LLVM IR spelling, e.g. "i8" or "%MyStruct"
    unsigned bits = 0;
    unsigned align = 0;   // bytes; 0 lets LLVM pick (structs)
    bool isSigned = false;
    int rank = 0;         // usual arithmetic conversions: u8 < i32 < f64
    StructDecl* structDecl = nullptr;
    FuncTypeDecl* funcDecl = nullptr; // for function types: "function i32 Callback(i32);"

    bool isVoid() const { return kind == TypeKind::Void; }
    bool isInteger() const { return kind == TypeKind::U8 || kind == TypeKind::I32; }
    bool isFloat() const { return kind == TypeKind::F64; }
    bool isNumeric() const { return isInteger() || isFloat(); }
    bool isStruct() const { return kind == TypeKind::Struct; }
    bool isFunction() const { return kind == TypeKind::Function; }

    static const Type* voidTy();
    static const Type* u8();
    static const Type* i32();
    static const Type* f64();
};

// True if a value of type `from` converts to `to` without loss.
bool isWidening(const Type* from, const Type* to);

// Size and alignment in bytes, laid out like C (and like LLVM's x86-64 data layout).
unsigned typeSize(const Type* t);
unsigned typeAlign(const Type* t);

} // namespace viz
