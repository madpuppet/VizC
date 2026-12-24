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
#ifdef VIZC_AMIGA
typedef unsigned long usize;
#else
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
__declspec(dllimport) int __stdcall HeapValidate(HANDLE heap, u32 flags, const void* mem);
/* Threads and synchronisation. An SRWLOCK and a CONDITION_VARIABLE are each one pointer, zero to start. */
__declspec(dllimport) void __stdcall AcquireSRWLockExclusive(void** lock);
__declspec(dllimport) void __stdcall ReleaseSRWLockExclusive(void** lock);
__declspec(dllimport) u8 __stdcall TryAcquireSRWLockExclusive(void** lock);
__declspec(dllimport) int __stdcall SleepConditionVariableSRW(void** cv, void** lock, u32 ms, u32 flags);
__declspec(dllimport) void __stdcall WakeConditionVariable(void** cv);
__declspec(dllimport) void __stdcall WakeAllConditionVariable(void** cv);
__declspec(dllimport) HANDLE __stdcall CreateThread(void* attrs, usize stack, u32(__stdcall* start)(void*), void* param,
                                                    u32 flags, u32* id);
__declspec(dllimport) u32 __stdcall WaitForSingleObject(HANDLE h, u32 ms);
__declspec(dllimport) int __stdcall CloseHandle(HANDLE h);
__declspec(dllimport) u32 __stdcall TlsAlloc(void);
__declspec(dllimport) void* __stdcall TlsGetValue(u32 index);
__declspec(dllimport) int __stdcall TlsSetValue(u32 index, void* value);
__declspec(dllimport) u32 __stdcall GetCurrentThreadId(void);
__declspec(dllimport) void __stdcall Sleep(u32 ms);
__declspec(dllimport) int __stdcall SwitchToThread(void);
__declspec(dllimport) u32 __stdcall GetActiveProcessorCount(u16 group);
__declspec(dllimport) u64 __stdcall GetTickCount64(void);
#define INFINITE 0xFFFFFFFFu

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
#endif

/* ------------------------------------------------------ VIZC-visible functions */
/* vizcomp declares these automatically, so VIZC code can call them without 'extern'. All output goes
   through print(...) and string.format(...) (see formatting below). */

/* Number printing for the runtime's own messages (a bad index, and so on). */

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

void exitProcess(i32 code) { ExitProcess((u32)code); }

/* ----------------------------------------------------------------------- strings */
/*
 * A VIZC string is an array<u8> with extra methods: 16 bytes, bytes 0..3 the size (number of bytes),
 * 4..7 the capacity, and 8..15 a pointer to a heap buffer of capacity bytes. There's no 0 terminator.
 * The empty string has no buffer. Every string owns its buffer: copies duplicate it and vizcomp releases
 * it at scope exit. The array functions below (vizc_arr_*) work on strings too, with an element size of 1.
 */

typedef struct vizc_str {
    i32 size;
    i32 capacity;
    char* data;
} vizc_str;

static i32 rt_live_blocks; /* heap blocks (strings, arrays and lambda captures) not yet freed; changed atomically */

#ifdef VIZC_PROFILE /* vizcomp --profile compiles the runtime with this */
static void rt_count_alloc(u64 size);
#endif

static void* rt_alloc(u64 size) {
#ifdef VIZC_PROFILE
    rt_count_alloc(size);
#endif
    void* p = HeapAlloc(GetProcessHeap(), 0, (usize)size);
    if (!p) {
        rt_write("vizc: out of memory\n", 20);
        ExitProcess(3);
    }
    __atomic_fetch_add(&rt_live_blocks, 1, __ATOMIC_RELAXED);
    return p;
}

static void rt_free(void* p) {
    if (!p) return;
    HeapFree(GetProcessHeap(), 0, p);
    __atomic_fetch_sub(&rt_live_blocks, 1, __ATOMIC_RELAXED);
}

/* Frees a string's or an array's buffer. A global that starts with a value (string g = "hi";) has its bytes in the
   program's own writable data, not on the heap, and a capacity of 0 says so: it can be changed in place, anything
   that needs room moves it to the heap first, and it's never freed. */
static void rt_free_buffer(void* data, i32 capacity) {
    if (capacity > 0) rt_free(data);
}

/* dst = len bytes, where dst holds nothing. */
void vizc_str_set(vizc_str* dst, const char* bytes, u64 len) {
    dst->size = 0;
    dst->capacity = 0;
    dst->data = 0;
    if (len == 0) return; /* "" is the empty string */
    dst->data = (char*)rt_alloc(len);
    memcpy(dst->data, bytes, (usize)len);
    dst->size = dst->capacity = (i32)len;
}

void vizc_str_copy(vizc_str* dst, const vizc_str* src) { vizc_str_set(dst, src->data, (u64)src->size); }

/* Appends len bytes to dst. A full string grows to double its capacity, or more if it needs it. */
void vizc_str_append(vizc_str* dst, const char* bytes, u64 len) {
    if (len == 0) return;
    u64 total = (u64)dst->size + len;
    if (total > (u64)dst->capacity) {
        u64 cap = (u64)dst->capacity * 2;
        if (cap < total) cap = total;
        if (cap < 16) cap = 16;
        char* buf = (char*)rt_alloc(cap);
        if (dst->size > 0) memcpy(buf, dst->data, (usize)dst->size);
        memcpy(buf + dst->size, bytes, (usize)len); /* before the old buffer goes: bytes may be in it (s += s) */
        rt_free_buffer(dst->data, dst->capacity);
        dst->data = buf;
        dst->capacity = (i32)cap;
    } else {
        memmove(dst->data + dst->size, bytes, (usize)len);
    }
    dst->size = (i32)total;
}

void vizc_str_append_str(vizc_str* dst, const vizc_str* src) { vizc_str_append(dst, src->data, (u64)src->size); }

/* Frees the buffer and leaves the empty string. */
void vizc_str_release(vizc_str* s) {
    rt_free_buffer(s->data, s->capacity);
    s->data = 0;
    s->size = 0;
    s->capacity = 0;
}

/* print(s) with one string: writes its bytes as they are. */
void vizc_print_str(const vizc_str* s) {
    if (s->size > 0) rt_write(s->data, (usize)s->size);
}

/* ------------------------------------------------------------------- formatting */
/*
 * print(fmt, args...) and string.format(fmt, args...): vizcomp splits the format string when it compiles,
 * then appends each piece to a string: text with vizc_str_append, and each {...} with one of these, given
 * its spec: [[fill]align][sign][#][0][width][.precision][type], as in C++'s std::format.
 */
typedef struct vizc_fmtspec {
    i32 width;
    i32 precision; /* -1: not given */
    char fill, align, sign, alt, zero, type;
} vizc_fmtspec;

static void str_add(vizc_str* dst, const char* bytes, usize n) {
    vizc_str_append(dst, bytes, (u64)n);
}

static void str_fill(vizc_str* dst, char ch, i32 n) {
    char buf[64];
    for (int i = 0; i < 64; ++i) buf[i] = ch;
    while (n > 0) {
        i32 chunk = n < 64 ? n : 64;
        str_add(dst, buf, (usize)chunk);
        n -= chunk;
    }
}

/* Appends body (len bytes) padded to the spec's width. prefixLen bytes (sign, 0x) stay in front of any
   zero padding. Numbers align right by default, text left. */
static void fmt_pad(vizc_str* dst, const char* body, usize len, const vizc_fmtspec* s, int numeric, usize prefixLen) {
    i32 pad = s->width > (i32)len ? s->width - (i32)len : 0;
    if (pad && numeric && s->zero && !s->align) {
        str_add(dst, body, prefixLen);
        str_fill(dst, '0', pad);
        str_add(dst, body + prefixLen, len - prefixLen);
        return;
    }
    char align = s->align ? s->align : (numeric ? '>' : '<');
    i32 before = align == '>' ? pad : align == '^' ? pad / 2 : 0;
    str_fill(dst, s->fill, before);
    str_add(dst, body, len);
    str_fill(dst, s->fill, pad - before);
}

/* An integer: bits is its value widened to 64 bits; isSigned says how to read it. */
void vizc_fmt_int(vizc_str* dst, u64 bits, i32 isSigned, const vizc_fmtspec* s) {
    char buf[96];
    usize n = 0;
    if (s->type == 'c') {
        buf[0] = (char)bits;
        fmt_pad(dst, buf, 1, s, 0, 0);
        return;
    }
    int negative = isSigned && (i64)bits < 0;
    u64 v = negative ? (u64)0 - bits : bits;
    if (negative) buf[n++] = '-';
    else if (s->sign == '+') buf[n++] = '+';
    else if (s->sign == ' ') buf[n++] = ' ';
    u32 base = 10;
    const char* digits = "0123456789abcdef";
    switch (s->type) {
    case 'x': base = 16; break;
    case 'X': base = 16; digits = "0123456789ABCDEF"; break;
    case 'b': case 'B': base = 2; break;
    case 'o': base = 8; break;
    }
    if (s->alt) {
        if (base == 16) { buf[n++] = '0'; buf[n++] = s->type == 'X' ? 'X' : 'x'; }
        else if (base == 2) { buf[n++] = '0'; buf[n++] = s->type == 'B' ? 'B' : 'b'; }
        else if (base == 8 && v != 0) buf[n++] = '0';
    }
    usize prefix = n;
    char tmp[64];
    int t = 0;
    do {
        tmp[t++] = digits[v % base];
        v /= base;
    } while (v);
    while (t) buf[n++] = tmp[--t];
    fmt_pad(dst, buf, n, s, 1, prefix);
}

/* Writes v >= 0 with `decimals` digits after the point into buf; returns the length. Values too big for
   a 64-bit integer once scaled return 0, and the caller uses scientific notation instead. */
static usize fmt_fixed(char* buf, double v, int decimals, int keepPoint) {
    if (decimals > 17) { /* digits past the 17th of a double are noise: write zeros */
        usize n = fmt_fixed(buf, v, 17, 1);
        for (int i = 17; i < decimals; ++i) buf[n++] = '0';
        return n;
    }
    double scale = 1.0;
    for (int i = 0; i < decimals; ++i) scale *= 10.0;
    if (v * scale >= 1.8e19) return 0;
    u64 whole = (u64)v;
    double rest = (v - (double)whole) * scale + 0.5;
    u64 frac = (u64)rest;
    if (decimals > 0 && (double)frac >= scale) { ++whole; frac -= (u64)scale; }
    if (decimals == 0) whole = (u64)(v + 0.5);
    char tmp[32];
    int t = 0;
    usize n = 0;
    do { tmp[t++] = (char)('0' + whole % 10); whole /= 10; } while (whole);
    while (t) buf[n++] = tmp[--t];
    if (decimals > 0 || keepPoint) buf[n++] = '.';
    for (int i = decimals - 1; i >= 0; --i) { buf[n + (usize)i] = (char)('0' + frac % 10); frac /= 10; }
    n += (usize)decimals;
    return n;
}

/* v >= 0 as d.ddde+XX with `decimals` digits after the point; returns the length. */
static usize fmt_sci(char* buf, double v, int decimals, int upper, int keepPoint) {
    int exp10 = 0;
    if (v != 0.0) {
        while (v >= 10.0) { v /= 10.0; ++exp10; }
        while (v < 1.0) { v *= 10.0; --exp10; }
        double scale = 1.0;
        for (int i = 0; i < decimals; ++i) scale *= 10.0;
        if ((u64)(v * scale + 0.5) >= (u64)(10.0 * scale)) { v /= 10.0; ++exp10; } /* 9.99.. rounds up to 10 */
    }
    usize n = fmt_fixed(buf, v, decimals, keepPoint);
    buf[n++] = upper ? 'E' : 'e';
    buf[n++] = exp10 < 0 ? '-' : '+';
    int e = exp10 < 0 ? -exp10 : exp10;
    if (e >= 100) buf[n++] = (char)('0' + e / 100);
    buf[n++] = (char)('0' + e / 10 % 10);
    buf[n++] = (char)('0' + e % 10);
    return n;
}

/* Removes trailing zeros after the point (and the point itself, if nothing follows it) from buf[start..n). */
static usize strip_zeros(char* buf, usize start, usize n) {
    usize point = n, exp = n;
    for (usize i = start; i < n; ++i) {
        if (buf[i] == '.') point = i;
        if (buf[i] == 'e' || buf[i] == 'E') { exp = i; break; }
    }
    if (point == n) return n;
    usize end = exp;
    while (end > point + 1 && buf[end - 1] == '0') --end;
    if (end == point + 1) end = point;
    usize tail = n - exp;
    for (usize i = 0; i < tail; ++i) buf[end + i] = buf[exp + i];
    return end + tail;
}

void vizc_fmt_float(vizc_str* dst, double v, const vizc_fmtspec* s) {
    char buf[160];
    usize n = 0;
    union { double d; u64 u; } bits;
    bits.d = v;
    int negative = (int)(bits.u >> 63);
    if (negative) { buf[n++] = '-'; v = -v; }
    else if (s->sign == '+') buf[n++] = '+';
    else if (s->sign == ' ') buf[n++] = ' ';
    usize prefix = n;
    int upper = s->type == 'F' || s->type == 'E' || s->type == 'G';
    u64 expBits = (bits.u >> 52) & 0x7FF;
    if (expBits == 0x7FF) {
        const char* word = (bits.u & 0xFFFFFFFFFFFFFull) ? (upper ? "NAN" : "nan") : (upper ? "INF" : "inf");
        for (int i = 0; i < 3; ++i) buf[n++] = word[i];
        vizc_fmtspec plain = *s;
        plain.zero = 0; /* no zero padding for nan and inf */
        fmt_pad(dst, buf, n, &plain, 1, prefix);
        return;
    }
    char type = s->type;
    int prec = s->precision;
    if (type == 0 && prec < 0) {
        /* {}: up to 6 decimals without trailing zeros (keeping one), scientific when huge or tiny */
        if (v != 0.0 && (v >= 1e15 || v < 1e-4)) {
            usize m = fmt_sci(buf + n, v, 6, 0, 0);
            n = strip_zeros(buf, prefix, n + m);
        } else {
            n += fmt_fixed(buf + n, v, 6, 0);
            n = strip_zeros(buf, prefix, n);
            int hasPoint = 0;
            for (usize i = prefix; i < n; ++i) hasPoint |= buf[i] == '.';
            if (!hasPoint) { buf[n++] = '.'; buf[n++] = '0'; }
        }
    } else if (type == 'f' || type == 'F') {
        usize m = fmt_fixed(buf + n, v, prec < 0 ? 6 : prec, s->alt);
        n += m ? m : fmt_sci(buf + n, v, prec < 0 ? 6 : prec, upper, s->alt);
    } else if (type == 'e' || type == 'E') {
        n += fmt_sci(buf + n, v, prec < 0 ? 6 : prec, upper, s->alt);
    } else { /* g, G, or a precision with no type: P significant digits, fixed or scientific by exponent */
        int p = prec < 0 ? 6 : prec == 0 ? 1 : prec;
        int x = 0;
        if (v != 0.0) {
            char probe[64];
            usize m = fmt_sci(probe, v, p - 1, 0, 0);
            /* read the exponent back from probe, after the 'e' */
            usize i = 0;
            while (i < m && probe[i] != 'e') ++i;
            int sign = probe[i + 1] == '-' ? -1 : 1;
            for (i += 2; i < m; ++i) x = x * 10 + (probe[i] - '0');
            x *= sign;
        }
        if (x >= -4 && x < p) {
            usize m = fmt_fixed(buf + n, v, p - 1 - x, s->alt);
            n += m ? m : fmt_sci(buf + n, v, p - 1, upper, s->alt);
        } else n += fmt_sci(buf + n, v, p - 1, upper, s->alt);
        if (!s->alt) n = strip_zeros(buf, prefix, n);
    }
    fmt_pad(dst, buf, n, s, 1, prefix);
}

/* A string; a precision keeps at most that many bytes. */
void vizc_fmt_str(vizc_str* dst, const vizc_str* str, const vizc_fmtspec* s) {
    usize len = (usize)str->size;
    if (s->precision >= 0 && (usize)s->precision < len) len = (usize)s->precision;
    fmt_pad(dst, str->data, len, s, 0, 0);
}

/* true / false, or 1 / 0 with an integer type such as {:d}. */
void vizc_fmt_bool(vizc_str* dst, i32 b, const vizc_fmtspec* s) {
    if (s->type != 0 && s->type != 's') {
        vizc_fmt_int(dst, (u64)(b != 0), 0, s);
        return;
    }
    if (b) fmt_pad(dst, "true", 4, s, 0, 0);
    else fmt_pad(dst, "false", 5, s, 0, 0);
}

/* The parts of the compiler's reflection data an enum's name needs (see the README's reflect_type). */
typedef struct vizc_arr_view { i32 size, capacity; void* data; } vizc_arr_view;
typedef struct vizc_reflect_entry { vizc_str name; i64 value; } vizc_reflect_entry;
typedef struct vizc_reflect_type {
    i32 id;
    vizc_str name;
    i32 type, size, count;
    const struct vizc_reflect_type* itemType;
    vizc_arr_view members, entries;
    void* returnType;
    vizc_arr_view params;
    u8 itemIsRef;
    vizc_arr_view methods;
    void (*init)(void* p); /* hidden: gives a zeroed object its default value (null: new(type) can't make one) */
    void (*drop)(void* p); /* hidden: frees what an object owns (null: nothing) */
} vizc_reflect_type;
typedef struct vizc_reflect_member {
    vizc_str name;
    const vizc_reflect_type* type;
    i32 offset;
    u8 isRef;
} vizc_reflect_member;

/* An enum: the name of the first entry with this value (from its reflect_type), or the number if none
   has it. An integer type such as {:d} or {:x} prints the value. */
/* An enum's value, widened to 64 bits (sign-extended if its integer type is signed), with its reflect_type. */
void vizc_fmt_enum(vizc_str* dst, i64 value, i32 isSigned, const vizc_reflect_type* t, const vizc_fmtspec* s) {
    if (s->type == 0 || s->type == 's') {
        const vizc_reflect_entry* e = (const vizc_reflect_entry*)t->entries.data;
        for (i32 i = 0; i < t->entries.size; ++i)
            if (e[i].value == value) {
                vizc_fmt_str(dst, &e[i].name, s);
                return;
            }
        vizc_fmtspec number = *s;
        number.type = 'd';
        number.precision = -1;
        vizc_fmt_int(dst, (u64)value, isSigned, &number);
        return;
    }
    vizc_fmt_int(dst, (u64)value, isSigned, s);
}

/* MyEnum.from_string(s, e): sets the enum at out (t->size bytes) to the value of the entry called s, or returns 0 and
   leaves it alone if there isn't one. */
i32 vizc_enum_from_str(const vizc_str* s, const vizc_reflect_type* t, void* out) {
    const vizc_reflect_entry* e = (const vizc_reflect_entry*)t->entries.data;
    for (i32 i = 0; i < t->entries.size; ++i)
        if (e[i].name.size == s->size && memcmp(e[i].name.data, s->data, (usize)s->size) == 0) {
#ifdef VIZC_AMIGA
            memcpy(out, (const u8*)&e[i].value + 8 - t->size, (usize)t->size); /* big endian: they come last */
#else
            memcpy(out, &e[i].value, (usize)t->size); /* little endian: the low bytes come first */
#endif
            return 1;
        }
    return 0;
}

/* print(...): writes the built text and frees it. */
void vizc_fmt_print(vizc_str* s) {
    vizc_print_str(s);
    vizc_str_release(s);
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

/*
 * Elements that own heap memory (strings, or structs and static arrays holding strings) come with
 * two functions made by vizcomp: clone(dst, src) copies src into dst, which holds nothing, and
 * drop(p) frees what p holds. For other elements both are null and bytes are just copied.
 */
typedef void (*vizc_clone_fn)(void* dst, const void* src);
typedef void (*vizc_drop_fn)(void* p);

/* Drops count elements of elemSize bytes from p. */
void vizc_each_drop(void* p, u64 count, u64 elemSize, vizc_drop_fn drop) {
    if (!drop) return;
    for (u64 i = 0; i < count; ++i) drop((u8*)p + i * elemSize);
}

/* Clones count elements from src to dst (which holds nothing). */
void vizc_each_clone(void* dst, const void* src, u64 count, u64 elemSize, vizc_clone_fn clone) {
    if (!clone) {
        memcpy(dst, src, (usize)(count * elemSize));
        return;
    }
    for (u64 i = 0; i < count; ++i) clone((u8*)dst + i * elemSize, (const u8*)src + i * elemSize);
}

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
void vizc_arr_copy(vizc_arr* dst, const vizc_arr* src, u64 elemSize, vizc_clone_fn clone) {
    vizc_arr_init(dst, src->size, elemSize);
    if (src->size > 0) vizc_each_clone(dst->data, src->data, (u64)src->size, elemSize, clone);
}

/* Drops the elements, frees the buffer and leaves an empty array. */
void vizc_arr_release(vizc_arr* a, u64 elemSize, vizc_drop_fn drop) {
    vizc_each_drop(a->data, (u64)a->size, elemSize, drop);
    rt_free_buffer(a->data, a->capacity);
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
   min(size, capacity) of them and dropping the rest, and frees the old buffer. */
static void arr_realloc(vizc_arr* a, i32 capacity, u64 elemSize, vizc_drop_fn drop) {
    void* buf = 0;
    if (a->size > capacity) {
        vizc_each_drop((u8*)a->data + (u64)capacity * elemSize, (u64)(a->size - capacity), elemSize, drop);
        a->size = capacity;
    }
    if (capacity > 0) {
        buf = rt_alloc((u64)capacity * elemSize);
        if (a->size > 0) memcpy(buf, a->data, (usize)((u64)a->size * elemSize));
    }
    rt_free_buffer(a->data, a->capacity);
    a->data = buf;
    a->capacity = capacity;
}

/* a.setcapacity(n): a buffer of exactly n elements; a size above n is cut to n. */
void vizc_arr_setcapacity(vizc_arr* a, i32 n, u64 elemSize, vizc_drop_fn drop) {
    if (n < 0) arr_fail("vizc: array capacity can't be negative: ", 40, n);
    arr_realloc(a, n, elemSize, drop);
}

/* a.setsize(n): grows the capacity to exactly n if needed; new elements are zeroed, removed ones dropped. */
void vizc_arr_setsize(vizc_arr* a, i32 n, u64 elemSize, vizc_drop_fn drop) {
    if (n < 0) arr_fail("vizc: array size can't be negative: ", 36, n);
    if (n > a->capacity) arr_realloc(a, n, elemSize, drop);
    if (n > a->size) memset((u8*)a->data + (u64)a->size * elemSize, 0, (usize)((u64)(n - a->size) * elemSize));
    else vizc_each_drop((u8*)a->data + (u64)n * elemSize, (u64)(a->size - n), elemSize, drop);
    a->size = n;
}

/* a.insert(index, v) and a.append(v): makes room at index (0..size), doubling a full array's capacity
   (to at least 4), shifts the elements from index up by one, and returns the slot for the value. */
void vizc_bounds_fail(i64 index, i64 size);

/* a.remove(index) moves the elements above index down by one, keeping their order. a.remove_unordered(index)
   moves the last element into index instead, which is quicker. Either way the removed element is dropped
   first, and an index outside 0..size-1 reports it and exits with code 3. */
void vizc_arr_remove(vizc_arr* a, i32 index, u64 elemSize, vizc_drop_fn drop, i32 unordered) {
    if (index < 0 || index >= a->size) vizc_bounds_fail(index, a->size);
    u8* slot = (u8*)a->data + (u64)index * elemSize;
    vizc_each_drop(slot, 1, elemSize, drop);
    i32 last = a->size - 1;
    if (index < last) {
        if (unordered) memcpy(slot, (u8*)a->data + (u64)last * elemSize, (usize)elemSize);
        else memmove(slot, slot + elemSize, (usize)((u64)(last - index) * elemSize));
    }
    a->size = last;
}

void* vizc_arr_insert_slot(vizc_arr* a, i32 index, u64 elemSize) {
    if (index < 0 || index > a->size) {
        rt_write("vizc: insert index ", 19);
        print_i64(index);
        rt_write(" is out of range (0 to ", 23);
        print_i64(a->size);
        rt_write(")\n", 2);
        ExitProcess(3);
    }
    if (a->size >= a->capacity) {
        i32 grown = a->size * 2;
        arr_realloc(a, grown < 4 ? 4 : grown, elemSize, 0);
    }
    u8* slot = (u8*)a->data + (u64)index * elemSize;
    if (index < a->size) memmove(slot + elemSize, slot, (usize)((u64)(a->size - index) * elemSize));
    ++a->size;
    return slot;
}

/* a.clear(): drops the elements; size 0, capacity and buffer kept. */
void vizc_arr_clear(vizc_arr* a, u64 elemSize, vizc_drop_fn drop) {
    vizc_each_drop(a->data, (u64)a->size, elemSize, drop);
    a->size = 0;
}

/* a.sort(less), for dynamic arrays, strings and static arrays: a stable merge sort of count elements at data.
   less(fn, x, y) is the compiler's thunk for the function value at fn, and returns 1 when x belongs before y.
   Runs of 16 are insertion sorted in place, then merged back and forth between data and a scratch buffer.
   Elements are moved as bytes, never copied, so nothing they own is cloned or dropped. */
typedef i32 (*vizc_less_fn)(void* fn, const void* x, const void* y);

void vizc_sort(void* data, i64 count, u64 elemSize, void* fn, vizc_less_fn less) {
    if (count < 2 || elemSize == 0) return;
    const u64 n = (u64)count, es = elemSize, run = 16;
    u8* buf = (u8*)rt_alloc(n * es);
    u8* src = (u8*)data;
    u8* dst = buf;
    for (u64 lo = 0; lo < n; lo += run) {
        u64 hi = lo + run < n ? lo + run : n;
        for (u64 i = lo + 1; i < hi; ++i) {
            u8* x = src + i * es;
            u64 j = i;
            while (j > lo && less(fn, x, src + (j - 1) * es)) --j;
            if (j < i) { /* buf is free until the merges start */
                memcpy(buf, x, (usize)es);
                memmove(src + (j + 1) * es, src + j * es, (usize)((i - j) * es));
                memcpy(src + j * es, buf, (usize)es);
            }
        }
    }
    for (u64 w = run; w < n; w *= 2) {
        for (u64 lo = 0; lo < n; lo += 2 * w) {
            u64 mid = lo + w < n ? lo + w : n, hi = lo + 2 * w < n ? lo + 2 * w : n;
            u64 i = lo, j = mid, k = lo;
            while (i < mid && j < hi) {
                /* take from the right only when it's strictly before the left: equal elements keep their order */
                if (less(fn, src + j * es, src + i * es)) memcpy(dst + k * es, src + j++ * es, (usize)es);
                else memcpy(dst + k * es, src + i++ * es, (usize)es);
                ++k;
            }
            if (i < mid) memcpy(dst + k * es, src + i * es, (usize)((mid - i) * es));
            k += mid - i;
            if (j < hi) memcpy(dst + k * es, src + j * es, (usize)((hi - j) * es));
        }
        u8* t = src;
        src = dst;
        dst = t;
    }
    if (src != (u8*)data) memcpy(data, src, (usize)(n * es));
    rt_free(buf);
}

/* ------------------------------------------------------------------- hash tables */
/*
 * A hashtable<T> is 16 bytes like an array: bytes 0..3 the number of items, 4..7 the capacity (0 or a
 * power of 2, at least 8), 8..15 a heap buffer of capacity slots. A slot is the i64 hash at bytes 0..7,
 * a used flag at byte 8, and the item at itemOffset; vizcomp passes slotSize and itemOffset. A
 * hashtable<T&> holds a pointer as its item. Slots are found by linear probing from the mixed hash, and
 * removing an item shifts the slots after it back, so there are no tombstones. Each hash is in the
 * table at most once: inserting a hash that's already there replaces its item.
 */

typedef struct vizc_ht {
    i32 size;
    i32 capacity;
    u8* data;
} vizc_ht;

/* Spreads the bits of the hash, so that hashes like 1, 2, 3 don't fill neighbouring slots. */
static u64 ht_mix(u64 h) {
    h ^= h >> 33;
    h *= 0xff51afd7ed558ccdULL;
    h ^= h >> 33;
    h *= 0xc4ceb9fe1a85ec53ULL;
    h ^= h >> 33;
    return h;
}

#define HT_SLOT(t, i, slotSize) ((t)->data + (u64)(i) * (slotSize))
#define HT_HASH(slot) (*(i64*)(slot))
#define HT_USED(slot) ((slot)[8])

/* The slot holding hash, or the empty slot where it would go. The table must have a free slot. */
static u8* ht_probe(const vizc_ht* t, i64 hash, u64 slotSize) {
    u64 mask = (u64)t->capacity - 1;
    u64 i = ht_mix((u64)hash) & mask;
    for (;;) {
        u8* slot = HT_SLOT(t, i, slotSize);
        if (!HT_USED(slot) || HT_HASH(slot) == hash) return slot;
        i = (i + 1) & mask;
    }
}

/* Moves every item into a new buffer of `capacity` slots (moves need no clone or drop). */
static void ht_rehash(vizc_ht* t, i32 capacity, u64 slotSize) {
    vizc_ht old = *t;
    t->data = (u8*)rt_alloc((u64)capacity * slotSize);
    memset(t->data, 0, (usize)((u64)capacity * slotSize));
    t->capacity = capacity;
    for (i32 i = 0; i < old.capacity; ++i) {
        u8* from = HT_SLOT(&old, i, slotSize);
        if (HT_USED(from)) memcpy(ht_probe(t, HT_HASH(from), slotSize), from, (usize)slotSize);
    }
    rt_free(old.data);
}

/* t.insert(hash, item): returns the place for the item. A new hash takes a free slot, doubling the
   capacity first (from 8) if the table would be more than 3/4 full; an existing hash's item is dropped
   and its place reused. */
void* vizc_ht_insert_slot(vizc_ht* t, i64 hash, u64 slotSize, u64 itemOffset, vizc_drop_fn drop) {
    if (t->capacity > 0) {
        u8* slot = ht_probe(t, hash, slotSize);
        if (HT_USED(slot)) {
            if (drop) drop(slot + itemOffset);
            return slot + itemOffset;
        }
    }
    if ((u64)(t->size + 1) * 4 > (u64)t->capacity * 3) {
        if (t->capacity >= 0x40000000) {
            rt_write("vizc: hashtable is too big\n", 27);
            ExitProcess(3);
        }
        ht_rehash(t, t->capacity ? t->capacity * 2 : 8, slotSize);
    }
    u8* slot = ht_probe(t, hash, slotSize);
    HT_HASH(slot) = hash;
    HT_USED(slot) = 1;
    ++t->size;
    return slot + itemOffset;
}

/* t.find(hash): the item, or null. */
void* vizc_ht_find(const vizc_ht* t, i64 hash, u64 slotSize, u64 itemOffset) {
    if (t->size == 0) return 0;
    u8* slot = ht_probe(t, hash, slotSize);
    return HT_USED(slot) ? slot + itemOffset : 0;
}

/* t.find(hash) on a hashtable<T&>: the reference it holds, or null. */
void* vizc_ht_find_ref(const vizc_ht* t, i64 hash, u64 slotSize, u64 itemOffset) {
    void** item = (void**)vizc_ht_find(t, hash, slotSize, itemOffset);
    return item ? *item : 0;
}

/* t.remove(hash): drops the item and returns 1, or returns 0 if the hash isn't there. The slots after it
   that probed past it move back, so every item stays reachable from its home slot. */
i32 vizc_ht_remove(vizc_ht* t, i64 hash, u64 slotSize, u64 itemOffset, vizc_drop_fn drop) {
    if (t->size == 0) return 0;
    u8* slot = ht_probe(t, hash, slotSize);
    if (!HT_USED(slot)) return 0;
    if (drop) drop(slot + itemOffset);
    u64 mask = (u64)t->capacity - 1;
    u64 hole = (u64)(slot - t->data) / slotSize;
    u64 i = hole;
    for (;;) {
        i = (i + 1) & mask;
        u8* next = HT_SLOT(t, i, slotSize);
        if (!HT_USED(next)) break;
        u64 home = ht_mix((u64)HT_HASH(next)) & mask;
        /* next can fill the hole unless its home lies cyclically in (hole, i] */
        int stays = hole <= i ? (home > hole && home <= i) : (home > hole || home <= i);
        if (stays) continue;
        memcpy(HT_SLOT(t, hole, slotSize), next, (usize)slotSize);
        hole = i;
    }
    HT_USED(HT_SLOT(t, hole, slotSize)) = 0;
    --t->size;
    return 1;
}

/* t.clear(): drops every item; size 0, capacity kept. */
void vizc_ht_clear(vizc_ht* t, u64 slotSize, u64 itemOffset, vizc_drop_fn drop) {
    for (i32 i = 0; i < t->capacity; ++i) {
        u8* slot = HT_SLOT(t, i, slotSize);
        if (HT_USED(slot) && drop) drop(slot + itemOffset);
        HT_USED(slot) = 0;
    }
    t->size = 0;
}

/* Drops every item, frees the buffer and leaves an empty table (t.free() and scope exit). */
void vizc_ht_release(vizc_ht* t, u64 slotSize, u64 itemOffset, vizc_drop_fn drop) {
    if (drop)
        for (i32 i = 0; i < t->capacity; ++i) {
            u8* slot = HT_SLOT(t, i, slotSize);
            if (HT_USED(slot)) drop(slot + itemOffset);
        }
    rt_free(t->data);
    t->data = 0;
    t->size = 0;
    t->capacity = 0;
}

/* dst = copy of src, where dst holds nothing: the same capacity and slots, with the items cloned. */
void vizc_ht_copy(vizc_ht* dst, const vizc_ht* src, u64 slotSize, u64 itemOffset, vizc_clone_fn clone) {
    dst->size = src->size;
    dst->capacity = src->capacity;
    dst->data = 0;
    if (src->capacity == 0) return;
    u64 bytes = (u64)src->capacity * slotSize;
    dst->data = (u8*)rt_alloc(bytes);
    memcpy(dst->data, src->data, (usize)bytes);
    if (clone)
        for (i32 i = 0; i < src->capacity; ++i) {
            const u8* from = HT_SLOT(src, i, slotSize);
            if (HT_USED(from)) clone(HT_SLOT(dst, i, slotSize) + itemOffset, from + itemOffset);
        }
}

/* iterate over a hashtable: the item in the first used slot at or after *cursor (advancing *cursor past
   it), or null when there are no more. The capacity is read each time, so a body that inserts or removes
   items can't step outside the buffer, though it may see items again or miss some. */
void* vizc_ht_next(const vizc_ht* t, i32* cursor, u64 slotSize, u64 itemOffset) {
    while (*cursor < t->capacity) {
        u8* slot = HT_SLOT(t, *cursor, slotSize);
        ++*cursor;
        if (HT_USED(slot)) return slot + itemOffset;
    }
    return 0;
}

/* s.hash(): the 64-bit FNV-1a hash of a string's bytes. */
i64 vizc_hash_bytes(const char* bytes, u64 len) {
    u64 h = 0xcbf29ce484222325ULL;
    for (u64 i = 0; i < len; ++i) {
        h ^= (u8)bytes[i];
        h *= 0x100000001b3ULL;
    }
    return (i64)h;
}

i64 vizc_str_hash(const vizc_str* s) { return vizc_hash_bytes(s->data, (u64)s->size); }

/* s.lower(): ASCII A-Z become a-z, in place (on a new copy). */
void vizc_str_lower(vizc_str* s) {
    for (i32 i = 0; i < s->size; ++i)
        if (s->data[i] >= 'A' && s->data[i] <= 'Z') s->data[i] = (char)(s->data[i] + 32);
}

/* s.cstr(): the string's bytes followed by a 0, for C functions. An empty string with no buffer returns the
   address of its own data field, which holds 0 (null), so it reads as "" and is never a null pointer. Otherwise
   the buffer gets a 0 after the last byte; a full buffer first grows like append (double, at least 16 bytes).
   The size doesn't change. The pointer is only good until the string changes or is freed. */
void* vizc_str_cstr(vizc_str* s) {
    if (!s->data) return &s->data;
    if (s->size >= s->capacity) {
        u64 cap = (u64)s->capacity * 2;
        if (cap < (u64)s->size + 1) cap = (u64)s->size + 1;
        if (cap < 16) cap = 16;
        char* buf = (char*)rt_alloc(cap);
        memcpy(buf, s->data, (usize)s->size);
        rt_free_buffer(s->data, s->capacity);
        s->data = buf;
        s->capacity = (i32)cap;
    }
    s->data[s->size] = 0;
    return s->data;
}

/* switch on a string: 1 if s holds exactly the len bytes at bytes (a case's literal). */
i32 vizc_str_equals(const vizc_str* s, const char* bytes, u64 len) {
    if ((u64)s->size != len) return 0;
    return len == 0 || memcmp(s->data, bytes, (usize)len) == 0;
}

/* s.endswith(suffix): 1 if s's last len bytes are suffix's (an empty suffix always matches). */
i32 vizc_str_endswith(const vizc_str* s, const char* suffix, u64 len) {
    u64 n = (u64)s->size;
    if (len > n) return 0;
    return memcmp(s->data + (n - len), suffix, (usize)len) == 0;
}

i32 vizc_str_endswith_str(const vizc_str* s, const vizc_str* suffix) {
    return vizc_str_endswith(s, suffix->data, (u64)suffix->size);
}

/* The string methods below are calls that Sema makes (kStringCalls). They only read their arguments: a literal
   argument is a vizc_str that points at the program's constant. A result is a new string. */

_Bool vizc_str_same(const vizc_str* a, const vizc_str* b) { /* a == b */
    return vizc_str_equals(a, b->data, (u64)b->size) != 0;
}

static char str_to_lower(char c) { return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c; }

_Bool vizc_str_equals_ignore_case(const vizc_str* a, const vizc_str* b) { /* of ASCII letters */
    if (a->size != b->size) return 0;
    for (i32 i = 0; i < a->size; ++i)
        if (str_to_lower(a->data[i]) != str_to_lower(b->data[i])) return 0;
    return 1;
}

/* The index of the first c at or after from, or -1. A negative from is 0. */
i32 vizc_str_find_char(const vizc_str* s, u8 c, i32 from) {
    for (i32 i = from < 0 ? 0 : from; i < s->size; ++i)
        if ((u8)s->data[i] == c) return i;
    return -1;
}

/* The same for a string. An empty one is found where the search starts, if that's in s or at its end. */
i32 vizc_str_find(const vizc_str* s, const vizc_str* text, i32 from) {
    if (from < 0) from = 0;
    if (text->size == 0) return from <= s->size ? from : -1;
    for (i32 i = from; i <= s->size - text->size; ++i)
        if (s->data[i] == text->data[0] && memcmp(s->data + i, text->data, (usize)text->size) == 0) return i;
    return -1;
}

_Bool vizc_str_contains(const vizc_str* s, const vizc_str* text) { return vizc_str_find(s, text, 0) >= 0; }
_Bool vizc_str_contains_char(const vizc_str* s, u8 c) { return vizc_str_find_char(s, c, 0) >= 0; }

_Bool vizc_str_starts_with(const vizc_str* s, const vizc_str* prefix) {
    return prefix->size <= s->size && (prefix->size == 0 || memcmp(s->data, prefix->data, (usize)prefix->size) == 0);
}

vizc_str vizc_str_upper(const vizc_str* s) { /* ASCII a-z become A-Z */
    vizc_str out;
    vizc_str_copy(&out, s);
    for (i32 i = 0; i < out.size; ++i)
        if (out.data[i] >= 'a' && out.data[i] <= 'z') out.data[i] = (char)(out.data[i] - 32);
    return out;
}

/* Bytes start to end - 1, as much of them as there is. */
vizc_str vizc_str_substring(const vizc_str* s, i32 start, i32 end) {
    vizc_str out = {0};
    if (start < 0) start = 0;
    if (end > s->size) end = s->size;
    if (start < end) vizc_str_set(&out, s->data + start, (u64)(end - start));
    return out;
}

static int str_is_space(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }

vizc_str vizc_str_trim(const vizc_str* s) { /* without the spaces, tabs and line ends around it */
    i32 start = 0, end = s->size;
    while (start < end && str_is_space(s->data[start])) ++start;
    while (end > start && str_is_space(s->data[end - 1])) --end;
    return vizc_str_substring(s, start, end);
}

vizc_str vizc_str_replace_char(const vizc_str* s, u8 from, u8 to) {
    vizc_str out;
    vizc_str_copy(&out, s);
    for (i32 i = 0; i < out.size; ++i)
        if ((u8)out.data[i] == from) out.data[i] = (char)to;
    return out;
}

/* Every `from`, left to right, becomes `to`. An empty `from` changes nothing. */
vizc_str vizc_str_replace(const vizc_str* s, const vizc_str* from, const vizc_str* to) {
    vizc_str out = {0};
    i32 at = 0, next;
    while (from->size > 0 && (next = vizc_str_find(s, from, at)) >= 0) {
        vizc_str_append(&out, s->data + at, (u64)(next - at));
        vizc_str_append(&out, to->data, (u64)to->size);
        at = next + from->size;
    }
    vizc_str_append(&out, s->data + at, (u64)(s->size - at));
    return out;
}

/* The parts of s around each separator, as an array<string>: one more than there are separators, so "a,,b," gives
   "a", "", "b" and "", and an empty s one empty part. An empty separator doesn't split. */
vizc_arr vizc_str_split(const vizc_str* s, const vizc_str* separator) {
    i32 count = 1, at = 0, next;
    if (separator->size > 0)
        for (; (next = vizc_str_find(s, separator, at)) >= 0; at = next + separator->size) ++count;
    vizc_arr parts;
    vizc_arr_init(&parts, count, sizeof(vizc_str));
    vizc_str* part = (vizc_str*)parts.data;
    at = 0;
    for (i32 i = 0; i < count; ++i) {
        i32 end = i + 1 < count ? vizc_str_find(s, separator, at) : s->size;
        vizc_str_set(&part[i], s->data + at, (u64)(end - at));
        at = end + separator->size;
    }
    return parts;
}

vizc_arr vizc_str_split_char(const vizc_str* s, u8 separator) {
    char c = (char)separator;
    vizc_str text = {1, 0, &c};
    return vizc_str_split(s, &text);
}

/* The whole number at the start of s, after any spaces, or 0 if there isn't one. One that doesn't fit becomes the
   nearest that does. */
static i64 str_to_int(const vizc_str* s, i64 low, i64 high) {
    i32 i = 0;
    while (i < s->size && str_is_space(s->data[i])) ++i;
    int negative = i < s->size && s->data[i] == '-';
    if (i < s->size && (s->data[i] == '-' || s->data[i] == '+')) ++i;
    u64 limit = negative ? 0 - (u64)low : (u64)high, v = 0;
    for (; i < s->size && s->data[i] >= '0' && s->data[i] <= '9'; ++i) {
        u64 digit = (u64)(s->data[i] - '0');
        if (v > (limit - digit) / 10) return negative ? low : high;
        v = v * 10 + digit;
    }
    return negative ? (i64)(0 - v) : (i64)v;
}

i32 vizc_str_to_i32(const vizc_str* s) { return (i32)str_to_int(s, -2147483647 - 1, 2147483647); }
i64 vizc_str_to_i64(const vizc_str* s) { return str_to_int(s, -9223372036854775807LL - 1, 9223372036854775807LL); }

/* Whole numbers of up to 2048 bits, for decimal_to_double. Lowest 32 bits first. */
enum { BIG_WORDS = 64 };
typedef struct rt_big { u32 w[BIG_WORDS]; } rt_big;

static void big_mul_add(rt_big* b, u32 mul, u32 add) {
    u64 carry = add;
    for (int i = 0; i < BIG_WORDS; ++i) {
        carry += (u64)b->w[i] * mul;
        b->w[i] = (u32)carry;
        carry >>= 32;
    }
}

static int big_bits(const rt_big* b) {
    for (int i = BIG_WORDS - 1; i >= 0; --i)
        if (b->w[i]) return i * 32 + 32 - __builtin_clz(b->w[i]);
    return 0;
}

static void big_shift_up(rt_big* b, int n) {
    int words = n / 32, bits = n % 32;
    for (int i = BIG_WORDS - 1; i >= 0; --i) {
        u64 v = i >= words ? (u64)b->w[i - words] << 32 : 0;
        if (i > words) v |= b->w[i - words - 1];
        b->w[i] = (u32)((v << bits) >> 32);
    }
}

/* b -= x if b >= x, and says whether it was. */
static int big_take(rt_big* b, const rt_big* x) {
    int i = BIG_WORDS - 1;
    while (i > 0 && b->w[i] == x->w[i]) --i;
    if (b->w[i] < x->w[i]) return 0;
    i64 borrow = 0;
    for (i = 0; i < BIG_WORDS; ++i) {
        borrow += (i64)b->w[i] - (i64)x->w[i];
        b->w[i] = (u32)borrow;
        borrow >>= 32;
    }
    return 1;
}

/* digits * 10^exp10, rounded to the nearest double (halves to even). */
static double decimal_to_double(const char* digits, int count, int exp10) {
    static const double tens[] = {1e0,  1e1,  1e2,  1e3,  1e4,  1e5,  1e6,  1e7,  1e8,  1e9,  1e10, 1e11,
                                  1e12, 1e13, 1e14, 1e15, 1e16, 1e17, 1e18, 1e19, 1e20, 1e21, 1e22};
    if (count == 0 || exp10 + count < -330) return 0.0;
    union { u64 u; double d; } out;
    out.u = 0x7FFull << 52; /* infinity */
    if (exp10 + count > 310) return out.d;
    if (count <= 15 && exp10 >= -22 && exp10 <= 22) { /* both numbers are exact, so one operation rounds correctly */
        u64 v = 0;
        for (int i = 0; i < count; ++i) v = v * 10 + (u64)(digits[i] - '0');
        return exp10 < 0 ? (double)v / tens[-exp10] : (double)v * tens[exp10];
    }
    /* num / den, whose quotient is worked out a bit at a time, from the highest */
    rt_big num = {{0}}, den = {{1}};
    for (int i = 0; i < count; ++i) big_mul_add(&num, 10, (u32)(digits[i] - '0'));
    for (int i = 0; i < exp10; ++i) big_mul_add(&num, 10, 0);
    for (int i = 0; i < -exp10; ++i) big_mul_add(&den, 10, 0);
    int exp2 = big_bits(&num) - big_bits(&den); /* 2^(exp2-1) < num/den < 2^(exp2+1) */
    if (exp2 > 0) big_shift_up(&den, exp2);
    else if (exp2 < 0) big_shift_up(&num, -exp2);
    if (!big_take(&num, &den)) { /* so that the first bit is a 1 */
        --exp2;
        big_shift_up(&num, 1);
        big_take(&num, &den);
    }
    if (exp2 < -1075) return 0.0;
    int bits = exp2 >= -1022 ? 53 : exp2 + 1075; /* fewer for the tiny ones (subnormals) */
    u64 m = 1;
    for (int i = 1; i < bits; ++i) {
        big_shift_up(&num, 1);
        m = m * 2 + (u64)big_take(&num, &den);
    }
    if (bits == 0) { /* between a half of the smallest number and all of it */
        out.u = big_bits(&num) > 0;
        return out.d;
    }
    big_shift_up(&num, 1);
    if (big_take(&num, &den) && (big_bits(&num) > 0 || (m & 1))) ++m;
    out.u = exp2 >= -1022 ? ((u64)(exp2 + 1022) << 52) + m : m; /* m's top bit, or a carry, adds to the exponent */
    if (out.u > 0x7FFull << 52) out.u = 0x7FFull << 52;
    return out.d;
}

/* The decimal number at the start of s (-1.5e3), after any spaces, or 0 if there isn't one. */
double vizc_str_to_f64(const vizc_str* s) {
    char digits[40]; /* more digits than this only matter in whether they're all 0 */
    int count = 0, exp10 = 0, point = 0, any = 0;
    i32 i = 0, n = s->size;
    while (i < n && str_is_space(s->data[i])) ++i;
    int negative = i < n && s->data[i] == '-';
    if (i < n && (s->data[i] == '-' || s->data[i] == '+')) ++i;
    for (; i < n; ++i) {
        char c = s->data[i];
        if (c == '.' && !point) { point = 1; continue; }
        if (c < '0' || c > '9') break;
        any = 1;
        if (count == 0 && c == '0') { exp10 -= point; continue; }
        if (count < 39) { digits[count++] = c; exp10 -= point; continue; }
        if (count == 39) digits[count++] = '0', exp10 -= 1;
        if (c != '0') digits[39] = '1';
        if (!point) ++exp10;
    }
    if (any && i + 1 < n && (s->data[i] == 'e' || s->data[i] == 'E')) {
        i32 k = i + 1;
        int down = s->data[k] == '-', e = 0;
        if (s->data[k] == '-' || s->data[k] == '+') ++k;
        for (; k < n && s->data[k] >= '0' && s->data[k] <= '9'; ++k)
            if (e < 100000000) e = e * 10 + (s->data[k] - '0');
        exp10 += down ? -e : e;
    }
    double v = decimal_to_double(digits, count, exp10);
    return negative && any ? -v : v;
}

float vizc_str_to_f32(const vizc_str* s) { return (float)vizc_str_to_f64(s); }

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
 *   bytes 16..23: manage function, which copies or frees captures that own memory; null if none do
 *   bytes 24..31: action, the lambda's code, called with the captures as its first argument
 * vizcomp emits the creation and the calls inline and uses the functions below for the rest.
 */

typedef struct vizc_fn {
    u8 data[16];
    void (*manage)(void* captures, const void* from); /* from: make captures a copy of it; null: free what they own */
    void* action;
} vizc_fn;

#define VIZC_FN_INLINE 0xff

/* --------------------------------------------------------------- new and delete */
/*
 * Release builds: new T is a zeroed heap block and delete frees it.
 * Debug builds put a 48-byte header in front of each block: a magic number (live or deleted), the size, what made
 * it ("Item made with new at file.vc(12,5)") and links in a list of live blocks, for the leak report at exit.
 * delete checks the header first, so deleting twice, or deleting something new didn't make, stops with a message.
 * A deleted block is filled with 0xDD and kept for a while (the last 64), so a second delete still finds its header.
 */
void* vizc_new(u64 size) {
    void* p = rt_alloc(size);
    memset(p, 0, (usize)size);
    return p;
}

void vizc_delete(void* p) { rt_free(p); }

typedef struct vizc_new_hdr {
    u64 magic;
    u64 size;
    const char* what;
    struct vizc_new_hdr* prev;
    struct vizc_new_hdr* next;
    const void* type; /* its reflect_type, with --profile (the inspector's heap view); else null */
} vizc_new_hdr;

#define NEW_LIVE 0x4c5649435a4956ull /* "VIZCIVL" */
#define NEW_DEAD 0x44454c45544544ull /* "DETELED" */
#define NEW_KEEP 64

static vizc_new_hdr* rt_new_live;
static void* rt_new_lock; /* an SRWLOCK guarding the live list and the kept blocks */
static vizc_new_hdr* rt_new_kept[NEW_KEEP];
static u32 rt_new_next_kept;

static void rt_say(const char* s) {
    usize n = 0;
    while (s[n]) ++n;
    rt_write(s, n);
}

void* vizc_new_dbg(u64 size, const char* what, const void* type) {
    vizc_new_hdr* h = (vizc_new_hdr*)rt_alloc(sizeof(vizc_new_hdr) + size);
    memset(h, 0, sizeof(vizc_new_hdr) + (usize)size);
    h->magic = NEW_LIVE;
    h->size = size;
    h->what = what;
    h->type = type;
    AcquireSRWLockExclusive(&rt_new_lock);
    h->next = rt_new_live;
    if (rt_new_live) rt_new_live->prev = h;
    rt_new_live = h;
    ReleaseSRWLockExclusive(&rt_new_lock);
    return h + 1;
}

/* Called before anything the object owns is freed: stops if p isn't a live block made with new. */
void vizc_delete_check(void* p, const char* where) {
    if (!p) return;
    vizc_new_hdr* h = (vizc_new_hdr*)p - 1;
    /* A block of the process heap first, so reading the header of a local or global can't fault. */
    int onHeap = HeapValidate(GetProcessHeap(), 0, h);
    if (onHeap && h->magic == NEW_LIVE) return;
    rt_say("vizc: ");
    rt_say(where);
    if (onHeap && h->magic == NEW_DEAD) {
        rt_say(": the object was deleted already (");
        rt_say(h->what);
        rt_say(")\n");
    } else {
        rt_say(": the object wasn't made with new\n");
    }
    ExitProcess(3);
}

void vizc_delete_dbg(void* p) {
    if (!p) return;
    vizc_new_hdr* h = (vizc_new_hdr*)p - 1;
    AcquireSRWLockExclusive(&rt_new_lock);
    if (h->prev) h->prev->next = h->next;
    else rt_new_live = h->next;
    if (h->next) h->next->prev = h->prev;
    h->magic = NEW_DEAD;
    memset(p, 0xDD, (usize)h->size);
    __atomic_fetch_sub(&rt_live_blocks, 1, __ATOMIC_RELAXED); /* deleted, as far as heapAllocations() is concerned */
    vizc_new_hdr* old = rt_new_kept[rt_new_next_kept];
    if (old) HeapFree(GetProcessHeap(), 0, old);
    rt_new_kept[rt_new_next_kept] = h;
    rt_new_next_kept = (rt_new_next_kept + 1) % NEW_KEEP;
    ReleaseSRWLockExclusive(&rt_new_lock);
}

/* At exit from main: the new objects never deleted. */
static int rt_starts(const char* s, const char* prefix) {
    while (*prefix)
        if (*s++ != *prefix++) return 0;
    return 1;
}

void vizc_new_report(void) {
    AcquireSRWLockExclusive(&rt_new_lock);
    for (vizc_new_hdr* h = rt_new_live; h; h = h->next) {
        rt_say("vizc: leaked ");
        if (h->type && rt_starts(h->what, "made with new(type)")) { /* named by its type, which only the header knows */
            const vizc_reflect_type* t = (const vizc_reflect_type*)h->type;
            rt_write(t->name.data, (usize)t->name.size);
            rt_say(" ");
        }
        rt_say(h->what);
        rt_say("\n");
    }
    ReleaseSRWLockExclusive(&rt_new_lock);
}
/* Number of heap blocks (strings and lambda captures) currently allocated; 0 once all are released. */
i32 heapAllocations(void) { return __atomic_load_n(&rt_live_blocks, __ATOMIC_RELAXED); }

void* vizc_fn_alloc(u64 size) { return rt_alloc(size); }

/* The action of a function value that was never given a lambda. */
void vizc_fn_empty(void) {
    rt_write("vizc: called an empty function value\n", 37);
    ExitProcess(3);
}

static int fn_on_heap(const vizc_fn* f) { return f->data[15] != VIZC_FN_INLINE; }
static void* fn_heap_block(const vizc_fn* f) { return *(void* const*)f->data; }
#ifdef VIZC_AMIGA /* big endian: the size is stored << 8, so that its low byte isn't taken for the marker */
static u64 fn_heap_size(const vizc_fn* f) { return *(const u64*)(f->data + 8) >> 8; }
#else
static u64 fn_heap_size(const vizc_fn* f) { return *(const u64*)(f->data + 8); }
#endif

static void fn_set_empty(vizc_fn* f) {
    memset(f, 0, sizeof *f);
    f->data[15] = VIZC_FN_INLINE;
    f->action = (void*)vizc_fn_empty;
}

/* Frees what the captures own and a heap block, and leaves f empty. */
void vizc_fn_release(vizc_fn* f) {
    void* captures = fn_on_heap(f) ? fn_heap_block(f) : (void*)f->data;
    if (f->manage && captures) f->manage(captures, 0);
    if (fn_on_heap(f) && captures) {
        rt_free(captures);
    }
    fn_set_empty(f);
}

/* dst = copy of src, where dst holds nothing that needs releasing. Heap captures are duplicated, with whatever they own
   (captures that own memory are always on the heap, as a string alone is 16 bytes). */
void vizc_fn_copy(vizc_fn* dst, const vizc_fn* src) {
    memcpy(dst, src, sizeof *dst);
    if (fn_on_heap(src) && fn_heap_block(src)) {
        u64 size = fn_heap_size(src);
        void* block = vizc_fn_alloc(size);
        if (src->manage) src->manage(block, fn_heap_block(src));
        else memcpy(block, fn_heap_block(src), (usize)size);
        *(void**)dst->data = block;
    }
}

/* dst = src, where dst already holds a value. */
void vizc_fn_assign(vizc_fn* dst, const vizc_fn* src) {
    if (dst == src) return;
    vizc_fn_release(dst);
    vizc_fn_copy(dst, src);
}

/* ------------------------------------------------------------------- filesystem */
/* file_open, dir_open and the rest depend on the operating system, so each one has its own file with the
   same functions. */
#ifdef VIZC_AMIGA
#include "amiga/vizrt_fs_amiga.c"
#else
#include "vizrt_fs_win32.c"
#endif

/* --------------------------------------------------------------- threads and sync */
/*
 * mutex: an SRWLOCK. semaphore: an SRWLOCK, a condition variable, the count and the maximum (0: no limit).
 * thread: a pointer to a vizc_thread_rec, made by start and freed (after joining) when the thread variable is
 * dropped. Each thread's thread_context is in its record; thread_context.current() finds it through a TLS slot.
 * The main thread's context is rt_main_ctx (index 0, "main"). atomic<T> and atomic_flag are compiled inline.
 */


static void rt_wait_mark(const char* what, const void* obj); /* the inspector's view of waits, below */

typedef struct vizc_sem {
    void* lock;
    void* cv;
    i32 count;
    i32 max;
} vizc_sem;

void vizc_sem_signal(vizc_sem* s, i32 n) {
    if (n <= 0) return;
    AcquireSRWLockExclusive(&s->lock);
    i64 c = (i64)s->count + n;
    if (s->max > 0 && c > s->max) c = s->max;
    s->count = (i32)c;
    ReleaseSRWLockExclusive(&s->lock);
    if (n == 1) WakeConditionVariable(&s->cv);
    else WakeAllConditionVariable(&s->cv);
}

/* Takes one from the count, waiting until there is one. ms < 0 waits for ever; otherwise returns 0 after ms. */
i32 vizc_sem_wait(vizc_sem* s, i32 ms) {
    u64 start = ms >= 0 ? GetTickCount64() : 0;
    AcquireSRWLockExclusive(&s->lock);
    if (s->count <= 0) rt_wait_mark("semaphore", s);
    while (s->count <= 0) {
        u32 wait = INFINITE;
        if (ms >= 0) {
            u64 gone = GetTickCount64() - start;
            if (gone >= (u64)ms) {
                ReleaseSRWLockExclusive(&s->lock);
                rt_wait_mark(0, 0);
                return 0;
            }
            wait = (u32)((u64)ms - gone);
        }
        SleepConditionVariableSRW(&s->cv, &s->lock, wait, 0);
    }
    --s->count;
    ReleaseSRWLockExclusive(&s->lock);
    rt_wait_mark(0, 0);
    return 1;
}

typedef struct vizc_pointer {
    void* object;
    const void* type;
} vizc_pointer;

/* new(type): a new object of a type known only when the program runs, zeroed and then given its default value by the
   reflect_type's $init, as a pointer typed `type`. Empty if `type` is empty or can't be made. `header`: made like new T
   in --debug and --profile builds (vizc_new_dbg), with the type recorded for the leak report and the inspector. */
void vizc_new_typed(vizc_pointer* out, const vizc_reflect_type* type, const char* what, i32 header) {
    out->object = 0;
    out->type = 0;
    if (!type || !type->init) return;
    u64 size = type->size > 0 ? (u64)type->size : 1;
    void* p = header ? vizc_new_dbg(size, what, type) : vizc_new(size);
    type->init(p);
    out->object = p;
    out->type = type;
}

/* p.member(i): a pointer to field i of p's struct (or union), as p.type.members lists them, typed as the field. A
   reference field gives what it refers to. Empty if p is empty, isn't a struct, or has no field i. */
void vizc_ptr_member(vizc_pointer* out, const vizc_pointer* p, i32 i) {
    const vizc_reflect_type* t = (const vizc_reflect_type*)p->type;
    out->object = 0;
    out->type = 0;
    if (!p->object || !t || (t->type != 5 && t->type != 23) || i < 0 || i >= t->members.size) return;
    const vizc_reflect_member* m = (const vizc_reflect_member*)t->members.data + i;
    u8* at = (u8*)p->object + m->offset;
    if (m->isRef) at = *(u8**)at;
    if (!at) return;
    out->object = at;
    out->type = m->type;
}

/* p.item(i): a pointer to item i of p's static or dynamic array, typed as its items. Empty if p is empty, isn't an
   array, or i is out of range. */
void vizc_ptr_item(vizc_pointer* out, const vizc_pointer* p, i32 i) {
    const vizc_reflect_type* t = (const vizc_reflect_type*)p->type;
    out->object = 0;
    out->type = 0;
    if (!p->object || !t || !t->itemType || i < 0) return;
    u8* items;
    if (t->type == 8) { /* array<T,N> */
        if (i >= t->count) return;
        items = (u8*)p->object;
    } else if (t->type == 16) { /* array<T> */
        const vizc_arr_view* a = (const vizc_arr_view*)p->object;
        if (i >= a->size) return;
        items = (u8*)a->data;
    } else
        return;
    out->object = items + (usize)i * (usize)t->itemType->size;
    out->type = t->itemType;
}

#define VIZC_STACK_MAX 128

/* Starts laid out like VIZC's thread_context: i32 index; u32 os_id; string name; pointer user; VIZC only ever
   has a reference to one, so the runtime's own fields can follow: what the thread is waiting in, for the live
   inspector, and the link in the list of every context. */
typedef struct vizc_thread_ctx {
    i32 index;
    u32 os_id;
    vizc_str name;
    vizc_pointer user;
    const char* wait;       /* "mutex", "semaphore", "join", "sleep", "paused" while blocked there, else 0 */
    const void* waitOn;     /* the mutex, semaphore or thread record waited on */
    i32 finished;           /* a thread VIZC started that has returned */
    struct vizc_thread_ctx* nextCtx;
    /* --profile: the VIZC functions running on this thread, by id, outermost first, for the live inspector's call
       stacks. depth counts them all; only the first VIZC_STACK_MAX are kept. */
    i32 depth;
    i32 stack[VIZC_STACK_MAX];
    i64 inner[VIZC_STACK_MAX];                 /* the ticks spent so far in what each of them called */
    struct rt_call_edge* edge[VIZC_STACK_MAX]; /* the caller and callee pair of each call, or 0 */
    i32 halted;             /* stopped at a breakpoint, until the live inspector says to continue */
    i32 breakId;            /* the function it stopped in */
    void* const* frame;     /* while stopped: the addresses of its this (for a method) and parameters, in order */
    i32 frameCount;
} vizc_thread_ctx;

typedef struct vizc_thread_rec {
    HANDLE handle;
    vizc_thread_ctx ctx;
    void* method; /* t.start(w.run): run(self) */
    void* self;
    vizc_fn fn;   /* t.start(lambda): a copy of the function value */
    i32 isFn, returnsI32, result, done;
} vizc_thread_rec;

static u32 rt_tls = INFINITE;   /* the TLS slot holding each thread's vizc_thread_ctx* */
static i32 rt_next_index = 1;
static i32 rt_running;          /* threads started and not yet finished */
static vizc_thread_ctx rt_main_ctx;
/* Every thread context (main, threads VIZC started, C threads that asked for one), newest first, for the live
   inspector. A context is unlinked before it's freed. Guarded by rt_ctx_lock (an SRWLOCK). */
static vizc_thread_ctx* rt_ctx_list;
static void* rt_ctx_lock;

static void rt_ctx_link(vizc_thread_ctx* c) {
    AcquireSRWLockExclusive(&rt_ctx_lock);
    c->nextCtx = rt_ctx_list;
    rt_ctx_list = c;
    ReleaseSRWLockExclusive(&rt_ctx_lock);
}

static void rt_ctx_unlink(vizc_thread_ctx* c) {
    AcquireSRWLockExclusive(&rt_ctx_lock);
    for (vizc_thread_ctx** at = &rt_ctx_list; *at; at = &(*at)->nextCtx)
        if (*at == c) {
            *at = c->nextCtx;
            break;
        }
    ReleaseSRWLockExclusive(&rt_ctx_lock);
}

/* Before main: the TLS slot and the main thread's context. (Also called by the inspector, so only once.) */
void vizc_threads_init(void) {
    if (rt_tls != INFINITE) return;
    rt_tls = TlsAlloc();
    rt_main_ctx.os_id = GetCurrentThreadId();
    vizc_str_set(&rt_main_ctx.name, "main", 4);
    TlsSetValue(rt_tls, &rt_main_ctx);
    rt_ctx_link(&rt_main_ctx);
}

/* The running thread's context if it has one already (never makes one): for marking waits. */
static vizc_thread_ctx* rt_ctx_peek(void) {
    return rt_tls == INFINITE ? 0 : (vizc_thread_ctx*)TlsGetValue(rt_tls);
}

/* Marks the running thread as blocked in `what` on obj (what 0: running again), for the inspector. */
static void rt_wait_mark(const char* what, const void* obj) {
    vizc_thread_ctx* c = rt_ctx_peek();
    if (!c) return;
    c->waitOn = obj;
    __atomic_store_n(&c->wait, what, __ATOMIC_RELEASE);
}

/* The running thread's context. A thread VIZC didn't start (one a C library made) gets one of its own the first
   time it asks: a new index, an empty name. It's never freed (the thread's end isn't seen) and isn't counted by
   heapAllocations(). */
vizc_thread_ctx* vizc_thread_current(void) {
    vizc_thread_ctx* c = (vizc_thread_ctx*)TlsGetValue(rt_tls);
    if (c) return c;
    c = (vizc_thread_ctx*)HeapAlloc(GetProcessHeap(), 8 /* HEAP_ZERO_MEMORY */, sizeof *c);
    if (!c) return &rt_main_ctx;
    c->index = __atomic_fetch_add(&rt_next_index, 1, __ATOMIC_SEQ_CST);
    c->os_id = GetCurrentThreadId();
    TlsSetValue(rt_tls, c);
    rt_ctx_link(c);
    return c;
}

static u32 __stdcall rt_thread_main(void* p) {
    vizc_thread_rec* t = (vizc_thread_rec*)p;
    TlsSetValue(rt_tls, &t->ctx);
    i32 r = 0;
    if (t->isFn) {
        void* captures = fn_on_heap(&t->fn) ? fn_heap_block(&t->fn) : (void*)t->fn.data;
        if (t->returnsI32) r = ((i32(*)(void*))t->fn.action)(captures);
        else ((void (*)(void*))t->fn.action)(captures);
    } else {
        if (t->returnsI32) r = ((i32(*)(void*))t->method)(t->self);
        else ((void (*)(void*))t->method)(t->self);
    }
    t->result = r;
    t->ctx.finished = 1;
    __atomic_store_n(&t->done, 1, __ATOMIC_SEQ_CST);
    __atomic_fetch_sub(&rt_running, 1, __ATOMIC_SEQ_CST);
    return 0;
}

void vizc_thread_drop(vizc_thread_rec** slot);

static vizc_thread_rec* rt_thread_new(vizc_thread_rec** slot, i32 returnsI32, const vizc_str* name) {
    if (*slot) vizc_thread_drop(slot); /* starting a thread variable again waits for its last thread first */
    vizc_thread_rec* t = (vizc_thread_rec*)rt_alloc(sizeof *t);
    memset(t, 0, sizeof *t);
    t->ctx.index = __atomic_fetch_add(&rt_next_index, 1, __ATOMIC_SEQ_CST);
    t->returnsI32 = returnsI32;
    if (name) {
        vizc_str_copy(&t->ctx.name, name);
    } else { /* "thread N" */
        char buf[24] = "thread ";
        usize n = 7, d = 0;
        char digits[12];
        u32 v = (u32)t->ctx.index;
        do digits[d++] = (char)('0' + v % 10); while ((v /= 10) != 0);
        while (d) buf[n++] = digits[--d];
        vizc_str_set(&t->ctx.name, buf, n);
    }
    rt_ctx_link(&t->ctx);
    *slot = t;
    return t;
}

static void rt_thread_go(vizc_thread_rec* t) {
    __atomic_fetch_add(&rt_running, 1, __ATOMIC_SEQ_CST);
    u32 id = 0;
    t->handle = CreateThread(0, 0, rt_thread_main, t, 0, &id);
    if (!t->handle) {
        rt_write("vizc: couldn't start a thread\n", 30);
        ExitProcess(3);
    }
    t->ctx.os_id = id;
}

void vizc_thread_start(vizc_thread_rec** slot, void* method, void* self, i32 returnsI32, const vizc_str* name) {
    vizc_thread_rec* t = rt_thread_new(slot, returnsI32, name);
    t->method = method;
    t->self = self;
    rt_thread_go(t);
}

void vizc_thread_start_fn(vizc_thread_rec** slot, const vizc_fn* fn, i32 returnsI32, const vizc_str* name) {
    vizc_thread_rec* t = rt_thread_new(slot, returnsI32, name);
    t->isFn = 1;
    vizc_fn_copy(&t->fn, fn);
    rt_thread_go(t);
}

/* Waits for the thread to finish (ms < 0: for ever). 1 if it has (or none was started), 0 if ms ran out. */
i32 vizc_thread_join(vizc_thread_rec** slot, i32 ms) {
    vizc_thread_rec* t = *slot;
    if (!t) return 1;
    rt_wait_mark("join", t);
    i32 r = WaitForSingleObject(t->handle, ms < 0 ? INFINITE : (u32)ms) == 0;
    rt_wait_mark(0, 0);
    return r;
}

i32 vizc_thread_result(vizc_thread_rec** slot) { return *slot ? (*slot)->result : 0; }

i32 vizc_thread_running(vizc_thread_rec** slot) { return *slot && !__atomic_load_n(&(*slot)->done, __ATOMIC_SEQ_CST); }

/* A thread variable going out of scope (or deleted): wait for its thread, then free the record. */
void vizc_thread_drop(vizc_thread_rec** slot) {
    vizc_thread_rec* t = *slot;
    if (!t) return;
    rt_wait_mark("join", t);
    WaitForSingleObject(t->handle, INFINITE);
    rt_wait_mark(0, 0);
    rt_ctx_unlink(&t->ctx);
    CloseHandle(t->handle);
    vizc_str_release(&t->ctx.name);
    if (t->isFn) vizc_fn_release(&t->fn);
    rt_free(t);
    *slot = 0;
}

/*
 * A mutex is recursive: the thread holding it can lock it again, which only counts; it's released when the count
 * gets back to 0. owner is the holder's thread_context index + 1 (0: nobody). Only the holder ever writes owner
 * while it's held, so another thread reading it (atomically) can't mistake itself for the holder.
 */
typedef struct vizc_mutex {
    void* lock;
    i32 owner;
    i32 count;
} vizc_mutex;

void vizc_mutex_lock(vizc_mutex* m) {
    i32 me = vizc_thread_current()->index + 1;
    if (__atomic_load_n(&m->owner, __ATOMIC_RELAXED) == me) {
        ++m->count;
        return;
    }
    if (!TryAcquireSRWLockExclusive(&m->lock)) { /* held by another thread: show the wait */
        rt_wait_mark("mutex", m);
        AcquireSRWLockExclusive(&m->lock);
        rt_wait_mark(0, 0);
    }
    __atomic_store_n(&m->owner, me, __ATOMIC_RELAXED);
    m->count = 1;
}

i32 vizc_mutex_trylock(vizc_mutex* m) {
    i32 me = vizc_thread_current()->index + 1;
    if (__atomic_load_n(&m->owner, __ATOMIC_RELAXED) == me) {
        ++m->count;
        return 1;
    }
    if (!TryAcquireSRWLockExclusive(&m->lock)) return 0;
    __atomic_store_n(&m->owner, me, __ATOMIC_RELAXED);
    m->count = 1;
    return 1;
}

/* where (debug builds): "at file.vc(line,col)" for the message if this thread doesn't hold m. */
void vizc_mutex_unlock(vizc_mutex* m, const char* where) {
    vizc_thread_ctx* c = vizc_thread_current();
    if (__atomic_load_n(&m->owner, __ATOMIC_RELAXED) != c->index + 1 || m->count <= 0) {
        rt_write("vizc: thread '", 14);
        vizc_print_str(&c->name);
        rt_write("' unlocked a mutex it doesn't hold", 34);
        if (where) {
            rt_write(" ", 1);
            rt_say(where);
        }
        rt_write("\n", 1);
        ExitProcess(3);
    }
    if (--m->count == 0) {
        __atomic_store_n(&m->owner, 0, __ATOMIC_RELAXED);
        ReleaseSRWLockExclusive(&m->lock);
    }
}

/* When main returns: threads still running (in objects never deleted) finish first. */
void vizc_threads_wait(void) {
    while (__atomic_load_n(&rt_running, __ATOMIC_SEQ_CST) > 0) Sleep(1);
}

i32 cpu_count(void) {
    u32 n = GetActiveProcessorCount(0xFFFF); /* every processor group */
    return n ? (i32)n : 1;
}

#ifdef VIZC_AMIGA /* one CPU: what this thread is waiting for needs the others to run */
void cpu_pause(void) { SwitchToThread(); }
#else
void cpu_pause(void) { __builtin_ia32_pause(); }
#endif
void thread_yield(void) { SwitchToThread(); }
void sleep_ms(i32 ms) {
    rt_wait_mark("sleep", 0);
    Sleep(ms < 0 ? 0 : (u32)ms);
    rt_wait_mark(0, 0);
}

#ifndef VIZC_AMIGA
/* ----------------------------------------------------------------------- heat map */
/*
 * heat_map: an array<u8> with one byte per function, indexed by reflect_method.id. Programs built with --profile
 * set their function's byte to 255 each time it's called, and vizc_frame() counts every non-zero byte down by
 * one, so a byte says how many frames ago (255 - value) the function last ran, or 0 for not in the last 255.
 * Without --profile it stays empty. The buffer isn't counted by heapAllocations() and lives as long as the
 * program. Threads write their bytes without locks: a call that races with vizc_frame() may be counted down once.
 */
vizc_arr vizc_heat_map;

/* Before main, with --profile: count zeroed bytes. */
void vizc_heat_init(i32 count) {
    if (count <= 0) return;
    vizc_heat_map.data = HeapAlloc(GetProcessHeap(), 8 /* HEAP_ZERO_MEMORY */, (usize)count);
    if (!vizc_heat_map.data) return;
    vizc_heat_map.size = vizc_heat_map.capacity = count;
}

/*
 * profile_map: an array<i64> with one entry per function, like heat_map. Programs built with --profile add each
 * call's ticks (timer_now() at its exit minus at its entry) to vizc_profile_work, and vizc_frame() moves those
 * totals into profile_map and starts the next frame at 0. So profile_map holds the last completed frame: the
 * ticks spent in each function, callees included. Recursive calls count at every level. Without --profile it
 * stays empty.
 */
vizc_arr vizc_profile_map;
i64* vizc_profile_work;
/* call_map: an array<u32> beside profile_map, with --profile: each call adds one to its function's count in
   vizc_call_work, and vizc_frame() moves the counts into call_map and starts the next frame at 0. */
vizc_arr vizc_call_map;
u32* vizc_call_work;
/* spike_map: an array<i64> beside profile_map, with --profile: the most profile_map has held for each function since
   the program started or clear_spikes() was last called. vizc_frame() keeps it up to date. clear_spikes() can be
   called on any thread (the live inspector's does), so the entries are read and written atomically. */
vizc_arr vizc_spike_map;

/* --profile: one byte per function, set by the live inspector for a breakpoint there. */
u8* vizc_break_map;
static void rt_break_hit(vizc_thread_ctx* c, i32 id);

/* Beside vizc_profile_work, for the live inspector's "record": each function's ticks without those of the functions it
   called, and the heap blocks and bytes it allocated itself. */
static i64* rt_self_work;
static i64* rt_alloc_work;
static i64* rt_bytes_work;
static u8* rt_muted;    /* by id: functions the inspector has said not to time, as timing them takes longer than they do */
static i64 rt_probe_ns; /* what timing one call costs, measured before main */

u64 vizc_frames;

/* One append-only list per caller, then one for calls with no profiled caller (where a thread starts). Publish a new
   pair once across all threads. Entries live until process exit, so reading a snapshot needs no lock, even at a
   breakpoint. */
typedef struct rt_call_edge {
    struct rt_call_edge* next;
    i32 callee;
    u64 last_frame;
    i64 calls, ticks;         /* since the program started */
    i64 fromCalls, fromTicks; /* what those were when the recording started, */
    i64 toCalls, toTicks;     /* and when it ended */
} rt_call_edge;
static rt_call_edge** rt_edges;
static i32 rt_edge_count;
static i32 rt_edge_failed;

static rt_call_edge* rt_record_edge(i32 caller, i32 callee) {
    u64 frame = __atomic_load_n(&vizc_frames, __ATOMIC_RELAXED);
    rt_call_edge** slot = &rt_edges[caller];
    rt_call_edge* head = __atomic_load_n(slot, __ATOMIC_ACQUIRE);
    rt_call_edge* fresh = 0;
    for (;;) {
        for (rt_call_edge* e = head; e; e = e->next) {
            if (e->callee == callee) {
                // Only the first call per frame needs to write. A late worker cannot move time backwards.
                u64 prev = __atomic_load_n(&e->last_frame, __ATOMIC_RELAXED);
                while (prev < frame && !__atomic_compare_exchange_n(&e->last_frame, &prev, frame, 0,
                                                                   __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {}
                if (fresh) HeapFree(GetProcessHeap(), 0, fresh);
                return e;
            }
        }
        if (!fresh) {
            fresh = (rt_call_edge*)HeapAlloc(GetProcessHeap(), 8 /* HEAP_ZERO_MEMORY */, sizeof(rt_call_edge));
            if (!fresh) {
                __atomic_store_n(&rt_edge_failed, 1, __ATOMIC_RELAXED);
                return 0;
            }
            fresh->callee = callee;
            fresh->last_frame = frame;
        }
        fresh->next = head;
        if (__atomic_compare_exchange_n(slot, &head, fresh, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            if (caller < vizc_profile_map.size) __atomic_fetch_add(&rt_edge_count, 1, __ATOMIC_RELEASE);
            return fresh;
        }
    }
}

i64 vizc_profile_enter(i32 id);
void vizc_profile_exit(i32 id, i64 start);
i64 vizc_timer_now(void);
i64 timer_ticks_per_second(void);

/* Before main, with --profile: count zeroed entries in each. */
void vizc_profile_init(i32 count) {
    if (count <= 0) return;
    vizc_threads_init(); /* for the call stacks */
    vizc_break_map = (u8*)HeapAlloc(GetProcessHeap(), 8 /* HEAP_ZERO_MEMORY */, (usize)count);
    i64* work = (i64*)HeapAlloc(GetProcessHeap(), 8 /* HEAP_ZERO_MEMORY */, (usize)count * 8);
    void* shown = HeapAlloc(GetProcessHeap(), 8, (usize)count * 8);
    u32* calls = (u32*)HeapAlloc(GetProcessHeap(), 8, (usize)count * 4);
    void* callsShown = HeapAlloc(GetProcessHeap(), 8, (usize)count * 4);
    void* spikes = HeapAlloc(GetProcessHeap(), 8, (usize)count * 8);
    rt_muted = (u8*)HeapAlloc(GetProcessHeap(), 8, (usize)count);
    i64* more = (i64*)HeapAlloc(GetProcessHeap(), 8, (usize)count * 3 * 8);
    if (!work || !shown || !calls || !callsShown || !spikes || !more) return;
    rt_self_work = more;
    rt_alloc_work = more + count;
    rt_bytes_work = more + (usize)count * 2;
    vizc_profile_map.data = shown;
    vizc_profile_map.size = vizc_profile_map.capacity = count;
    vizc_profile_work = work;
    vizc_call_map.data = callsShown;
    vizc_call_map.size = vizc_call_map.capacity = count;
    vizc_call_work = calls;
    vizc_spike_map.data = spikes;
    vizc_spike_map.size = vizc_spike_map.capacity = count;
    /* What timing a call costs (without finding its caller's pair, so it's a little more), then as if it never ran. */
    enum { PROBES = 1000 };
    i64 from = vizc_timer_now();
    for (i32 i = 0; i < PROBES; ++i) vizc_profile_exit(0, vizc_profile_enter(0));
    rt_probe_ns = (vizc_timer_now() - from) * (1000000000 / PROBES) / timer_ticks_per_second();
    work[0] = more[0] = 0;
    calls[0] = 0;
    rt_edges = (rt_call_edge**)HeapAlloc(GetProcessHeap(), 8, ((usize)count + 1) * sizeof(*rt_edges));
}

/* --profile: at the start of every function. Counts the call, puts it on the thread's call stack, and returns the
   time, for vizc_profile_exit. */
i64 vizc_profile_enter(i32 id) {
    if (rt_muted && __atomic_load_n(&rt_muted[id], __ATOMIC_RELAXED)) return 0; /* as if it were part of its caller */
    if (vizc_call_work) __atomic_fetch_add(&vizc_call_work[id], 1, __ATOMIC_RELAXED);
    vizc_thread_ctx* c = vizc_thread_current();
    rt_call_edge* e = 0;
    if (rt_edges && c->depth >= 0 && c->depth <= VIZC_STACK_MAX) {
        e = rt_record_edge(c->depth > 0 ? c->stack[c->depth - 1] : vizc_profile_map.size, id);
        if (e) __atomic_fetch_add(&e->calls, 1, __ATOMIC_RELAXED);
    }
    if (c->depth >= 0 && c->depth < VIZC_STACK_MAX) {
        c->stack[c->depth] = id;
        c->inner[c->depth] = 0;
        c->edge[c->depth] = e;
    }
    ++c->depth;
    return vizc_timer_now();
}

/* --profile: at every return. Adds the time since vizc_profile_enter, atomically, since a function can run on several
   threads at once, and takes the call off the thread's stack. */
void vizc_profile_exit(i32 id, i64 start) {
    if (start == 0) return; /* it was muted when it was called */
    i64 took = vizc_timer_now() - start;
    if (vizc_profile_work) __atomic_fetch_add(&vizc_profile_work[id], took, __ATOMIC_RELAXED);
    vizc_thread_ctx* c = rt_ctx_peek();
    if (!c || c->depth <= 0) return;
    i32 d = --c->depth;
    if (d > 0 && d <= VIZC_STACK_MAX) c->inner[d - 1] += took;
    if (d >= VIZC_STACK_MAX) return; /* too deep to know what it called: it's in none of the self times */
    if (rt_self_work) __atomic_fetch_add(&rt_self_work[id], took - c->inner[d], __ATOMIC_RELAXED);
    if (c->edge[d]) __atomic_fetch_add(&c->edge[d]->ticks, took, __ATOMIC_RELAXED);
}

#ifdef VIZC_PROFILE
/* A heap block (a string's, array's, hashtable's or lambda's, or a new object) is counted for the function running. */
static void rt_count_alloc(u64 size) {
    if (!rt_alloc_work) return;
    vizc_thread_ctx* c = rt_ctx_peek();
    if (!c || c->depth <= 0 || c->depth > VIZC_STACK_MAX) return;
    i32 id = c->stack[c->depth - 1];
    __atomic_fetch_add(&rt_alloc_work[id], 1, __ATOMIC_RELAXED);
    __atomic_fetch_add(&rt_bytes_work[id], (i64)size, __ATOMIC_RELAXED);
}
#endif

/*
 * Recording, for the live inspector: "record 300" adds up the next 300 whole frames, so nothing is missed between two
 * looks at profile_map. It keeps how long each frame took, each function's totals, and everything about the slowest few
 * frames. vizc_frame() does the adding, holding rt_rec_lock, and the inspector reads it only once it's done.
 */
#define REC_FRAMES 36000 /* 10 minutes at 60 frames a second */
#define REC_WORST 5
enum { REC_NONE, REC_ARMED, REC_ON, REC_DONE };              /* armed: it starts with the next frame */
enum { REC_TICKS, REC_SELF, REC_CALLS, REC_ALLOCS, REC_BYTES, REC_KINDS };
typedef struct rt_recorder {
    i32 state, want, frames;
    i64* frameTicks;         /* [REC_FRAMES] */
    i64* most;               /* by id: its longest frame */
    i64* totals;             /* [REC_KINDS][functions] */
    i64* now;                /* the same, of the frame just ended */
    i32 worst;               /* how many of these there are, slowest first */
    i32 worstFrame[REC_WORST];
    i64* worstData[REC_WORST];
} rt_recorder;
static rt_recorder rt_rec;
static void* rt_rec_lock; /* an SRWLOCK */
static i64 rt_frame_start;

/* Where each pair's counts are as a recording starts (end 0) or ends (end 1). */
static void rt_rec_edges(i32 end) {
    if (!rt_edges) return;
    for (i32 i = 0; i <= vizc_profile_map.size; ++i)
        for (rt_call_edge* e = __atomic_load_n(&rt_edges[i], __ATOMIC_ACQUIRE); e; e = e->next) {
            i64 calls = __atomic_load_n(&e->calls, __ATOMIC_RELAXED), ticks = __atomic_load_n(&e->ticks, __ATOMIC_RELAXED);
            if (end) e->toCalls = calls, e->toTicks = ticks;
            else e->fromCalls = calls, e->fromTicks = ticks;
        }
}

/* The frame that has just ended, whose counts are in rt_rec.now. */
static void rt_rec_frame(i64 took) {
    rt_recorder* r = &rt_rec;
    usize n = (usize)vizc_profile_map.size;
    AcquireSRWLockExclusive(&rt_rec_lock);
    if (r->state == REC_ARMED) { /* that was the end of a frame it saw only part of */
        rt_rec_edges(0);
        r->state = REC_ON;
    } else if (r->state == REC_ON) {
        for (usize i = 0; i < n * REC_KINDS; ++i) r->totals[i] += r->now[i];
        for (usize i = 0; i < n; ++i)
            if (r->now[i] > r->most[i]) r->most[i] = r->now[i];
        i32 at = r->worst;
        while (at > 0 && r->frameTicks[r->worstFrame[at - 1]] < took) --at;
        if (at < REC_WORST) { /* the slowest are in order: those after it move down, and the last one's buffer is used again */
            i32 last = r->worst < REC_WORST ? r->worst++ : REC_WORST - 1;
            i64* data = r->worstData[last];
            for (i32 i = last; i > at; --i) {
                r->worstFrame[i] = r->worstFrame[i - 1];
                r->worstData[i] = r->worstData[i - 1];
            }
            r->worstFrame[at] = r->frames;
            r->worstData[at] = data;
            memcpy(data, r->now, n * REC_KINDS * 8);
        }
        r->frameTicks[r->frames++] = took;
        if (r->frames >= r->want) {
            rt_rec_edges(1);
            r->state = REC_DONE;
        }
    }
    ReleaseSRWLockExclusive(&rt_rec_lock);
}

/* --profile: a function with a breakpoint calls this once its parameters are in their slots. frame holds
   the addresses of its this and parameters, for the inspector's "locals". */
void vizc_break_frame(i32 id, void* const* frame, i32 count) {
    vizc_thread_ctx* c = vizc_thread_current();
    c->frame = frame;
    c->frameCount = count;
    rt_break_hit(c, id);
    c->frame = 0;
    c->frameCount = 0;
}

void clear_spikes(void) {
    i64* spikes = (i64*)vizc_spike_map.data;
    for (i32 i = 0; i < vizc_spike_map.size; ++i) __atomic_store_n(&spikes[i], 0, __ATOMIC_RELAXED);
}

/* The frame count, and the live inspector's pause: while paused, vizc_frame() waits (see vizrt_inspect.c). */
i32 vizc_inspect_pause;
static void rt_inspect_paused(void);

/* A counter's value, and 0 in its place. Most functions don't run in most frames, and looking costs less than swapping. */
static i64 rt_take(i64* counter) {
    return __atomic_load_n(counter, __ATOMIC_RELAXED) ? __atomic_exchange_n(counter, 0, __ATOMIC_RELAXED) : 0;
}

void vizc_frame(void) {
    __atomic_fetch_add(&vizc_frames, 1, __ATOMIC_RELAXED);
    i64 now = vizc_timer_now();
    i64 took = now - rt_frame_start;
    if (__atomic_load_n(&vizc_inspect_pause, __ATOMIC_ACQUIRE)) {
        rt_inspect_paused();
        now = vizc_timer_now(); /* the pause is in neither frame */
    }
    rt_frame_start = now;
    u8* h = (u8*)vizc_heat_map.data;
    for (i32 i = 0; i < vizc_heat_map.size; ++i)
        if (h[i]) --h[i];
    if (!vizc_profile_work) return;
    i64* shown = (i64*)vizc_profile_map.data;
    i64* spikes = (i64*)vizc_spike_map.data;
    u32* calls = (u32*)vizc_call_map.data;
    i32 n = vizc_profile_map.size;
    i32 state = __atomic_load_n(&rt_rec.state, __ATOMIC_ACQUIRE);
    i64* rec = state == REC_ARMED || state == REC_ON ? rt_rec.now : 0;
    for (i32 i = 0; i < n; ++i) {
        shown[i] = rt_take(&vizc_profile_work[i]);
        if (shown[i] > __atomic_load_n(&spikes[i], __ATOMIC_RELAXED)) __atomic_store_n(&spikes[i], shown[i], __ATOMIC_RELAXED);
        calls[i] = __atomic_load_n(&vizc_call_work[i], __ATOMIC_RELAXED) ? __atomic_exchange_n(&vizc_call_work[i], 0, __ATOMIC_RELAXED) : 0;
        i64 self = rt_take(&rt_self_work[i]), allocs = rt_take(&rt_alloc_work[i]), bytes = rt_take(&rt_bytes_work[i]);
        if (!rec) continue;
        rec[i] = shown[i];
        rec[i + (usize)n * REC_SELF] = self;
        rec[i + (usize)n * REC_CALLS] = calls[i];
        rec[i + (usize)n * REC_ALLOCS] = allocs;
        rec[i + (usize)n * REC_BYTES] = bytes;
    }
    if (rec) rt_rec_frame(took);
}

/* ------------------------------------------------------------------- timers */

__declspec(dllimport) int __stdcall QueryPerformanceCounter(i64* count);
__declspec(dllimport) int __stdcall QueryPerformanceFrequency(i64* frequency);

i64 vizc_timer_now(void) {
    i64 t = 0;
    QueryPerformanceCounter(&t);
    return t;
}

i64 timer_now(void) { return vizc_timer_now(); }

i64 timer_ticks_per_second(void) {
    static i64 frequency; /* fixed at boot, so read once */
    if (!frequency) QueryPerformanceFrequency(&frequency);
    return frequency;
}

/* ------------------------------------------------------------------ command line */
/*
 * i32 main(array<string> args): the entry point vizcomp emits calls vizc_args_init before main and
 * vizc_args_free after it. args[0] is the program as it was started, then one string (UTF-8, no 0 terminator)
 * per argument, split by the rules the Microsoft C runtime uses: spaces and tabs separate arguments unless
 * they're inside "double quotes"; \" is a literal quote; backslashes are literal unless they come before a
 * quote, where each pair of them gives one; "" inside quotes is a literal quote.
 */

__declspec(dllimport) const u16* __stdcall GetCommandLineW(void);

/* Reads the next argument from p into out (if out isn't null), sets *len to its length in UTF-16 units, and
   returns where the rest starts, or null if there are no more arguments. The program name (first) has simpler
   rules: it's everything up to the next quote if it starts with one, otherwise up to a space or tab. */
static const u16* args_next(const u16* p, int first, u16* out, i32* len) {
    i32 n = 0;
#define ARGS_EMIT(c)                 \
    do {                             \
        u16 ch_ = (u16)(c); /* always read: c may be *p++ */ \
        if (out) out[n] = ch_;       \
        ++n;                         \
    } while (0)
    if (first) {
        if (*p == '"') {
            ++p;
            while (*p && *p != '"') ARGS_EMIT(*p++);
            if (*p) ++p;
        } else {
            while (*p && *p != ' ' && *p != '\t') ARGS_EMIT(*p++);
        }
        *len = n;
        return p;
    }
    while (*p == ' ' || *p == '\t') ++p;
    if (!*p) return 0;
    int quoted = 0;
    while (*p && (quoted || (*p != ' ' && *p != '\t'))) {
        if (*p == '\\') {
            i32 k = 0;
            while (p[k] == '\\') ++k;
            if (p[k] == '"') {
                for (i32 i = 0; i < k / 2; ++i) ARGS_EMIT('\\');
                if (k & 1) {
                    ARGS_EMIT('"');
                    p += k + 1;
                } else p += k; /* the quote opens or closes quoting */
            } else {
                for (i32 i = 0; i < k; ++i) ARGS_EMIT('\\');
                p += k;
            }
        } else if (*p == '"') {
            if (quoted && p[1] == '"') {
                ARGS_EMIT('"');
                p += 2;
            } else {
                quoted = !quoted;
                ++p;
            }
        } else ARGS_EMIT(*p++);
    }
#undef ARGS_EMIT
    *len = n;
    return p;
}

/* args = the command-line arguments, where args holds nothing. */
void vizc_args_init(vizc_arr* args) {
    const u16* cmd = GetCommandLineW();
    static const u16 empty[1] = {0};
    if (!cmd) cmd = empty;
    i32 count = 1, len = 0, longest = 0;
    const u16* p = args_next(cmd, 1, 0, &len); /* the program name is always there, even if empty */
    longest = len;
    while ((p = args_next(p, 0, 0, &len)) != 0) {
        if (len > longest) longest = len;
        ++count;
    }
    vizc_arr_init(args, count, sizeof(vizc_str)); /* zeroed: every string starts empty */
    u16* wide = (u16*)rt_alloc((u64)(longest + 1) * 2);
    p = cmd;
    for (i32 i = 0; i < count && p; ++i) {
        p = args_next(p, i == 0, wide, &len);
        if (!p) break;
        vizc_str* s = (vizc_str*)args->data + i;
        if (len <= 0) continue;
        int bytes = WideCharToMultiByte(FS_CP_UTF8, 0, wide, len, 0, 0, 0, 0);
        if (bytes <= 0) continue;
        s->data = (char*)rt_alloc((u64)bytes);
        WideCharToMultiByte(FS_CP_UTF8, 0, wide, len, s->data, bytes, 0, 0);
        s->size = s->capacity = bytes;
    }
    rt_free(wide);
}

static void args_drop(void* s) { vizc_str_release((vizc_str*)s); }

/* After main returns: frees the arguments (and whatever main left in the array). */
void vizc_args_free(vizc_arr* args) { vizc_arr_release(args, sizeof(vizc_str), args_drop); }

#endif /* !VIZC_AMIGA: runtime/amiga/vizrt_amiga.c has the rest */
#include "vizrt_debug.c"
#ifndef VIZC_AMIGA
#include "vizrt_inspect.c"
#endif
