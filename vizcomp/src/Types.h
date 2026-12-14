#pragma once
#include <cstdint>
#include <string>

namespace viz {

struct StructDecl;
struct FuncTypeDecl;
struct EnumDecl;

// --target c64: 16-bit pointers, nothing aligned, and no heap, threads or reflection (EXPERIMENTAL).
// Set once, before anything is parsed.
extern bool gC64;
extern bool gAmiga; // 32-bit pointers, big endian, and nothing aligned to more than 2 bytes

enum class TypeKind { Void, I8, U8, I16, U16, I32, U32, I64, U64, F32, F64, Bool, String, Array, DynArray, Struct, Function, Enum, HashTable, Pointer, File, Dir, RawPtr,
                      Atomic, AtomicFlag, Mutex, Semaphore, Thread, LockGuard, Interface };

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
    EnumDecl* enumDecl = nullptr;     // for enums: stored as a 4-byte integer (llvm i32)
    FuncTypeDecl* funcDecl = nullptr; // for function types: "function i32 Callback(i32);"
    const Type* elem = nullptr;       // arrays: the element type; enums: the integer type they're stored as
    uint64_t count = 0;               // static arrays: the number of elements
    bool elemIsRef = false;           // hashtable<T&>: the items are references
    // typedef Name : Base; a distinct type with Base's kind, size and C convention (this is Base).
    const Type* typedefBase = nullptr;

    bool isVoid() const { return kind == TypeKind::Void; }
    bool isInteger() const { return kind >= TypeKind::I8 && kind <= TypeKind::U64; }
    bool isFloat() const { return kind == TypeKind::F32 || kind == TypeKind::F64; }
    bool isNumeric() const { return isInteger() || isFloat(); }
    bool isStruct() const { return kind == TypeKind::Struct; }
    bool isFunction() const { return kind == TypeKind::Function; }
    bool isEnum() const { return kind == TypeKind::Enum; }
    bool isString() const { return kind == TypeKind::String; }
    bool isBool() const { return kind == TypeKind::Bool; }
    bool isArray() const { return kind == TypeKind::Array; }       // array<T,N>: N packed T
    bool isDynArray() const { return kind == TypeKind::DynArray; } // array<T>: size, capacity, data pointer
    // array<T> or string (an array<u8> with extra methods): both have the array methods and indexing.
    bool isGrowable() const { return kind == TypeKind::DynArray || kind == TypeKind::String; }
    bool isHashTable() const { return kind == TypeKind::HashTable; } // hashtable<T>: size, capacity, slots
    bool isPointer() const { return kind == TypeKind::Pointer; }
    // An interface value (interface Shape { ... }; then Shape s := circle;): 16 bytes, the object's address (0 when
    // empty) and the address of the vtable for the object's struct (whose first word is that struct's reflect_type).
    // structDecl is the interface's declaration.
    bool isInterface() const { return kind == TypeKind::Interface; }
    // file and dir: the platform's native handle (on Windows a HANDLE), empty (null) until opened.
    bool isFile() const { return kind == TypeKind::File; }
    bool isHandle() const { return kind == TypeKind::File || kind == TypeKind::Dir; }
    // rawptr: a plain 8-byte C pointer (void*), for passing pointers to and from extern functions.
    bool isRawPtr() const { return kind == TypeKind::RawPtr; }
    // Threads and synchronisation: atomic<T>, atomic_flag, mutex, semaphore and thread. They're shared between
    // threads by address, so they can't be copied: use them in place or by reference.
    bool isSync() const { return kind >= TypeKind::Atomic && kind <= TypeKind::Thread; }
    bool isAtomic() const { return kind == TypeKind::Atomic; }
    // Holds a heap buffer that copies duplicate and scope exit frees.
    bool ownsHeap() const {
        return kind == TypeKind::String || kind == TypeKind::DynArray || kind == TypeKind::Function ||
               kind == TypeKind::HashTable;
    }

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
    // An array<u8> with extra methods: 16 bytes, the size (bytes), the capacity, a pointer to the buffer.
    // Its own type (not array<u8>), with elem u8 so the array code can use it.
    static const Type* string();
    // array<elem,count>, or array<elem> when dynamic. Types are interned, so equal arrays compare by pointer.
    static const Type* array(const Type* elem, uint64_t count, bool dynamic);
    // hashtable<elem> or hashtable<elem&>; interned like arrays.
    static const Type* hashtable(const Type* elem, bool refs);
    static const Type* boolean();
    // "pointer": 16 bytes, bytes 0..7 the address of the object it points at (0 when empty), 8..15 the
    // address of that object's reflect_type.
    static const Type* pointer();
    static const Type* file(); // an open file: the platform's handle, copied like a number, closed with file_close
    static const Type* dir();  // a folder being listed: dir_open, dir_get_next, dir_close
    // "rawptr": 8 bytes, any C pointer. VIZC code can't read through it; it's passed to and from extern functions.
    static const Type* rawptr();
    static const Type* atomic(const Type* elem); // atomic<T>: T's size, interned
    static const Type* atomicFlag();             // 1 byte, for test-and-set spinlocks
    static const Type* mutex();                  // recursive: an SRWLOCK, the owner's thread index + 1, the count
    static const Type* semaphore();              // a lock, a condition variable, the count and the maximum
    static const Type* thread();                 // the runtime's record of a started thread, or null
    static const Type* lockGuard();              // internal: a lock (m) { } statement's mutex, unlocked on exit
    // The built-in numeric type spelled `name` ("u16", "f32", ...), or null.
    static const Type* numeric(const std::string& name);
};

// True if a value of type t owns heap memory, directly or in a field or element: copying it must
// duplicate that memory (clone) and discarding it must free it (drop).
bool needsDrop(const Type* t);

// True if t is, or holds (in a field or element), a type that can't be copied: atomics, mutexes, semaphores, threads.
bool noCopy(const Type* t);

// VIZC has no implicit conversions; these are only used to type arithmetic on literals alone (1 + 2.5 is f64).
// True if every value of type `from` converts to `to` exactly.
bool isWidening(const Type* from, const Type* to);

// The smallest type that both widen to, or null if there is none.
const Type* commonType(const Type* a, const Type* b);

// Range of an integer type, as int64 (lo) and uint64 (hi).
int64_t intMin(const Type* t);
uint64_t intMax(const Type* t);

// Size and alignment in bytes, laid out like C (and like LLVM's x86-64 data layout).
unsigned typeSize(const Type* t);
unsigned typeAlign(const Type* t);
// Byte offset of a struct's field `index`.
unsigned fieldOffset(const Type* t, size_t index);

} // namespace viz
