/* x87 stack-relative addressing with TOP away from 0: values pushed and popped until TOP is each of 0..7, then
 * the forms that name ST(i) (FXCH, FADD/FMUL/FSUB/FDIV in both directions and with a pop, FCOM, FUCOMI, FCMOV, FSTP ST(i), FLD ST(i)). */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static double out[16];
static uint16_t fsw_out[8];

/* Rotates TOP by n pushes and pops of a dummy value, leaving the stack empty. */
#define ROTATE(n) __asm__ volatile("fninit\n\t.rept " #n "\n\tfdecstp\n\t.endr" ::: "st")

static uint16_t status(void)
{
    uint16_t w;
    __asm__ volatile("fnstsw %0" : "=a"(w));
    return w;
}

#define CASE(n, body)                                                                       \
    static void case_##n(void)                                                              \
    {                                                                                       \
        ROTATE(n);                                                                          \
        fsw_out[n] = status();                                                              \
        body                                                                                \
    }

#define LOAD4 \
    __asm__ volatile("fldl %0\n\tfldl %1\n\tfldl %2\n\tfldl %3" : : "m"(in[0]), "m"(in[1]), "m"(in[2]), "m"(in[3]) : "st", "st(1)", "st(2)", "st(3)")

static const double in[4] = { 1.5, -2.25, 8.0, 0.1875 };

static void drain(int base)
{
    __asm__ volatile("fstpl %0" : "=m"(out[base]));
    __asm__ volatile("fstpl %0" : "=m"(out[base + 1]));
    __asm__ volatile("fstpl %0" : "=m"(out[base + 2]));
}

/* One TOP value per function: the forms run with the stack rooted at physical register TOP. */
#define BODY(n, k)                                                                      \
    CASE(n, {                                                                           \
        LOAD4;                                                                          \
        __asm__ volatile("fxch %%st(2)\n\tfadd %%st(3), %%st\n\tfmul %%st, %%st(1)\n\t" \
                         "fsubr %%st(1), %%st\n\tfdivp %%st, %%st(3)\n\t" :: : "st", "st(1)", "st(2)", "st(3)"); \
        drain(0);                                                                       \
        printf("top " #n " arith %a %a %a\n", out[0], out[1], out[2]);       \
        LOAD4;                                                                          \
        __asm__ volatile("fld %%st(3)\n\tfstp %%st(2)\n\tfaddp %%st, %%st(2)\n\tfsubrp %%st, %%st(1)\n\t" ::: "st", "st(1)", "st(2)", "st(3)"); \
        __asm__ volatile("fldl %0" : : "m"(in[(k) & 3]) : "st");                       \
        drain(4);                                                                       \
        printf("top " #n " move %a %a %a\n", out[4], out[5], out[6]);        \
    })

BODY(0, 0)
BODY(1, 1)
BODY(2, 2)
BODY(3, 3)
BODY(4, 0)
BODY(5, 1)
BODY(6, 2)
BODY(7, 3)

static void compare_and_cmov(int n)
{
    uint16_t sw;
    unsigned lt, eq, gt;
    __asm__ volatile("fninit");
    switch (n) {
    case 0: ROTATE(0); break;
    case 3: ROTATE(3); break;
    case 5: ROTATE(5); break;
    default: ROTATE(7); break;
    }
    LOAD4;
    __asm__ volatile("fcom %%st(2)\n\tfnstsw %0" : "=a"(sw) : : "st");
    lt = (sw >> 8) & 1;
    eq = (sw >> 14) & 1;
    gt = !((sw >> 8) & 1) && !((sw >> 14) & 1);
    double r;
    __asm__ volatile("fucomi %%st(3), %%st\n\tfcmovb %%st(1), %%st\n\tfstpl %0" : "=m"(r) : : "st", "cc");
    printf("cmp %d: %u %u %u %a\n", n, lt, eq, gt, r);
    __asm__ volatile("fucomip %%st(1), %%st\n\tfstp %%st(0)\n\tfstp %%st(0)" ::: "st", "st(1)", "st(2)", "cc");
    __asm__ volatile("fstp %%st(0)" ::: "st");
    printf("status %04x\n", status() & 0x3f00);
}

int main(void)
{
    case_0();
    case_1();
    case_2();
    case_3();
    case_4();
    case_5();
    case_6();
    case_7();
    for (int i = 0; i < 8; i++)
        printf("fsw[%d] top %u\n", i, (fsw_out[i] >> 11) & 7);
    compare_and_cmov(0);
    compare_and_cmov(3);
    compare_and_cmov(5);
    compare_and_cmov(7);
    return 0;
}
