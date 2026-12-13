/*
 * vizrt_c64: the VIZC runtime for --target c64 (EXPERIMENTAL). llvm-mos compiles it together with the program, and
 * whatever the program doesn't use is dropped.
 *
 * There's no heap. print() builds a string on Windows; here each piece goes straight to the screen, so the
 * "destination string" the compiler passes is ignored.
 */
typedef unsigned char u8;
typedef short i16;
typedef unsigned short u16;
typedef long i32;
typedef unsigned long u32;
typedef long long i64;
typedef unsigned long long u64;

typedef struct { i32 size, capacity; const char* data; } vizc_str;

_Static_assert(sizeof(void*) == 2 && sizeof(i32) == 4 && sizeof(vizc_str) == 10, "vizcomp's c64 layout");

/* ASCII to PETSCII, through the KERNAL's CHROUT. llvm-mos's startup selects the upper and lower case character set. */
static __attribute__((noinline)) void put(u8 c) {
    if (c == '\n') c = 13;
    else if (c >= 'a' && c <= 'z') c -= 32;
    else if (c >= 'A' && c <= 'Z') c += 128;
    __asm__ volatile("jsr $ffd2" : "+a"(c) : : "p");
}

static __attribute__((noinline)) void put_bytes(const char* p, u16 n) {
    while (n--) put((u8)*p++);
}

void vizc_str_append(vizc_str* dst, const char* bytes, u64 len) { put_bytes(bytes, (u16)len); }
void vizc_fmt_str(vizc_str* dst, const vizc_str* s, const void* spec) { put_bytes(s->data, (u16)s->size); }
void vizc_print_str(const vizc_str* s) { put_bytes(s->data, (u16)s->size); }
void vizc_fmt_bool(vizc_str* dst, i32 b, const void* spec) { b ? put_bytes("true", 4) : put_bytes("false", 5); }
void vizc_fmt_print(vizc_str* s) {} /* it's on the screen already */
/* A literal passed to a string& parameter: used where it is, as there's nowhere to copy it. */
void vizc_str_set(vizc_str* dst, const char* bytes, u64 len) { dst->size = (i32)len; dst->capacity = 0; dst->data = bytes; }
void vizc_str_release(vizc_str* s) {}

void vizc_c64_print16(i16 v, i32 isSigned) {
    char buf[5];
    u8 i = 5;
    u16 u = (u16)v;
    if (isSigned && v < 0) { put('-'); u = -u; }
    do { buf[--i] = (char)('0' + u % 10); u /= 10; } while (u);
    while (i < 5) put(buf[i++]);
}

void vizc_c64_print32(i32 v, i32 isSigned) {
    char buf[10];
    u8 i = 10;
    u32 u = (u32)v;
    if (isSigned && v < 0) { put('-'); u = -u; }
    do { buf[--i] = (char)('0' + (u8)(u % 10)); u /= 10; } while (u);
    while (i < 10) put(buf[i++]);
}

static __attribute__((noreturn)) void stop(const char* msg, u8 n) {
    put_bytes(msg, n);
    for (;;) {}
}
void vizc_bounds_fail(i64 index, i64 size) { stop("?BAD INDEX", 10); }
void vizc_loop_step_fail(i64 step, i32 down) { stop("?BAD STEP", 9); }
