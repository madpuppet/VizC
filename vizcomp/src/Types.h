#pragma once
#include <string>

namespace viz {

struct StructDecl;

enum class TypeKind { Void, U8, I32, F64, Struct };

// Built-in types are singletons and struct types are owned by their StructDecl,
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

    bool isVoid() const { return kind == TypeKind::Void; }
    bool isInteger() const { return kind == TypeKind::U8 || kind == TypeKind::I32; }
    bool isFloat() const { return kind == TypeKind::F64; }
    bool isNumeric() const { return isInteger() || isFloat(); }
    bool isStruct() const { return kind == TypeKind::Struct; }

    static const Type* voidTy();
    static const Type* u8();
    static const Type* i32();
    static const Type* f64();
};

// True if a value of type `from` converts to `to` without loss.
bool isWidening(const Type* from, const Type* to);

} // namespace viz
