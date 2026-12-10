// C side of struct_return.vc: functions returning structs by value, compiled by clang with the Windows x64
// convention (1, 2, 4 or 8 bytes in RAX, anything else built through a hidden pointer), so VIZC's calls into
// them, and their calls back into VIZC, check that both sides agree. No C runtime: only plain arithmetic.
typedef struct { unsigned char a; } S1;
typedef struct { unsigned char a, b; } S2;
typedef struct { unsigned short a, b; } S4;
typedef struct { float x, y; } S8;
typedef struct { int a, b, c; } S12;
typedef struct { double x, y; } S16;
typedef struct { long long a, b, c; } S24;

S1 c_make1(int v) { S1 s = { (unsigned char)v }; return s; }
S2 c_make2(int v) { S2 s = { (unsigned char)v, (unsigned char)(v + 1) }; return s; }
S4 c_make4(int v) { S4 s = { (unsigned short)v, (unsigned short)(v * 2) }; return s; }
S8 c_make8(float x) { S8 s = { x, x * 2.0f }; return s; }
S12 c_make12(int v) { S12 s = { v, v + 1, v + 2 }; return s; }
S16 c_make16(double x) { S16 s = { x, x / 2.0 }; return s; }
S24 c_make24(long long v, S24 add) { S24 s = { v + add.a, v + add.b, v + add.c }; return s; }

// C calling VIZC functions that return structs.
S8 vz_make8(float x);
S12 vz_make12(int v);
S24 vz_make24(long long v);
long long c_call_vizc(void) {
    S8 a = vz_make8(1.5f);
    S12 b = vz_make12(10);
    S24 c = vz_make24(100);
    return (long long)(a.x * 10.0f + a.y * 10.0f) * 1000000 + (b.a + b.b + b.c) * 1000 + (c.a + c.b + c.c);
}
