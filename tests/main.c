/* C test harness: links against the .ll files vizcomp produced. */
#include <math.h>
#include <stdint.h>
#include <stdio.h>

typedef struct Vec2 { double x, y; } Vec2;
typedef struct MyStruct { int32_t myVar; Vec2 pos; } MyStruct;

extern uint8_t myByte, maxByte, mask;
extern int32_t myInt, minInt, folded, bits, zeroed;
extern double myFloat, promoted;

int32_t sum3(int32_t, int32_t, int32_t);
int32_t add(int32_t, int32_t);
double average(int32_t, int32_t);
uint8_t wrapByte(uint8_t);
uint8_t lowByte(int32_t);
int32_t divide(int32_t, int32_t);
int32_t modulo(int32_t, int32_t);
uint8_t udivide(uint8_t, uint8_t);
int32_t toInt(double);
int32_t locals(void);
void bumpCounter(void);

int32_t MyStruct_myFunc(MyStruct*, int32_t, int32_t);
int32_t MyStruct_addToVar(MyStruct*, int32_t);
double Vec2_dot(Vec2*, double, double);
int32_t testMyStruct(void);
int32_t useGlobalStruct(void);
extern MyStruct gStruct;

int32_t hypotFloor(double, double);
int32_t absDiff(int32_t, int32_t);
void printDigit(int32_t);

static int failures = 0;
#define CHECK(cond)                                                    \
    do {                                                               \
        if (!(cond)) {                                                 \
            printf("FAIL line %d: %s\n", __LINE__, #cond);             \
            ++failures;                                                \
        }                                                              \
    } while (0)

int main(void) {
    CHECK(myByte == 10);
    CHECK(myInt == 2031);
    CHECK(myFloat == 10239.0);
    CHECK(maxByte == 255);
    CHECK(minInt == INT32_MIN);
    CHECK(folded == 13);
    CHECK(promoted == 7.0);
    CHECK(mask == 255);
    CHECK(bits == 9);
    CHECK(zeroed == 0);

    CHECK(sum3(1, 2, 3) == 6);
    CHECK(average(3, 4) == 3.5);
    CHECK(wrapByte(255) == 0);
    CHECK(wrapByte(9) == 10);
    CHECK(lowByte(0x1234) == 0x34);
    CHECK(divide(-7, 2) == -3);
    CHECK(modulo(-7, 2) == -1);
    CHECK(udivide(200, 3) == 66);
    CHECK(toInt(-3.9) == -3);
    CHECK(locals() == 2132 + 10 + 10239);
    bumpCounter();
    bumpCounter();
    CHECK(zeroed == 2);

    MyStruct s = {0};
    s.myVar = 1;
    CHECK(MyStruct_myFunc(&s, 2, 3) == 5);
    CHECK(MyStruct_addToVar(&s, 41) == 42 && s.myVar == 42);
    Vec2 v = {1.5, 2.0};
    CHECK(Vec2_dot(&v, 2.0, 3.0) == 9.0);
    CHECK(testMyStruct() == 135);
    CHECK(useGlobalStruct() == 15 && gStruct.myVar == 15);

    CHECK(hypotFloor(3.0, 4.0) == 5);
    CHECK(absDiff(3, 10) == 7);
    printDigit(7);
    putchar('\n');

    if (failures) {
        printf("%d check(s) failed\n", failures);
        return 1;
    }
    printf("all checks passed\n");
    return 0;
}
