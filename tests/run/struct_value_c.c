// C side of struct_value.vc: functions taking structs by value, compiled by clang with the Windows x64
// convention, so VIZC's calls into them (and their calls back into VIZC) check that both sides agree.
// No C runtime: only plain arithmetic.
typedef struct { unsigned char a; } S1;
typedef struct { unsigned char a, b; } S2;
typedef struct { unsigned short a, b; } S4;
typedef struct { float x, y; } S8;
typedef struct { int a, b, c; } S12;
typedef struct { double x, y; } S16;
typedef struct { long long a, b, c; } S24;

long long c_take1(S1 v) { return v.a; }
long long c_take2(S2 v) { return v.a * 1000 + v.b; }
long long c_take4(S4 v) { return v.a * 100000 + v.b; }
long long c_take8(S8 v) { return (long long)(v.x * 10.0f) * 1000 + (long long)(v.y * 10.0f); }
long long c_take12(S12 v) { return v.a * 10000 + v.b * 100 + v.c; }
long long c_take16(S16 v) { return (long long)(v.x * 100.0) + (long long)(v.y * 100.0); }

// Changes its own copy: the caller's struct must stay as it was.
long long c_take24(S24 v) {
    long long sum = v.a + v.b + v.c;
    v.a = -1;
    v.b = -1;
    v.c = -1;
    return sum;
}

// Mixed arguments around the structs, to check the registers and stack line up.
long long c_mixed(int first, S8 small, double d, S24 big, S2 tiny, long long last) {
    return first + (long long)small.x + (long long)d + big.c + tiny.b + last;
}

// C calling VIZC functions with structs by value.
long long vz_sum12(S12 v);
long long vz_sum24(S24 v);
long long c_call_vizc(void) {
    S12 a = {1, 2, 3};
    S24 b = {10, 20, 30};
    return vz_sum12(a) * 1000 + vz_sum24(b);
}
