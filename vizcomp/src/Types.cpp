#include "Types.h"
#include "Ast.h"
#include <algorithm>
#include <map>
#include <memory>
#include <tuple>

namespace viz {

bool gC64 = false;
bool gAmiga = false;
static unsigned refSize() { return gC64 ? 2 : gAmiga ? 4 : 8; } // a reference (a pointer) in bytes

const Type* Type::voidTy() {
    static const Type t{TypeKind::Void, "void", "void", 0, 1, false};
    return &t;
}
#define VIZ_NUMERIC(fn, kind, name, llvm, bits, align, isSigned)       \
    const Type* Type::fn() {                                           \
        static const Type t{TypeKind::kind, name, llvm, bits, align, isSigned}; \
        return &t;                                                     \
    }
VIZ_NUMERIC(i8, I8, "i8", "i8", 8, 1, true)
VIZ_NUMERIC(u8, U8, "u8", "i8", 8, 1, false)
VIZ_NUMERIC(i16, I16, "i16", "i16", 16, 2, true)
VIZ_NUMERIC(u16, U16, "u16", "i16", 16, 2, false)
VIZ_NUMERIC(i32, I32, "i32", "i32", 32, 4, true)
VIZ_NUMERIC(u32, U32, "u32", "i32", 32, 4, false)
VIZ_NUMERIC(i64, I64, "i64", "i64", 64, 8, true)
VIZ_NUMERIC(u64, U64, "u64", "i64", 64, 8, false)
VIZ_NUMERIC(f32, F32, "f32", "float", 32, 4, true)
VIZ_NUMERIC(f64, F64, "f64", "double", 64, 8, true)
#undef VIZ_NUMERIC

const Type* Type::boolean() {
    static const Type t{TypeKind::Bool, "bool", "i1", 1, 1, false};
    return &t;
}

const Type* Type::array(const Type* elem, uint64_t count, bool dynamic) {
    static std::map<std::tuple<const Type*, uint64_t, bool>, std::unique_ptr<Type>> interned;
    auto& slot = interned[{elem, dynamic ? 0 : count, dynamic}];
    if (!slot) {
        slot = std::make_unique<Type>();
        slot->elem = elem;
        if (dynamic) {
            slot->kind = TypeKind::DynArray;
            slot->name = "array<" + elem->name + ">";
            slot->llvmName = "%vizc.arr";
            slot->align = 8;
        } else {
            slot->kind = TypeKind::Array;
            slot->count = count;
            slot->name = "array<" + elem->name + "," + std::to_string(count) + ">";
            slot->llvmName = "[" + std::to_string(count) + " x " + elem->llvmName + "]";
        }
    }
    return slot.get();
}

const Type* Type::hashtable(const Type* elem, bool refs) {
    static std::map<std::pair<const Type*, bool>, std::unique_ptr<Type>> interned;
    auto& slot = interned[{elem, refs}];
    if (!slot) {
        slot = std::make_unique<Type>();
        slot->kind = TypeKind::HashTable;
        slot->elem = elem;
        slot->elemIsRef = refs;
        slot->name = "hashtable<" + elem->name + (refs ? "&>" : ">");
        slot->llvmName = "%vizc.arr"; // the same 16-byte header as a dynamic array
        slot->align = 8;
    }
    return slot.get();
}

bool needsDrop(const Type* t) {
    if (t->ownsHeap() || t->kind == TypeKind::Thread) return true; // a thread is joined and freed
    if (t->kind == TypeKind::LockGuard) return true;               // unlocks its mutex
    if (t->isArray()) return needsDrop(t->elem);
    if (t->isStruct()) {
        for (auto& f : t->structDecl->fields)
            if (!f.type.isRef && f.type.type && needsDrop(f.type.type)) return true;
    }
    return false;
}

bool noCopy(const Type* t) {
    if (t->isSync()) return true;
    if (t->isArray()) return noCopy(t->elem);
    if (t->isStruct())
        for (auto& f : t->structDecl->fields)
            if (!f.type.isRef && f.type.type && noCopy(f.type.type)) return true;
    return false;
}

const Type* Type::atomic(const Type* elem) {
    static std::map<const Type*, std::unique_ptr<Type>> interned;
    auto& slot = interned[elem];
    if (!slot) {
        slot = std::make_unique<Type>();
        slot->kind = TypeKind::Atomic;
        slot->elem = elem;
        slot->name = "atomic<" + elem->name + ">";
        slot->llvmName = elem->isBool() ? "i8" : elem->llvmName; // a bool is a byte in memory
        slot->bits = elem->isBool() ? 8 : elem->bits;
        slot->align = slot->bits / 8;
    }
    return slot.get();
}

const Type* Type::atomicFlag() {
    static const Type t{TypeKind::AtomicFlag, "atomic_flag", "i8", 8, 1, false};
    return &t;
}

const Type* Type::mutex() {
    static const Type t{TypeKind::Mutex, "mutex", "%vizc.mutex", 128, 8, false};
    return &t;
}

const Type* Type::semaphore() {
    static const Type t{TypeKind::Semaphore, "semaphore", "%vizc.sem", 192, 8, false};
    return &t;
}

const Type* Type::thread() {
    static const Type t{TypeKind::Thread, "thread", "ptr", 64, 8, false};
    return &t;
}

const Type* Type::lockGuard() {
    static const Type t{TypeKind::LockGuard, "lock", "ptr", 64, 8, false};
    return &t;
}

const Type* Type::pointer() {
    static const Type t{TypeKind::Pointer, "pointer", "%vizc.ptr", 128, 8, false};
    return &t;
}

const Type* Type::file() {
    static const Type t{TypeKind::File, "file", "ptr", 64, 8, false};
    return &t;
}

const Type* Type::dir() {
    static const Type t{TypeKind::Dir, "dir", "ptr", 64, 8, false};
    return &t;
}

const Type* Type::rawptr() {
    static const Type t{TypeKind::RawPtr, "rawptr", "ptr", 64, 8, false};
    return &t;
}

const Type* Type::string() {
    static const Type t = [] {
        Type s{TypeKind::String, "string", "%vizc.arr", 128, 8, false};
        s.elem = u8(); // laid out exactly like array<u8>
        return s;
    }();
    return &t;
}

static const Type* const kNumeric[] = {Type::i8(),  Type::u8(),  Type::i16(), Type::u16(), Type::i32(),
                                       Type::u32(), Type::i64(), Type::u64(), Type::f32(), Type::f64()};

const Type* Type::numeric(const std::string& name) {
    for (const Type* t : kNumeric)
        if (t->name == name) return t;
    return nullptr;
}

bool isWidening(const Type* from, const Type* to) {
    if (from == to) return true;
    if (!from->isNumeric() || !to->isNumeric()) return false;
    if (from->isFloat()) return to->isFloat() && to->bits > from->bits; // f32 -> f64
    if (to->isFloat()) return from->bits <= (to->bits == 32 ? 16u : 32u); // fits the mantissa (24 / 53 bits)
    if (from->isSigned) return to->isSigned && to->bits > from->bits;
    return to->bits > from->bits; // unsigned -> larger unsigned or larger signed
}

const Type* commonType(const Type* a, const Type* b) {
    if (isWidening(b, a)) return a;
    if (isWidening(a, b)) return b;
    // Smallest type both widen to, e.g. i8 + u8 -> i16, i32 + u32 -> i64, i32 + f32 -> f64.
    for (const Type* t : kNumeric)
        if (isWidening(a, t) && isWidening(b, t)) return t;
    return nullptr;
}

int64_t intMin(const Type* t) { return t->isSigned ? -(int64_t)((t->bits == 64) ? (1ull << 63) - 1 : (1ull << (t->bits - 1)) - 1) - 1 : 0; }
uint64_t intMax(const Type* t) {
    if (t->isSigned) return (1ull << (t->bits - 1)) - 1;
    return t->bits == 64 ? ~0ull : (1ull << t->bits) - 1;
}

static unsigned naturalAlign(const Type* t);
unsigned typeAlign(const Type* t) {
    if (gC64) return 1; // the 6502 reads bytes, so llvm-mos aligns nothing
    return gAmiga ? std::min(naturalAlign(t), 2u) : naturalAlign(t); // a 68000 reads words
}
static unsigned refAlign() { return gC64 ? 1 : gAmiga ? 2 : 8; }
static unsigned naturalAlign(const Type* t) {
    switch (t->kind) {
    case TypeKind::Struct: {
        unsigned a = 1;
        for (auto& f : t->structDecl->fields) a = std::max(a, f.type.isRef ? 8u : typeAlign(f.type.type));
        return a;
    }
    case TypeKind::Function: return 8;
    case TypeKind::String: return 8;
    case TypeKind::DynArray: return 8;
    case TypeKind::HashTable: return 8;
    case TypeKind::Pointer: return 8;
    case TypeKind::Interface: return 8;
    case TypeKind::Array: return typeAlign(t->elem);
    default: return t->align ? t->align : 1;
    }
}

unsigned fieldOffset(const Type* t, size_t index) {
    if (t->structDecl->isUnion) return 0; // every field of a union starts at its beginning
    unsigned off = 0;
    auto& fields = t->structDecl->fields;
    for (size_t i = 0; i < fields.size(); ++i) {
        auto& f = fields[i];
        unsigned a = f.type.isRef ? refAlign() : typeAlign(f.type.type);
        off = (off + a - 1) / a * a;
        if (i == index) return off;
        off += f.type.isRef ? refSize() : typeSize(f.type.type);
    }
    return off;
}

unsigned typeSize(const Type* t) {
    switch (t->kind) {
    case TypeKind::Void: return 0;
    case TypeKind::Struct: {
        unsigned off = 0;
        for (auto& f : t->structDecl->fields) {
            unsigned a = f.type.isRef ? refAlign() : typeAlign(f.type.type);
            unsigned size = f.type.isRef ? refSize() : typeSize(f.type.type); // a reference is a pointer
            if (t->structDecl->isUnion) off = std::max(off, size);     // a union: its largest field
            else off = (off + a - 1) / a * a + size;
        }
        unsigned a = typeAlign(t);
        return (off + a - 1) / a * a;
    }
    case TypeKind::Function: return gAmiga ? 24 : 32;
    case TypeKind::String: return 8 + refSize();
    case TypeKind::DynArray: return 8 + refSize();
    case TypeKind::RawPtr: return refSize();
    case TypeKind::HashTable: return 8 + refSize();
    case TypeKind::Mutex: return 8 + refSize();
    case TypeKind::Semaphore: return 8 + 2 * refSize();
    case TypeKind::Thread: case TypeKind::LockGuard: return refSize();
    case TypeKind::File: case TypeKind::Dir: return refSize();
    case TypeKind::Pointer: return 2 * refSize();
    case TypeKind::Interface: return 2 * refSize();
    case TypeKind::Array: return static_cast<unsigned>(t->count * typeSize(t->elem));
    case TypeKind::Bool: return 1;
    default: return t->bits / 8;
    }
}

} // namespace viz
