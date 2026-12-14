/*
 * The C library's maths functions, for lib/std/math.vc on an Amiga. sqrt, floor, ceil and fmod are exact; the rest are
 * series on f64s, right to about 15 digits (pow loses a few of them with a big result). The f32 ones go through them.
 * They're software floating point on a 68000: use tables in anything that has to be fast.
 */
typedef int i32;
typedef unsigned int u32;
typedef long long i64;
typedef unsigned long long u64;
typedef union { double d; u64 u; } D;
static u64 raw(double d) { D x; x.d = d; return x.u; }
static double bits(u64 u) { D x; x.u = u; return x.d; }
#define SIGN 0x8000000000000000ull
#define INF bits(0x7ff0000000000000ull)
#define NAN bits(0x7ff8000000000000ull)
#define EXP(u) ((i32)((u) >> 52) & 2047)
#define PI 3.14159265358979323846
#define LN2 0.693147180559945309417
#define LN2_HI 6.93147180369123816490e-01 /* LN2 in two parts, the first with zeros at its end */
#define LN2_LO 1.90821492927058770002e-10

static double fabs_(double x) { return bits(raw(x) & ~SIGN); }
static double scale(double x, i32 n) { /* x * 2^n */
    while (n > 1000) { x *= bits(2023ull << 52); n -= 1000; }
    while (n < -1000) { x *= bits(23ull << 52); n += 1000; }
    return x * bits((u64)(n + 1023) << 52);
}

static double trunc_(double x) {
    u64 u = raw(x);
    i32 e = EXP(u) - 1023;
    if (e >= 52) return x;
    return bits(e < 0 ? u & SIGN : u & ~(0xfffffffffffffull >> e));
}
double floor(double x) { double t = trunc_(x); return t > x ? t - 1.0 : t; }
double ceil(double x) { double t = trunc_(x); return t < x ? t + 1.0 : t; }

double fmod(double x, double y) {
    u64 a = raw(x), b = raw(y) & ~SIGN, sign = a & SIGN;
    a &= ~SIGN;
    if (!b || EXP(a) == 2047 || b > 0x7ff0000000000000ull) return NAN;
    if (a < b) return x;
    i32 ea = EXP(a), eb = EXP(b);
    u64 ma = a & 0xfffffffffffffull, mb = b & 0xfffffffffffffull;
    if (ea) ma |= 1ull << 52; else ea = 1;
    if (eb) mb |= 1ull << 52; else eb = 1;
    while (!(ma >> 52)) { ma <<= 1; --ea; }
    while (!(mb >> 52)) { mb <<= 1; --eb; }
    for (;; --ea, ma <<= 1) {
        if (ma >= mb) ma -= mb;
        if (ea == eb || !ma) break;
    }
    if (!ma) return bits(sign);
    while (!(ma >> 52)) { ma <<= 1; --ea; }
    return bits(sign | (ea > 0 ? (ma & 0xfffffffffffffull) | (u64)ea << 52 : ma >> (1 - ea)));
}

double sqrt(double x) { /* a bit at a time */
    u64 u = raw(x);
    if (!(u & ~SIGN)) return x;
    if (u >> 63) return NAN;
    if (EXP(u) == 2047) return x;
    i32 e = EXP(u);
    u64 m = u & 0xfffffffffffffull;
    if (e) m |= 1ull << 52; else e = 1;
    while (!(m >> 52)) { m <<= 1; --e; }
    e -= 1023;
    if (e & 1) { m <<= 1; --e; }
    u64 r = 0, rem = 0; /* r = floor(sqrt(m << 54)): 53 bits and one to round by */
    for (i32 i = 53; i >= 0; --i) {
        rem = rem << 2 | (i >= 27 ? (m >> (2 * (i - 27))) & 3 : 0);
        u64 t = r << 2 | 1;
        r <<= 1;
        if (rem >= t) { rem -= t; r |= 1; }
    }
    r = (r >> 1) + (r & 1);
    return bits(((u64)(e / 2 + 1023) << 52) + (r - (1ull << 52)));
}

/* sin and cos for x within PI/4 of 0, as Taylor series. */
static double sin_part(double x) {
    static const double c[] = {-1.0 / 6, 1.0 / 120, -1.0 / 5040, 1.0 / 362880, -1.0 / 39916800, 1.0 / 6227020800.0, -1.0 / 1307674368000.0, 1.0 / 355687428096000.0};
    double z = x * x, s = 0;
    for (i32 i = 7; i >= 0; --i) s = s * z + c[i];
    return x + x * z * s;
}
static double cos_part(double x) {
    static const double c[] = {1.0 / 24, -1.0 / 720, 1.0 / 40320, -1.0 / 3628800, 1.0 / 479001600, -1.0 / 87178291200.0, 1.0 / 20922789888000.0, -1.0 / 6402373705728000.0};
    double z = x * x, s = 0, h = 0.5 * z, w = 1.0 - h;
    for (i32 i = 7; i >= 0; --i) s = s * z + c[i];
    return w + ((1.0 - w - h) + z * z * s);
}
/* x less its nearest multiple of PI/2, and which one that was (its last two bits). PI/2 is in three parts of 33 bits, so
   that taking them off is exact for a multiple below a million; far past that the result fades to nothing useful. */
static double quarter(double x, i32* n) {
    double k = floor(x * (2.0 / PI) + 0.5);
    *n = (i32)(i64)k & 3;
    return ((x - k * 1.57079632673412561417e+00) - k * 6.07710050630396597660e-11) - k * 2.02226624879595063154e-21;
}
static double circle(double x, i32 turn) {
    if (EXP(raw(x)) == 2047) return NAN;
    i32 n;
    double r = quarter(x, &n);
    n = (n + turn) & 3;
    r = n & 1 ? cos_part(r) : sin_part(r);
    return n & 2 ? -r : r;
}
double sin(double x) { return fabs_(x) < 1e-9 ? x : circle(x, 0); }
double cos(double x) { return circle(x, 1); }
double tan(double x) {
    if (EXP(raw(x)) == 2047) return NAN;
    if (fabs_(x) < 1e-9) return x;
    i32 n;
    double r = quarter(x, &n), s = sin_part(r), c = cos_part(r);
    return n & 1 ? -c / s : s / c;
}

double atan(double x) {
    static const double at[] = {0.0, 0.46364760900080611621, 0.78539816339744830962, 0.98279372324732906799, PI / 2};
    double a = fabs_(x), r;
    i32 i;
    if (!(a == a)) return x;
    if (a < 0.4375) { i = 0; r = a; }                           /* atan(x) = atan(c) + atan((x - c) / (1 + x*c)) */
    else if (a < 0.6875) { i = 1; r = (2 * a - 1) / (2 + a); }  /* c = 0.5 */
    else if (a < 1.1875) { i = 2; r = (a - 1) / (a + 1); }
    else if (a < 2.4375) { i = 3; r = (a - 1.5) / (1 + 1.5 * a); }
    else { i = 4; r = -1.0 / a; }
    double z = r * r, s = 0;
    for (i32 k = 45; k >= 3; k -= 2) s = s * z + (k & 2 ? -1.0 : 1.0) / k;
    r = at[i] + (r + r * z * s);
    return raw(x) >> 63 ? -r : r;
}
double atan2(double y, double x) {
    if (x != x || y != y) return NAN;
    u64 sy = raw(y) & SIGN, sx = raw(x) >> 63;
    double ay = fabs_(y), ax = fabs_(x), r;
    if (ay == 0) r = 0;
    else if (ax == 0) return bits(raw(PI / 2) | sy);
    else if (ax == INF) r = ay == INF ? PI / 4 : 0;
    else r = ay == INF ? PI / 2 : atan(ay / ax);
    if (sx) r = PI - (r - 1.2246467991473531772e-16); /* the rest of PI */
    return bits(raw(r) | sy);
}
double asin(double x) {
    if (fabs_(x) > 1.0) return NAN;
    return atan2(x, sqrt((1.0 - x) * (1.0 + x)));
}
double acos(double x) {
    if (fabs_(x) > 1.0) return NAN;
    return 2.0 * atan2(sqrt(1.0 - x), sqrt(1.0 + x));
}

double exp(double x) {
    if (x != x) return x;
    if (x > 709.79) return INF;
    if (x < -745.2) return 0.0;
    i32 n = (i32)floor(x * (1.0 / LN2) + 0.5);
    double r = (x - n * LN2_HI) - n * LN2_LO, s = 1.0;
    for (i32 i = 14; i >= 1; --i) s = 1.0 + r * s / i;
    return scale(s, n);
}

/* x = m * 2^n with m from about 0.7 to 1.4, and log(m) as a series in (m - 1) / (m + 1) */
static double log_part(double x, i32* n) {
    u64 u = raw(x);
    i32 e = EXP(u) - 1023;
    if (e == -1023) { u = raw(x * 18014398509481984.0); e = EXP(u) - 1023 - 54; } /* subnormal: by 2^54 */
    double m = bits((u & 0xfffffffffffffull) | 1023ull << 52);
    if (m > 1.41421356237309504880) { m *= 0.5; ++e; }
    *n = e;
    double f = m - 1.0, s = f / (2.0 + f), z = s * s, t = 0;
    for (i32 k = 23; k >= 3; k -= 2) t = t * z + 2.0 / k;
    return f - s * (f - z * t); /* 2s + s*z*t, where 2s = f - s*f */
}
static int log_odd(double x, double* r) { /* what isn't a number above 0 */
    if (x != x || x == INF) { *r = x; return 1; }
    if (x == 0) { *r = -INF; return 1; }
    if (x < 0) { *r = NAN; return 1; }
    return 0;
}
double log(double x) {
    double r;
    i32 n;
    if (log_odd(x, &r)) return r;
    r = log_part(x, &n);
    return n * LN2_HI + (n * LN2_LO + r);
}
double log2(double x) {
    double r;
    i32 n;
    if (log_odd(x, &r)) return r;
    r = log_part(x, &n);
    return n + r * (1.0 / LN2);
}
double log10(double x) {
    double r;
    i32 n;
    if (log_odd(x, &r)) return r;
    i32 k = 0; /* a power of ten gives exactly its exponent */
    for (double p = 10.0; p <= x && k < 22; p *= 10.0) { ++k; if (p == x) return k; }
    return log(x) * 0.434294481903251827651;
}

double pow(double x, double y) {
    if (y == 0 || x == 1.0) return 1.0;
    if (x != x || y != y) return NAN;
    double ay = fabs_(y), ax = fabs_(x);
    int whole = trunc_(y) == y, odd = whole && ay < 9007199254740992.0 && fmod(ay, 2.0) == 1.0;
    double r;
    if (ay == INF) return ax == 1.0 ? 1.0 : (ax > 1.0) == (y > 0) ? INF : 0.0;
    if (ax == 0 || ax == INF) r = (ax == 0) == (y > 0) ? 0.0 : INF;
    else if (x < 0 && !whole) return NAN;
    else if (whole && ay <= 1024.0) { /* multiplied out, which is exact while the result fits */
        i32 n = (i32)ay;
        double p = ax;
        r = 1.0;
        for (; n; n >>= 1) { if (n & 1) r *= p; if (n > 1) p *= p; }
        if (y < 0) r = r == INF ? exp(y * log(ax)) : 1.0 / r;
    } else r = exp(y * log(ax));
    return x < 0 || raw(x) == SIGN ? (odd ? -r : r) : r;
}

#define F1(name) float name##f(float x) { return (float)name(x); }
#define F2(name) float name##f(float x, float y) { return (float)name(x, y); }
F1(sin) F1(cos) F1(tan) F1(asin) F1(acos) F1(atan) F1(sqrt) F1(exp) F1(log) F1(log2) F1(log10) F1(floor) F1(ceil)
F2(atan2) F2(pow) F2(fmod)
