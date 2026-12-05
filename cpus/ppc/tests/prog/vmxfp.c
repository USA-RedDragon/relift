/*
 * The VMX floating-point instructions through inline assembly, over
 * singles that reach every class: zeros of both signs, denormals, the
 * largest finite, infinities, quiet and signaling NaNs, ties and integers
 * near the conversion limits, with VSCR NJ off and on. After each
 * instruction it folds the result and VSCR (mfvscr) into a checksum, and
 * the compares' CR6. It prints one line of checksums. Left out: the
 * estimates (each CPU's tables; checked against the Cell tables in kat.rs)
 * and vmaddfp and vnmsubfp (Xenon rounds the product first, QEMU fuses;
 * Xenia's tests check them).
 */

typedef unsigned long long u64;
typedef unsigned int u32;
typedef __vector unsigned int vu;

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

static const u32 ops[][4] __attribute__((aligned(16))) = {
    { 0x00000000u, 0x80000000u, 0x3f800000u, 0xbf800000u },
    { 0x00000001u, 0x807fffffu, 0x00800000u, 0x7f7fffffu },
    { 0x7f800000u, 0xff800000u, 0x7fc00001u, 0xffa00002u },
    { 0x3fc00000u, 0x40200000u, 0xbfc00000u, 0x3f000000u },
    { 0x4effffffu, 0x4f000000u, 0xcf000001u, 0x4f800000u },
    { 0x3dcccccdu, 0x40490fdbu, 0xc2c80000u, 0x5f000000u },
    { 0x00400000u, 0x0c000000u, 0x34000000u, 0x4b7fffffu },
    { 0x3f7fffffu, 0x3f800001u, 0xbf000001u, 0x4b000001u },
};
#define NOPS (sizeof(ops) / sizeof(ops[0]))

static u64 sum;

static void mix(u64 v)
{
    sum = (sum ^ v) * 0x100000001b3ull;
    sum ^= sum >> 29;
}

static vu scratch __attribute__((aligned(16)));

static void mixv(vu v)
{
    scratch = v;
    const u32 *w = (const u32 *)&scratch;
    mix(((u64)w[0] << 32) | w[1]);
    mix(((u64)w[2] << 32) | w[3]);
}

static void set_nj(int nj)
{
    vu v = { 0, 0, 0, nj ? 0x10000u : 0u };
    __asm__ volatile("mtvscr %0" : : "v"(v));
}

static void mixvscr(int nj)
{
    vu s;
    __asm__ volatile("mfvscr %0" : "=v"(s));
    mixv(s);
    set_nj(nj);
}

static vu ld(unsigned i)
{
    return *(const vu *)ops[i];
}

#define V2(name, insn)                                                      \
    __attribute__((noinline)) static vu name(vu a, vu b)                    \
    {                                                                       \
        vu r;                                                               \
        __asm__ volatile(insn " %0,%1,%2" : "=v"(r) : "v"(a), "v"(b));      \
        return r;                                                           \
    }
#define V1(name, insn)                                                      \
    __attribute__((noinline)) static vu name(vu b)                          \
    {                                                                       \
        vu r;                                                               \
        __asm__ volatile(insn " %0,%1" : "=v"(r) : "v"(b));                 \
        return r;                                                           \
    }
#define VU(name, insn, u)                                                   \
    __attribute__((noinline)) static vu name(vu b)                          \
    {                                                                       \
        vu r;                                                               \
        __asm__ volatile(insn " %0,%1," #u : "=v"(r) : "v"(b));             \
        return r;                                                           \
    }
#define VC(name, insn)                                                      \
    __attribute__((noinline)) static vu name(vu a, vu b)                    \
    {                                                                       \
        vu r;                                                               \
        u32 cr;                                                             \
        __asm__ volatile(insn ". %0,%2,%3\n\tmfcr %1" : "=v"(r), "=r"(cr) : "v"(a), "v"(b) : "cr6"); \
        mix(cr & 0xf0u);                                                    \
        return r;                                                           \
    }

V2(vaddfp_, "vaddfp") V2(vsubfp_, "vsubfp") V2(vmaxfp_, "vmaxfp") V2(vminfp_, "vminfp")
VC(vcmpeqfp_, "vcmpeqfp") VC(vcmpgefp_, "vcmpgefp") VC(vcmpgtfp_, "vcmpgtfp") VC(vcmpbfp_, "vcmpbfp")
V1(vrfin_, "vrfin") V1(vrfiz_, "vrfiz") V1(vrfip_, "vrfip") V1(vrfim_, "vrfim")
VU(vctsxs0_, "vctsxs", 0) VU(vctsxs5_, "vctsxs", 5) VU(vctsxs31_, "vctsxs", 31)
VU(vctuxs0_, "vctuxs", 0) VU(vctuxs7_, "vctuxs", 7) VU(vctuxs31_, "vctuxs", 31)
VU(vcfsx0_, "vcfsx", 0) VU(vcfsx9_, "vcfsx", 9) VU(vcfsx31_, "vcfsx", 31)
VU(vcfux0_, "vcfux", 0) VU(vcfux3_, "vcfux", 3) VU(vcfux31_, "vcfux", 31)

typedef vu (*op2)(vu, vu);
typedef vu (*op1)(vu);

static const op2 two[] = {
    vaddfp_, vsubfp_, vmaxfp_, vminfp_, vcmpeqfp_, vcmpgefp_, vcmpgtfp_, vcmpbfp_,
};
static const op1 one[] = {
    vrfin_, vrfiz_, vrfip_, vrfim_, vctsxs0_, vctsxs5_, vctsxs31_, vctuxs0_, vctuxs7_,
    vctuxs31_, vcfsx0_, vcfsx9_, vcfsx31_, vcfux0_, vcfux3_, vcfux31_,
};

static vu rot(vu v, unsigned k)
{
    scratch = v;
    u32 *w = (u32 *)&scratch;
    vu r;
    u32 *o = (u32 *)&r;
    for (unsigned i = 0; i < 4; i++)
        o[i] = w[(i + k) & 3];
    return r;
}

static u64 run(int nj)
{
    sum = 0;
    set_nj(nj);
    for (unsigned k = 0; k < sizeof(two) / sizeof(two[0]); k++)
        for (unsigned i = 0; i < NOPS; i++)
            for (unsigned j = 0; j < NOPS; j++)
                for (unsigned s = 0; s < 4; s++) {
                    mixv(two[k](ld(i), rot(ld(j), s)));
                    mixvscr(nj);
                }
    for (unsigned k = 0; k < sizeof(one) / sizeof(one[0]); k++)
        for (unsigned i = 0; i < NOPS; i++) {
            mixv(one[k](ld(i)));
            mixvscr(nj);
        }
    return sum;
}

void _start_c(void)
{
    hex(run(0));
    hex(run(1));
    out[outn - 1] = '\n';
    sys3(4, 1, (long)out, outn);
    sys3(1, 0, 0, 0);
    for (;;) {
    }
}
