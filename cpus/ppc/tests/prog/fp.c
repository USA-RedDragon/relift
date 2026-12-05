/*
 * The floating-point instructions through inline assembly, over operands
 * that reach every FPSCR rule: zeros of both signs, subnormals, the
 * largest finite values, infinities, quiet and signaling NaNs, inexact
 * and tie cases, in all four rounding modes. After each instruction it
 * folds the result bits and FPSCR (mffs) into a checksum, and it checks
 * stored singles, compares into CR and the FPSCR moves. It prints one
 * line of checksums.
 *
 * QEMU is the reference here only where it models the hardware, so the
 * program leaves out, and the lifter's own known answers (tests/kat.rs)
 * check instead: FR, which QEMU never sets (target/ppc/fpu_helper.c only
 * clears it); C after single-precision instructions, which QEMU classes
 * as double and the 750 as single (Dolphin's hardware tests); C after a
 * compare, which QEMU sets on an unordered fcmpo and the ISA leaves
 * alone; FPRF after fcti* and the high word of fctiw, both undefined in
 * the ISA (the 750's and Xenon's values are in tests/kat.rs); and FX after mtfsb1, which QEMU does not set as
 * the ISA says.
 */

typedef unsigned long long u64;
typedef unsigned int u32;

static long sys3(long n, long a, long b, long c)
{
    register long r0 __asm__("r0") = n;
    register long r3 __asm__("r3") = a;
    register long r4 __asm__("r4") = b;
    register long r5 __asm__("r5") = c;
    __asm__ volatile("sc"
                     : "+r"(r0), "+r"(r3), "+r"(r4), "+r"(r5)
                     :
                     : "memory", "cr0", "r6", "r7", "r8", "r9", "r10", "r11", "r12", "ctr");
    return r3;
}

static char out[512];
static int outn;

static void hex(u64 v)
{
    for (int i = 15; i >= 0; i--)
        out[outn++] = "0123456789abcdef"[(v >> (i * 4)) & 15];
    out[outn++] = ' ';
}

static const u64 ops[] = {
    0x0000000000000000ull, 0x8000000000000000ull, 0x3ff0000000000000ull, 0xbff0000000000000ull,
    0x4000000000000000ull, 0x3fe0000000000000ull, 0x4008000000000000ull, 0x400c000000000000ull,
    0x0000000000000001ull, 0x800fffffffffffffull, 0x0010000000000000ull, 0x7fefffffffffffffull,
    0xffefffffffffffffull, 0x7ff0000000000000ull, 0xfff0000000000000ull, 0x7ff8000000000001ull,
    0xfff4000000000002ull, 0x3ff0000000000001ull, 0x3cb0000000000000ull, 0x41dfffffffc00000ull,
    0xc1e0000000000001ull, 0x43e0000000000000ull, 0x3fb999999999999aull, 0x47efffffe0000000ull,
    0x36a0000000000000ull, 0x380fffffe0000000ull, 0x4415af1d78b58c40ull, 0xc010000000000001ull,
};
#define NOPS (sizeof(ops) / sizeof(ops[0]))

static u64 sum;

static void mix(u64 v)
{
    sum = (sum ^ v) * 0x100000001b3ull;
    sum ^= sum >> 29;
}

static double d(u64 x)
{
    union { u64 u; double d; } c = { x };
    return c.d;
}

static u64 u(double x)
{
    union { double d; u64 u; } c = { x };
    return c.u;
}

#define FR 0x40000ull
#define C 0x10000ull
#define FPRF 0x1f000ull
#define FX 0x80000000ull

static u64 fpscr(void)
{
    double f;
    __asm__ volatile("mffs %0" : "=f"(f));
    return u(f) & 0xffffffffull;
}

static void set_rn(int rn)
{
    __asm__ volatile("mtfsfi 7,0\n\tmtfsfi 0,0\n\tmtfsfi 1,0\n\tmtfsfi 2,0\n\tmtfsfi 3,0\n\tmtfsfi 4,0\n\tmtfsfi 5,0\n\tmtfsfi 6,0" ::: "memory");
    switch (rn) {
    case 1: __asm__ volatile("mtfsfi 7,1" ::: "memory"); break;
    case 2: __asm__ volatile("mtfsfi 7,2" ::: "memory"); break;
    case 3: __asm__ volatile("mtfsfi 7,3" ::: "memory"); break;
    default: break;
    }
}

#define OP2(name, insn)                                                     \
    __attribute__((noinline)) static u64 name(double a, double b)          \
    {                                                                       \
        double r;                                                           \
        __asm__ volatile(insn " %0,%1,%2" : "=f"(r) : "f"(a), "f"(b));      \
        return u(r);                                                        \
    }
#define OP1(name, insn)                                                     \
    __attribute__((noinline)) static u64 name(double b)                    \
    {                                                                       \
        double r;                                                           \
        __asm__ volatile(insn " %0,%1" : "=f"(r) : "f"(b));                 \
        return u(r);                                                        \
    }
#define OP3(name, insn)                                                     \
    __attribute__((noinline)) static u64 name(double a, double c, double b) \
    {                                                                       \
        double r;                                                           \
        __asm__ volatile(insn " %0,%1,%2,%3" : "=f"(r) : "f"(a), "f"(c), "f"(b)); \
        return u(r);                                                        \
    }

OP2(fadd_, "fadd")
OP2(fadds_, "fadds")
OP2(fsub_, "fsub")
OP2(fsubs_, "fsubs")
OP2(fmul_, "fmul")
OP2(fmuls_, "fmuls")
OP2(fdiv_, "fdiv")
OP2(fdivs_, "fdivs")
OP3(fmadd_, "fmadd")
OP3(fmadds_, "fmadds")
OP3(fmsub_, "fmsub")
OP3(fnmadd_, "fnmadd")
OP3(fnmsubs_, "fnmsubs")
OP3(fsel_, "fsel")
OP1(frsp_, "frsp")
OP1(fctiw_, "fctiw")
OP1(fctiwz_, "fctiwz")
OP1(fabs_, "fabs")
OP1(fnabs_, "fnabs")
OP1(fneg_, "fneg")
#ifdef WIDE
OP1(fsqrt_, "fsqrt")
OP1(fctid_, "fctid")
OP1(fctidz_, "fctidz")
OP1(fcfid_, "fcfid")
#endif

typedef u64 (*op2)(double, double);
typedef u64 (*op1)(double);
typedef u64 (*op3)(double, double, double);

#ifdef WIDE
static const op2 two[] = { fadd_, fadds_, fsub_, fsubs_, fmul_, fmuls_, fdiv_, fdivs_ };
static const int two_single[] = { 0, 1, 0, 1, 0, 1, 0, 1 };
static const op3 three[] = { fmadd_, fmadds_, fmsub_, fnmadd_, fnmsubs_, fsel_ };
static const int three_single[] = { 0, 1, 0, 0, 1, 0 };
#else
/* The 750 rounds the C operand of a single-precision multiply first, which
 * QEMU does not model: those instructions are left out here and checked in
 * the known-answer tests. */
static const op2 two[] = { fadd_, fadds_, fsub_, fsubs_, fmul_, fdiv_, fdivs_ };
static const int two_single[] = { 0, 1, 0, 1, 0, 0, 1 };
static const op3 three[] = { fmadd_, fmsub_, fnmadd_, fsel_ };
static const int three_single[] = { 0, 0, 0, 0 };
#endif
static const op1 one[] = {
    frsp_, fctiw_, fctiwz_, fabs_, fnabs_, fneg_,
#ifdef WIDE
    fsqrt_, fctid_, fctidz_, fcfid_,
#endif
};

static u64 run_two(int rn)
{
    sum = 0;
    for (unsigned i = 0; i < NOPS; i++)
        for (unsigned j = 0; j < NOPS; j++)
            for (unsigned k = 0; k < sizeof(two) / sizeof(two[0]); k++) {
                set_rn(rn);
                mix(two[k](d(ops[i]), d(ops[j])));
                mix(fpscr() & ~(FR | (two_single[k] ? C : 0)));
            }
    return sum;
}

static u64 run_three(int rn)
{
    sum = 0;
    for (unsigned i = 0; i < NOPS; i += 2)
        for (unsigned j = 1; j < NOPS; j += 2)
            for (unsigned l = 0; l < NOPS; l += 3)
                for (unsigned k = 0; k < sizeof(three) / sizeof(three[0]); k++) {
                    set_rn(rn);
                    mix(three[k](d(ops[i]), d(ops[j]), d(ops[l])));
                    mix(fpscr() & ~(FR | (three_single[k] ? C : 0)));
                }
    return sum;
}

static u64 run_one(int rn)
{
    sum = 0;
    for (unsigned i = 0; i < NOPS; i++)
        for (unsigned k = 0; k < sizeof(one) / sizeof(one[0]); k++) {
            set_rn(rn);
            u64 v = one[k](d(ops[i]));
            int cti = k == 1 || k == 2 || k == 7 || k == 8;
            if (k == 1 || k == 2)
                v &= 0xffffffffull;
            mix(v);
            mix(fpscr() & ~(FR | (k == 0 ? C : 0) | (cti ? FPRF : 0)));
        }
    return sum;
}

static u64 run_misc(void)
{
    static volatile float fs[4];
    static volatile double fd[2];
    sum = 0;
    for (unsigned i = 0; i < NOPS; i++)
        for (unsigned j = 0; j < NOPS; j++) {
            u32 cr;
            set_rn(0);
            __asm__ volatile("fcmpu 1,%1,%2\n\tmfcr %0" : "=r"(cr) : "f"(d(ops[i])), "f"(d(ops[j])) : "cr1");
            mix(cr & 0x0f000000u);
            mix(fpscr() & ~C);
            __asm__ volatile("fcmpo 6,%1,%2\n\tmfcr %0" : "=r"(cr) : "f"(d(ops[i])), "f"(d(ops[j])) : "cr6");
            mix(cr & 0x000000f0u);
            mix(fpscr() & ~C);
        }
    for (unsigned i = 0; i < NOPS; i++) {
        double x = d(ops[i]);
        __asm__ volatile("stfs %1,0(%0)" : : "b"(&fs[0]), "f"(x) : "memory");
        mix(*(volatile u32 *)&fs[0]);
        double y;
        __asm__ volatile("lfs %0,0(%1)" : "=f"(y) : "b"(&fs[0]) : "memory");
        mix(u(y));
        __asm__ volatile("stfiwx %1,0,%0" : : "r"(&fs[1]), "f"(x) : "memory");
        mix(*(volatile u32 *)&fs[1]);
        __asm__ volatile("stfdx %1,0,%0" : : "r"(&fd[0]), "f"(x) : "memory");
        mix(*(volatile u64 *)&fd[0]);
    }
    set_rn(0);
    __asm__ volatile("mtfsb1 31\n\tmtfsb1 7\n\tmtfsb0 30" ::: "memory");
    mix(fpscr() & ~FX);
    u32 cr;
    __asm__ volatile("mcrfs 2,1\n\tmfcr %0" : "=r"(cr) : : "cr2");
    mix(cr);
    mix(fpscr() & ~FX);
    double all = d(0x00000000ffffff03ull);
    __asm__ volatile("mtfsf 0xff,%0" : : "f"(all) : "memory");
    mix(fpscr());
    set_rn(0);
    return sum;
}

void _start_c(void)
{
    for (int rn = 0; rn < 4; rn++)
        hex(run_two(rn));
    hex(run_three(0) ^ run_three(3));
    hex(run_one(0) ^ run_one(2));
    hex(run_misc());
    out[outn - 1] = '\n';
    sys3(4, 1, (long)out, outn);
    sys3(1, 0, 0, 0);
    for (;;) {
    }
}
