/*
 * vizrt: the VIZC runtime.
 *
 * VIZC programs never link the C runtime. This file gives them output and exit straight
 * from kernel32, supplies the helpers that LLVM-generated code expects to find
 * (memcpy, memmove, memset, memcmp, __chkstk, _fltused), and manages function values
 * (lambdas): their heap blocks, copies and releases.
 *
 * vizcomp compiles it with clang -ffreestanding into every exe. It is plain C with no
 * #includes; the few Win32 functions it needs are declared below.
 */

typedef signed char i8;
typedef unsigned char u8;
typedef short i16;
typedef unsigned short u16;
typedef int i32;
typedef unsigned int u32;
typedef long long i64;
typedef unsigned long long u64;
typedef unsigned long long usize;

/* ------------------------------------------------------------------- kernel32 */

typedef void* HANDLE;
#define STD_OUTPUT_HANDLE ((u32)-11)
__declspec(dllimport) HANDLE __stdcall GetStdHandle(u32 nStdHandle);
__declspec(dllimport) int __stdcall WriteFile(HANDLE h, const void* buf, u32 len, u32* written, void* overlapped);
__declspec(dllimport) __declspec(noreturn) void __stdcall ExitProcess(u32 code);
__declspec(dllimport) HANDLE __stdcall GetProcessHeap(void);
__declspec(dllimport) void* __stdcall HeapAlloc(HANDLE heap, u32 flags, usize bytes);
__declspec(dllimport) int __stdcall HeapFree(HANDLE heap, u32 flags, void* mem);

static void rt_write(const char* buf, usize len) {
    static HANDLE out;
    if (!out) out = GetStdHandle(STD_OUTPUT_HANDLE);
    u32 written = 0;
    WriteFile(out, buf, (u32)len, &written, 0);
}

/* ------------------------------------------- helpers LLVM-generated code expects */

/* The compiler must not turn these loops back into calls to themselves. */
#define RT_NO_BUILTIN __attribute__((no_builtin))

RT_NO_BUILTIN void* memcpy(void* dst, const void* src, usize n) {
    u8* d = (u8*)dst;
    const u8* s = (const u8*)src;
    while (n--) *d++ = *s++;
    return dst;
}

RT_NO_BUILTIN void* memmove(void* dst, const void* src, usize n) {
    u8* d = (u8*)dst;
    const u8* s = (const u8*)src;
    if (d < s) {
        while (n--) *d++ = *s++;
    } else {
        d += n;
        s += n;
        while (n--) *--d = *--s;
    }
    return dst;
}

RT_NO_BUILTIN void* memset(void* dst, int c, usize n) {
    u8* d = (u8*)dst;
    while (n--) *d++ = (u8)c;
    return dst;
}

RT_NO_BUILTIN int memcmp(const void* a, const void* b, usize n) {
    const u8* x = (const u8*)a;
    const u8* y = (const u8*)b;
    for (; n; --n, ++x, ++y)
        if (*x != *y) return *x < *y ? -1 : 1;
    return 0;
}

/* Referenced by any object that uses floating point. */
int _fltused = 0;

/*
 * Stack probe: called by functions with more than 4 KB of locals, with the frame size in RAX.
 * Touches each 4 KB page from the current stack pointer down so the guard page grows the
 * stack in order. Like MSVC's __chkstk on x64 it does not move RSP, and it preserves every
 * register.
 */
__attribute__((naked)) void __chkstk(void) {
    __asm__ volatile(
        "pushq %rcx\n\t"
        "pushq %rax\n\t"
        "cmpq  $0x1000, %rax\n\t"
        "leaq  24(%rsp), %rcx\n\t"
        "jb    2f\n"
        "1:\n\t"
        "subq  $0x1000, %rcx\n\t"
        "testq %rcx, (%rcx)\n\t"
        "subq  $0x1000, %rax\n\t"
        "cmpq  $0x1000, %rax\n\t"
        "ja    1b\n"
        "2:\n\t"
        "subq  %rax, %rcx\n\t"
        "testq %rcx, (%rcx)\n\t"
        "popq  %rax\n\t"
        "popq  %rcx\n\t"
        "retq");
}

/* ------------------------------------------------------ VIZC-visible functions */
/* vizcomp declares these automatically, so VIZC code can call them without 'extern'. */

void printChar(i32 c) {
    char ch = (char)c;
    rt_write(&ch, 1);
}

void printNewline(void) { printChar('\n'); }

static void print_u64(u64 v, int negative) {
    char buf[24];
    int i = sizeof buf;
    do {
        buf[--i] = (char)('0' + v % 10);
        v /= 10;
    } while (v);
    if (negative) buf[--i] = '-';
    rt_write(buf + i, sizeof buf - i);
}

static void print_i64(i64 v) {
    if (v < 0) print_u64((u64)0 - (u64)v, 1);
    else print_u64((u64)v, 0);
}

void printI8(i8 v) { print_i64(v); }
void printU8(u8 v) { print_u64(v, 0); }
void printI16(i16 v) { print_i64(v); }
void printU16(u16 v) { print_u64(v, 0); }
void printI32(i32 v) { print_i64(v); }
void printU32(u32 v) { print_u64(v, 0); }
void printI64(i64 v) { print_i64(v); }
void printU64(u64 v) { print_u64(v, 0); }

/* Prints up to 6 decimal places with trailing zeros removed, e.g. 3.5, 10239.0, -0.125.
   Very large or very small magnitudes use scientific notation, e.g. 1.5e+20. */
void printF64(double v) {
    union { double d; u64 u; } bits;
    bits.d = v;
    int negative = (int)(bits.u >> 63);
    u64 expBits = (bits.u >> 52) & 0x7FF;
    if (expBits == 0x7FF) {
        if (bits.u & 0xFFFFFFFFFFFFFull) rt_write("nan", 3);
        else if (negative) rt_write("-inf", 4);
        else rt_write("inf", 3);
        return;
    }
    if (negative) {
        rt_write("-", 1);
        v = -v;
    }

    int exp10 = 0;
    if (v != 0.0 && (v >= 1e15 || v < 1e-4)) {
        while (v >= 10.0) { v /= 10.0; ++exp10; }
        while (v < 1.0) { v *= 10.0; --exp10; }
    }

    u64 whole = (u64)v;
    u64 frac = (u64)((v - (double)whole) * 1e6 + 0.5);
    if (frac >= 1000000) { ++whole; frac -= 1000000; }
    print_u64(whole, 0);

    char buf[8];
    buf[0] = '.';
    int len = 7;
    for (int i = 6; i >= 1; --i) { buf[i] = (char)('0' + frac % 10); frac /= 10; }
    while (len > 2 && buf[len - 1] == '0') --len;
    rt_write(buf, len);

    if (exp10) {
        rt_write(exp10 < 0 ? "e-" : "e+", 2);
        print_u64((u64)(exp10 < 0 ? -exp10 : exp10), 0);
    }
}

void printBool(_Bool v) {
    if (v) rt_write("true", 4);
    else rt_write("false", 5);
}

/* An f32 prints like the f64 it widens to, e.g. 0.1 prints as 0.1 (rounded to 6 places). */
void printF32(float v) { printF64((double)v); }

void exitProcess(i32 code) { ExitProcess((u32)code); }

/* ----------------------------------------------------------------------- strings */
/*
 * A VIZC string is 16 bytes: bytes 0..7 hold the size including the 0 terminator (so the buffer can be
 * passed as a C string), bytes 8..15 point to a heap buffer of that size. The empty string is size 0 with
 * no buffer. Every string owns its buffer: copies duplicate it and vizcomp releases it at scope exit.
 */

typedef struct vizc_str {
    u64 size;
    char* data;
} vizc_str;

static i32 rt_live_blocks; /* heap blocks (strings and lambda captures) not yet freed */

static void* rt_alloc(u64 size) {
    void* p = HeapAlloc(GetProcessHeap(), 0, (usize)size);
    if (!p) {
        rt_write("vizc: out of memory\n", 20);
        ExitProcess(3);
    }
    ++rt_live_blocks;
    return p;
}

static void rt_free(void* p) {
    if (!p) return;
    HeapFree(GetProcessHeap(), 0, p);
    --rt_live_blocks;
}

/* dst = the bytes (size includes the terminator), where dst holds nothing. */
void vizc_str_set(vizc_str* dst, const char* bytes, u64 size) {
    dst->size = 0;
    dst->data = 0;
    if (size <= 1) return; /* "" is the empty string */
    dst->data = (char*)rt_alloc(size);
    memcpy(dst->data, bytes, (usize)(size - 1));
    dst->data[size - 1] = 0;
    dst->size = size;
}

void vizc_str_copy(vizc_str* dst, const vizc_str* src) { vizc_str_set(dst, src->data, src->size); }

/* Appends bytes (size includes the terminator) to dst. */
void vizc_str_append(vizc_str* dst, const char* bytes, u64 size) {
    if (size <= 1) return;
    if (dst->size == 0) {
        vizc_str_set(dst, bytes, size);
        return;
    }
    u64 total = dst->size + size - 1;
    char* buf = (char*)rt_alloc(total);
    memcpy(buf, dst->data, (usize)(dst->size - 1));
    memcpy(buf + dst->size - 1, bytes, (usize)(size - 1));
    buf[total - 1] = 0;
    rt_free(dst->data);
    dst->data = buf;
    dst->size = total;
}

void vizc_str_append_str(vizc_str* dst, const vizc_str* src) { vizc_str_append(dst, src->data, src->size); }

/* Frees the buffer and leaves the empty string. */
void vizc_str_release(vizc_str* s) {
    rt_free(s->data);
    s->data = 0;
    s->size = 0;
}

void printString(const vizc_str* s) {
    if (s->size > 1) rt_write(s->data, (usize)(s->size - 1));
}

/* ------------------------------------------------------------------------ arrays */
/*
 * A dynamic array, array<T>, is 16 bytes: bytes 0..3 the size (number of elements), 4..7 the capacity,
 * and 8..15 a pointer to a heap buffer of capacity packed elements. An empty array has no buffer.
 * vizcomp passes the element size in bytes. Static arrays, array<T,N>, are just N packed elements.
 */

typedef struct vizc_arr {
    i32 size;
    i32 capacity;
    void* data;
} vizc_arr;

/* a = count zeroed elements (size = capacity = count), where a holds nothing. */
void vizc_arr_init(vizc_arr* a, i32 count, u64 elemSize) {
    a->size = count;
    a->capacity = count;
    a->data = 0;
    if (count > 0) {
        u64 bytes = (u64)count * elemSize;
        a->data = rt_alloc(bytes);
        memset(a->data, 0, (usize)bytes);
    }
}

/* dst = copy of src (capacity = size), where dst holds nothing. */
void vizc_arr_copy(vizc_arr* dst, const vizc_arr* src, u64 elemSize) {
    vizc_arr_init(dst, src->size, elemSize);
    if (src->size > 0) memcpy(dst->data, src->data, (usize)((u64)src->size * elemSize));
}

/* Frees the buffer and leaves an empty array. */
void vizc_arr_release(vizc_arr* a) {
    rt_free(a->data);
    a->data = 0;
    a->size = 0;
    a->capacity = 0;
}

static void arr_fail(const char* what, usize len, i64 value) {
    rt_write(what, len);
    print_i64(value);
    rt_write("\n", 1);
    ExitProcess(3);
}

/* Moves the elements to a new buffer of exactly `capacity` elements (none if 0), keeping
   min(size, capacity) of them, and frees the old buffer. */
static void arr_realloc(vizc_arr* a, i32 capacity, u64 elemSize) {
    void* buf = 0;
    if (a->size > capacity) a->size = capacity;
    if (capacity > 0) {
        buf = rt_alloc((u64)capacity * elemSize);
        if (a->size > 0) memcpy(buf, a->data, (usize)((u64)a->size * elemSize));
    }
    rt_free(a->data);
    a->data = buf;
    a->capacity = capacity;
}

/* a.setcapacity(n): a buffer of exactly n elements; a size above n is cut to n. */
void vizc_arr_setcapacity(vizc_arr* a, i32 n, u64 elemSize) {
    if (n < 0) arr_fail("vizc: array capacity can't be negative: ", 40, n);
    arr_realloc(a, n, elemSize);
}

/* a.setsize(n): grows the capacity to exactly n if needed; new elements are zeroed. */
void vizc_arr_setsize(vizc_arr* a, i32 n, u64 elemSize) {
    if (n < 0) arr_fail("vizc: array size can't be negative: ", 36, n);
    if (n > a->capacity) arr_realloc(a, n, elemSize);
    if (n > a->size) memset((u8*)a->data + (u64)a->size * elemSize, 0, (usize)((u64)(n - a->size) * elemSize));
    a->size = n;
}

/* a.insert(index, v) and a.append(v): makes room at index (0..size), doubling a full array's capacity
   (to at least 4), shifts the elements from index up by one, and returns the slot for the value. */
void* vizc_arr_insert_slot(vizc_arr* a, i32 index, u64 elemSize) {
    if (index < 0 || index > a->size) {
        rt_write("vizc: insert index ", 19);
        print_i64(index);
        rt_write(" is out of range (0 to ", 23);
        print_i64(a->size);
        rt_write(")\n", 2);
        ExitProcess(3);
    }
    if (a->size == a->capacity) {
        i32 grown = a->capacity * 2;
        arr_realloc(a, grown < 4 ? 4 : grown, elemSize);
    }
    u8* slot = (u8*)a->data + (u64)index * elemSize;
    if (index < a->size) memmove(slot + elemSize, slot, (usize)((u64)(a->size - index) * elemSize));
    ++a->size;
    return slot;
}

/* a.clear(): size 0, capacity and buffer kept. */
void vizc_arr_clear(vizc_arr* a) { a->size = 0; }

/* An index outside 0..size-1: report it and exit with code 3. */
void vizc_bounds_fail(i64 index, i64 size) {
    rt_write("vizc: array index ", 18);
    print_i64(index);
    rt_write(" is out of range (size ", 23);
    print_i64(size);
    rt_write(")\n", 2);
    ExitProcess(3);
}

/* A countup step known only when the loop starts that is not above 0 (down = 0), or a countdown step
   that is not below 0 (down = 1): report it and exit with code 3. */
void vizc_loop_step_fail(i64 step, i32 down) {
    rt_write(down ? "vizc: countdown step " : "vizc: countup step ", down ? 21 : 19);
    print_i64(step);
    if (down) rt_write(" must be below 0\n", 17);
    else rt_write(" must be above 0\n", 17);
    ExitProcess(3);
}

/* Debug builds: an empty reference was used. msg names it and where; exit with code 3. */
void vizc_ref_fail(const char* msg) {
    usize n = 0;
    while (msg[n]) ++n;
    rt_write(msg, n);
    ExitProcess(3);
}

/* --------------------------------------------------------------- function values */
/*
 * A value of a VIZC function type ("function i32 Callback(i32);") is 32 bytes:
 *   captures of up to 15 bytes: bytes 0..14 hold them, byte 15 is 0xff
 *   more than 15 bytes:         bytes 0..7 point to a heap block holding them, 8..15 are its size
 *   bytes 16..23: destroy function, called with the captures before they are freed (a stub for now)
 *   bytes 24..31: action, the lambda's code, called with the captures as its first argument
 * vizcomp emits the creation and the calls inline and uses the functions below for the rest.
 */

typedef struct vizc_fn {
    u8 data[16];
    void (*destroy)(void* captures);
    void* action;
} vizc_fn;

#define VIZC_FN_INLINE 0xff

/* Number of heap blocks (strings and lambda captures) currently allocated; 0 once all are released. */
i32 heapAllocations(void) { return rt_live_blocks; }

void* vizc_fn_alloc(u64 size) { return rt_alloc(size); }

/* Generated destroy functions will run the captured values' destructors; there are none yet. */
void vizc_fn_destroy(void* captures) { (void)captures; }

/* The action of a function value that was never given a lambda. */
void vizc_fn_empty(void) {
    rt_write("vizc: called an empty function value\n", 37);
    ExitProcess(3);
}

static int fn_on_heap(const vizc_fn* f) { return f->data[15] != VIZC_FN_INLINE; }
static void* fn_heap_block(const vizc_fn* f) { return *(void* const*)f->data; }
static u64 fn_heap_size(const vizc_fn* f) { return *(const u64*)(f->data + 8); }

static void fn_set_empty(vizc_fn* f) {
    memset(f, 0, sizeof *f);
    f->data[15] = VIZC_FN_INLINE;
    f->action = (void*)vizc_fn_empty;
}

/* Destroys the captures, frees a heap block, and leaves f empty. */
void vizc_fn_release(vizc_fn* f) {
    void* captures = fn_on_heap(f) ? fn_heap_block(f) : (void*)f->data;
    if (f->destroy && captures) f->destroy(captures);
    if (fn_on_heap(f) && captures) {
        rt_free(captures);
    }
    fn_set_empty(f);
}

/* dst = copy of src, where dst holds nothing that needs releasing. Heap captures are duplicated. */
void vizc_fn_copy(vizc_fn* dst, const vizc_fn* src) {
    memcpy(dst, src, sizeof *dst);
    if (fn_on_heap(src) && fn_heap_block(src)) {
        u64 size = fn_heap_size(src);
        void* block = vizc_fn_alloc(size);
        memcpy(block, fn_heap_block(src), (usize)size);
        *(void**)dst->data = block;
    }
}

/* dst = src, where dst already holds a value. */
void vizc_fn_assign(vizc_fn* dst, const vizc_fn* src) {
    if (dst == src) return;
    vizc_fn_release(dst);
    vizc_fn_copy(dst, src);
}
