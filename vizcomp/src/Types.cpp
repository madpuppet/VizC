#include "Types.h"
#include "Ast.h"
#include <algorithm>

namespace viz {

const Type* Type::voidTy() {
    static const Type t{TypeKind::Void, "void", "void", 0, 1, false, 0};
    return &t;
}
const Type* Type::u8() {
    static const Type t{TypeKind::U8, "u8", "i8", 8, 1, false, 1};
    return &t;
}
const Type* Type::i32() {
    static const Type t{TypeKind::I32, "i32", "i32", 32, 4, true, 2};
    return &t;
}
const Type* Type::f64() {
    static const Type t{TypeKind::F64, "f64", "double", 64, 8, true, 3};
    return &t;
}

bool isWidening(const Type* from, const Type* to) {
    if (from == to) return true;
    if (!from->isNumeric() || !to->isNumeric()) return false;
    // u8 -> i32, u8 -> f64 and i32 -> f64 are all exact.
    return from->rank < to->rank;
}

unsigned typeAlign(const Type* t) {
    switch (t->kind) {
    case TypeKind::Struct: {
        unsigned a = 1;
        for (auto& f : t->structDecl->fields) a = std::max(a, typeAlign(f.type.type));
        return a;
    }
    case TypeKind::Function: return 8;
    default: return t->align ? t->align : 1;
    }
}

unsigned typeSize(const Type* t) {
    switch (t->kind) {
    case TypeKind::Void: return 0;
    case TypeKind::Struct: {
        unsigned off = 0;
        for (auto& f : t->structDecl->fields) {
            unsigned a = typeAlign(f.type.type);
            off = (off + a - 1) / a * a + typeSize(f.type.type);
        }
        unsigned a = typeAlign(t);
        return (off + a - 1) / a * a;
    }
    case TypeKind::Function: return 32;
    default: return t->bits / 8;
    }
}

} // namespace viz
