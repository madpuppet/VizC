/*
 * What GCC calls for 64-bit integers and floating point on a 68000, as MadUAE's toolchain has no libgcc. The 32-bit
 * multiply and divide are in support.asm. Plain C, meant to be right rather than fast: f32 sums go through f64, which
 * gives the same rounding. Subnormal numbers are handled; every NaN is the same one.
 */
typedef unsigned char u8;
typedef unsigned short u16;
typedef unsigned int u32;
typedef int i32;
typedef unsigned long long u64;
typedef long long i64;
typedef union { u64 v; struct { u32 hi, lo; } w; } W;

u64 __ashldi3(u64 a, int n) {
    W x = {a};
    if (n >= 32) { x.w.hi = x.w.lo << (n - 32); x.w.lo = 0; }
    else if (n) { x.w.hi = x.w.hi << n | x.w.lo >> (32 - n); x.w.lo <<= n; }
    return x.v;
}
u64 __lshrdi3(u64 a, int n) {
    W x = {a};
    if (n >= 32) { x.w.lo = x.w.hi >> (n - 32); x.w.hi = 0; }
    else if (n) { x.w.lo = x.w.lo >> n | x.w.hi << (32 - n); x.w.hi >>= n; }
    return x.v;
}
i64 __ashrdi3(i64 a, int n) {
    W x = {(u64)a};
    if (n >= 32) { x.w.lo = (u32)((i32)x.w.hi >> (n - 32)); x.w.hi = (u32)((i32)x.w.hi >> 31); }
    else if (n) { x.w.lo = x.w.lo >> n | x.w.hi << (32 - n); x.w.hi = (u32)((i32)x.w.hi >> n); }
    return (i64)x.v;
}

int __clzsi2(u32 a) {
    int n = 0;
    while (!(a >> 31)) { a <<= 1; ++n; }
    return n;
}

/* 32 x 32 -> 64, from four 16 x 16 -> 32 (mulu.w) */
static u64 mul32(u32 a, u32 b) {
    u16 ah = a >> 16, al = (u16)a, bh = b >> 16, bl = (u16)b;
    u32 ll = (u32)al * bl, lh = (u32)al * bh, hl = (u32)ah * bl, hh = (u32)ah * bh;
    u32 mid = (ll >> 16) + (u16)lh + (u16)hl;
    W r;
    r.w.lo = mid << 16 | (u16)ll;
    r.w.hi = hh + (lh >> 16) + (hl >> 16) + (mid >> 16);
    return r.v;
}
u64 __muldi3(u64 a, u64 b) {
    W x = {a}, y = {b}, r;
    r.v = mul32(x.w.lo, y.w.lo);
    r.w.hi += x.w.lo * y.w.hi + x.w.hi * y.w.lo;
    return r.v;
}

static u64 divmod(u64 n, u64 d, u64* rem) {
    W a = {n}, b = {d}, q = {0}, r = {0};
    if (!b.w.hi && !a.w.hi) {
        q.w.lo = a.w.lo / b.w.lo;
        r.w.lo = a.w.lo - q.w.lo * b.w.lo;
    } else if (!b.w.hi && b.w.lo < 0x10000) { /* 16 bits at a time */
        u32 k = b.w.lo, t;
        q.w.hi = a.w.hi / k;
        t = (a.w.hi - q.w.hi * k) << 16 | a.w.lo >> 16;
        u32 m = t / k;
        t = (t - m * k) << 16 | (u16)a.w.lo;
        u32 l = t / k;
        q.w.lo = m << 16 | l;
        r.w.lo = t - l * k;
    } else
        for (int i = 63; i >= 0; --i) {
            int over = (i32)r.w.hi < 0;
            r.w.hi = r.w.hi << 1 | r.w.lo >> 31;
            r.w.lo = r.w.lo << 1 | a.w.hi >> 31;
            a.w.hi = a.w.hi << 1 | a.w.lo >> 31;
            a.w.lo <<= 1;
            q.w.hi = q.w.hi << 1 | q.w.lo >> 31;
            q.w.lo <<= 1;
            if (over || r.v >= b.v) { r.v -= b.v; q.w.lo |= 1; }
        }
    if (rem) *rem = r.v;
    return q.v;
}
u64 __udivdi3(u64 a, u64 b) { return divmod(a, b, 0); }
u64 __umoddi3(u64 a, u64 b) { u64 r; divmod(a, b, &r); return r; }
i64 __divdi3(i64 a, i64 b) {
    u64 q = divmod(a < 0 ? -(u64)a : (u64)a, b < 0 ? -(u64)b : (u64)b, 0);
    return (i64)((a < 0) != (b < 0) ? -q : q);
}
i64 __moddi3(i64 a, i64 b) {
    u64 r;
    divmod(a < 0 ? -(u64)a : (u64)a, b < 0 ? -(u64)b : (u64)b, &r);
    return (i64)(a < 0 ? -r : r);
}

/* ----------------------------------------------------------------------- f64 */
typedef union { double d; u64 u; W w; } D;
typedef union { float f; u32 u; } F;
#define NAN64 0x7ff8000000000000ull
#define INF64 0x7ff0000000000000ull
#define SIGN64 0x8000000000000000ull

static double bits(u64 u) { D d; d.u = u; return d.d; }
static u64 raw(double d) { D x; x.d = d; return x.u; }

/* (-1)^sign * m * 2^(e - 1075), m having its top bit at 62 (three guard bits... ten, below bit 10) if it's normalised here */
static double pack(u64 sign, i32 e, u64 m) { /* value = m * 2^(e - 1023 - 62) */
    if (!m) return bits(sign);
    while (!(m >> 62)) { m <<= 1; --e; }
    if (m >> 63) { m = m >> 1 | (m & 1); ++e; }
    if (e >= 2047) return bits(sign | INF64);
    if (e <= 0) { /* subnormal */
        int s = 1 - e;
        if (s > 62) return bits(sign);
        m = m >> s | ((m & ((1ull << s) - 1)) != 0);
        e = 0;
    }
    u32 low = (u32)m & 1023;
    u64 r = m >> 10;
    if (e) r = (r & 0xfffffffffffffull) | (u64)e << 52;
    if (low > 512 || (low == 512 && (r & 1))) ++r; /* carries into the exponent as it should */
    return bits(sign | r);
}
static i32 unpack(u64 u, u64* m) { /* the exponent; m with its top bit at 62 */
    i32 e = (i32)(u >> 52) & 2047;
    u64 f = u & 0xfffffffffffffull;
    if (e) f |= 1ull << 52; else e = 1;
    f <<= 10;
    if (f) while (!(f >> 62)) { f <<= 1; --e; }
    *m = f;
    return e;
}
#define IS_NAN(u) (((u) & ~SIGN64) > INF64)

double __adddf3(double x, double y) {
    u64 a = raw(x), b = raw(y), ma, mb;
    if (IS_NAN(a) || IS_NAN(b)) return bits(NAN64);
    if ((a & ~SIGN64) < (b & ~SIGN64)) { u64 t = a; a = b; b = t; }
    u64 sign = a & SIGN64;
    if ((a & ~SIGN64) == INF64) return (b & ~SIGN64) == INF64 && a != b ? bits(NAN64) : bits(a);
    if (!(b & ~SIGN64)) return !(a & ~SIGN64) ? bits(a & b) : bits(a);
    i32 ea = unpack(a, &ma), eb = unpack(b, &mb);
    int s = ea - eb;
    if (s > 62) mb = 1;
    else if (s) mb = mb >> s | ((mb & ((1ull << s) - 1)) != 0);
    if ((a ^ b) & SIGN64) { ma -= mb; if (!ma) return 0.0; }
    else ma += mb;
    return pack(sign, ea, ma);
}
double __subdf3(double x, double y) { return __adddf3(x, bits(raw(y) ^ SIGN64)); }
double __negdf2(double x) { return bits(raw(x) ^ SIGN64); }
double __muldf3(double x, double y) {
    u64 a = raw(x), b = raw(y), ma, mb, sign = (a ^ b) & SIGN64;
    if (IS_NAN(a) || IS_NAN(b)) return bits(NAN64);
    a &= ~SIGN64; b &= ~SIGN64;
    if (a == INF64 || b == INF64) return a && b ? bits(sign | INF64) : bits(NAN64);
    if (!a || !b) return bits(sign);
    i32 e = unpack(a, &ma) + unpack(b, &mb) - 1023;
    W p = {ma}, q = {mb};
    u64 hh = mul32(p.w.hi, q.w.hi), hl = mul32(p.w.hi, q.w.lo), lh = mul32(p.w.lo, q.w.hi), ll = mul32(p.w.lo, q.w.lo);
    u64 mid = (ll >> 32) + (u32)hl + (u32)lh;
    u64 hi = hh + (hl >> 32) + (lh >> 32) + (mid >> 32); /* bits 64.. of a product with its top at 124 or 125 */
    u64 lo = mid << 32 | (u32)ll;
    hi = hi << 2 | lo >> 62; /* top at 62 or 63 */
    return pack(sign, e, hi | ((lo << 2) != 0));
}
double __divdf3(double x, double y) {
    u64 a = raw(x), b = raw(y), ma, mb, sign = (a ^ b) & SIGN64, q = 0;
    if (IS_NAN(a) || IS_NAN(b)) return bits(NAN64);
    a &= ~SIGN64; b &= ~SIGN64;
    if (a == INF64) return b == INF64 ? bits(NAN64) : bits(sign | INF64);
    if (b == INF64) return bits(sign);
    if (!b) return a ? bits(sign | INF64) : bits(NAN64);
    if (!a) return bits(sign);
    i32 e = unpack(a, &ma) - unpack(b, &mb) + 1023;
    if (ma < mb) { ma <<= 1; --e; }
    for (int i = 0; i < 56; ++i) {
        q <<= 1;
        if (ma >= mb) { ma -= mb; q |= 1; }
        ma <<= 1;
    }
    return pack(sign, e, q << 7 | (ma != 0)); /* 56 bits, the first at 55 */
}

/* Below, equal, above: -1, 0, 1; nan if either is a NaN. */
static int compare(u64 a, u64 b, int nan) {
    if (IS_NAN(a) || IS_NAN(b)) return nan;
    if (!((a | b) & ~SIGN64)) return 0;
    if (a == b) return 0;
    if ((a ^ b) & SIGN64) return a & SIGN64 ? -1 : 1;
    return (a < b) != ((a & SIGN64) != 0) ? -1 : 1;
}
int __eqdf2(double a, double b) { return compare(raw(a), raw(b), 1); }
int __nedf2(double a, double b) { return compare(raw(a), raw(b), 1); }
int __ltdf2(double a, double b) { return compare(raw(a), raw(b), 1); }
int __ledf2(double a, double b) { return compare(raw(a), raw(b), 1); }
int __gtdf2(double a, double b) { return compare(raw(a), raw(b), -1); }
int __gedf2(double a, double b) { return compare(raw(a), raw(b), -1); }
int __unorddf2(double a, double b) { return IS_NAN(raw(a)) || IS_NAN(raw(b)); }

double __floatundidf(u64 v) { return pack(0, 1023 + 62, v); }
double __floatdidf(i64 v) { return v < 0 ? pack(SIGN64, 1023 + 62, -(u64)v) : pack(0, 1023 + 62, (u64)v); }
double __floatunsidf(u32 v) { return __floatundidf(v); }
double __floatsidf(i32 v) { return __floatdidf(v); }
u64 __fixunsdfdi(double d) {
    u64 u = raw(d);
    i32 e = ((i32)(u >> 52) & 2047) - 1075;
    u64 m = (u & 0xfffffffffffffull) | 1ull << 52;
    if (e <= -53 || u >> 63) return 0;
    return e >= 11 ? ~0ull : e >= 0 ? m << e : m >> -e;
}
i64 __fixdfdi(double d) {
    u64 u = raw(d), m = __fixunsdfdi(bits(u & ~SIGN64));
    if (m >> 63) return (i64)SIGN64;
    return (i64)(u >> 63 ? -m : m);
}
i32 __fixdfsi(double d) { return (i32)__fixdfdi(d); }
u32 __fixunsdfsi(double d) { return (u32)__fixunsdfdi(d); }

/* ----------------------------------------------------------------------- f32 */
double __extendsfdf2(float f) {
    F x; x.f = f;
    u64 sign = (u64)(x.u >> 31) << 63;
    u32 e = x.u >> 23 & 255, m = x.u & 0x7fffff;
    if (e == 255) return bits(m ? NAN64 : sign | INF64);
    if (!e) return pack(sign, 1023 - 149 + 62, m);
    return bits(sign | (u64)(e + 896) << 52 | (u64)m << 29);
}
float __truncdfsf2(double d) {
    u64 u = raw(d), a = u & ~SIGN64;
    F r;
    r.u = (u32)(u >> 32) & 0x80000000u;
    i32 e = (i32)(a >> 52) - 896;
    u64 m = (a & 0xfffffffffffffull) | 1ull << 52;
    if (a > INF64) { r.u = 0x7fc00000; return r.f; }
    if (e >= 255) { r.u |= 0x7f800000; return r.f; }
    int s = 29;
    if (e <= 0) { s += 1 - e; e = 0; if (s > 54) return r.f; }
    u32 v = (u32)(m >> s);
    u64 rest = m & ((1ull << s) - 1), half = 1ull << (s - 1);
    if (e) v = (v & 0x7fffff) | (u32)e << 23;
    if (rest > half || (rest == half && (v & 1))) ++v;
    r.u |= v;
    return r.f;
}
#define E __extendsfdf2
#define T __truncdfsf2
float __addsf3(float a, float b) { return T(__adddf3(E(a), E(b))); }
float __subsf3(float a, float b) { return T(__subdf3(E(a), E(b))); }
float __mulsf3(float a, float b) { return T(__muldf3(E(a), E(b))); }
float __divsf3(float a, float b) { return T(__divdf3(E(a), E(b))); }
float __negsf2(float a) { F x; x.f = a; x.u ^= 0x80000000u; return x.f; }
int __eqsf2(float a, float b) { return __eqdf2(E(a), E(b)); }
int __nesf2(float a, float b) { return __nedf2(E(a), E(b)); }
int __ltsf2(float a, float b) { return __ltdf2(E(a), E(b)); }
int __lesf2(float a, float b) { return __ledf2(E(a), E(b)); }
int __gtsf2(float a, float b) { return __gtdf2(E(a), E(b)); }
int __gesf2(float a, float b) { return __gedf2(E(a), E(b)); }
int __unordsf2(float a, float b) { return __unorddf2(E(a), E(b)); }
float __floatsisf(i32 v) { return T(__floatsidf(v)); }
float __floatunsisf(u32 v) { return T(__floatunsidf(v)); }
static float from64(u64 m, int negative) { /* 64 bits are rounded once: what f64 can't hold is kept as a sticky bit */
    int s = 0;
    u64 t = m;
    while (t >> 53) { t >>= 1; ++s; }
    if (s && (t << s) != m) t |= 1;
    double d = __floatundidf(t);
    if (s) d = bits(raw(d) + ((u64)s << 52));
    return T(negative ? __negdf2(d) : d);
}
float __floatundisf(u64 v) { return from64(v, 0); }
float __floatdisf(i64 v) { return from64(v < 0 ? -(u64)v : (u64)v, v < 0); }
i32 __fixsfsi(float f) { return __fixdfsi(E(f)); }
u32 __fixunssfsi(float f) { return __fixunsdfsi(E(f)); }
i64 __fixsfdi(float f) { return __fixdfdi(E(f)); }
u64 __fixunssfdi(float f) { return __fixunsdfdi(E(f)); }
