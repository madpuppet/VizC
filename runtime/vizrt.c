/*
 * vizrt: the VIZC runtime.
 *
 * Gives VIZC programs output and exit without needing the C runtime, and supplies the
 * helpers that LLVM-generated code expects when there is no C runtime (memcpy, memset,
 * memmove, memcmp, __chkstk, _fltused).
 *
 * vizcomp compiles this file with clang when it builds an exe:
 *   with --nocrt   VIZRT_NOCRT is defined, everything goes straight to kernel32.
 *   without        the C runtime already has the helpers, so only the VIZC functions are built.
 *
 * Everything here is plain C with no #includes, so it builds freestanding.
 */

typedef unsigned char u8;
typedef int i32;
typedef unsigned int u32;
typedef long long i64;
typedef unsigned long long u64;
typedef unsigned long long usize;

/* ------------------------------------------------------------------ platform */

#if defined(_WIN32)

typedef void* HANDLE;
#define STD_OUTPUT_HANDLE ((u32)-11)
__declspec(dllimport) HANDLE __stdcall GetStdHandle(u32 nStdHandle);
__declspec(dllimport) int __stdcall WriteFile(HANDLE h, const void* buf, u32 len, u32* written, void* overlapped);
__declspec(dllimport) __declspec(noreturn) void __stdcall ExitProcess(u32 code);

static void rt_write(const char* buf, usize len) {
    static HANDLE out;
    if (!out) out = GetStdHandle(STD_OUTPUT_HANDLE);
    u32 written = 0;
    WriteFile(out, buf, (u32)len, &written, 0);
}

static void rt_exit(i32 code) { ExitProcess((u32)code); }

#else /* POSIX, for building and testing vizcomp on Linux/macOS with the C runtime */

extern long write(int fd, const void* buf, unsigned long len);
extern void _exit(int code) __attribute__((noreturn));
static void rt_write(const char* buf, usize len) { (void)write(1, buf, len); }
static void rt_exit(i32 code) { _exit(code); }

#endif

/* ------------------------------------------- helpers LLVM expects without a CRT */

#if defined(VIZRT_NOCRT)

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

#if defined(_WIN32)
/* Referenced by any object that uses floating point. */
int _fltused = 0;

/*
 * Stack probe: called by functions with more than 4 KB of locals, with the frame size in RAX.
 * Touches each 4 KB page from the current stack pointer down so the guard page grows the
 * stack in order. Like MSVC's __chkstk on x64 it does not move RSP, and it preserves every
 * register.
 */
#if defined(__x86_64__)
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
#endif /* _WIN32 */

#endif /* VIZRT_NOCRT */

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

void printI32(i32 v) {
    if (v < 0) print_u64((u64)0 - (u64)(i64)v, 1);
    else print_u64((u64)v, 0);
}

void printU8(u8 v) { print_u64(v, 0); }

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

void exitProcess(i32 code) { rt_exit(code); }
