#pragma once
#include <cstdint>
#include <string>

namespace viz {

struct StructDecl;
struct FuncTypeDecl;

enum class TypeKind { Void, I8, U8, I16, U16, I32, U32, I64, U64, F32, F64, Struct, Function };

// Built-in types are singletons; struct and function types are owned by their declarations,
// so types compare by pointer.
struct Type {
    TypeKind kind;
    std::string name;     // VIZC spelling, e.g. "u8" or "MyStruct"
    std::string llvmName; // LLVM IR spelling, e.g. "i8" or "%MyStruct"
    unsigned bits = 0;
    unsigned align = 0;   // bytes; 0 lets LLVM pick (structs)
    bool isSigned = false;
    StructDecl* structDecl = nullptr;
    FuncTypeDecl* funcDecl = nullptr; // for function types: "function i32 Callback(i32);"

    bool isVoid() const { return kind == TypeKind::Void; }
    bool isInteger() const { return kind >= TypeKind::I8 && kind <= TypeKind::U64; }
    bool isFloat() const { return kind == TypeKind::F32 || kind == TypeKind::F64; }
    bool isNumeric() const { return isInteger() || isFloat(); }
    bool isStruct() const { return kind == TypeKind::Struct; }
    bool isFunction() const { return kind == TypeKind::Function; }

    static const Type* voidTy();
    static const Type* i8();
    static const Type* u8();
    static const Type* i16();
    static const Type* u16();
    static const Type* i32();
    static const Type* u32();
    static const Type* i64();
    static const Type* u64();
    static const Type* f32();
    static const Type* f64();
    // The built-in numeric type spelled `name` ("u16", "f32", ...), or null.
    static const Type* numeric(const std::string& name);
};

// True if every value of type `from` converts to `to` exactly:
//   integers widen to a larger integer of the same signedness, and unsigned widens to a larger signed type;
//   integers convert to a float whose mantissa holds them (f32: up to 16 bits, f64: up to 32 bits);
//   f32 widens to f64.
bool isWidening(const Type* from, const Type* to);

// The smallest type that both operands of a binary operator widen to, or null if there is none
// (e.g. i64 and u64, or u64 and f64).
const Type* commonType(const Type* a, const Type* b);

// Range of an integer type, as int64 (lo) and uint64 (hi).
int64_t intMin(const Type* t);
uint64_t intMax(const Type* t);

// Size and alignment in bytes, laid out like C (and like LLVM's x86-64 data layout).
unsigned typeSize(const Type* t);
unsigned typeAlign(const Type* t);

} // namespace viz
