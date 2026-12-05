/*
 * The VMX integer, logical, permute, pack, multiply-sum, load and store
 * instructions through inline assembly, over vectors that reach the
 * saturation, sign and carry edges. After each instruction it folds the
 * result and VSCR (mfvscr) into a checksum, and it checks the record forms
 * of the compares through CR6. It prints one line of checksums. The
 * element loads (lvebx, lvehx, lvewx) are left out: the manual leaves the
 * other elements undefined, and QEMU keeps them where Xenon loads the
 * quadword; Xenia's tests check those.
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
    { 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u },
    { 0xffffffffu, 0xffffffffu, 0xffffffffu, 0xffffffffu },
    { 0x7f7f7f7fu, 0x7fff7fffu, 0x7fffffffu, 0x01010101u },
    { 0x80808080u, 0x80008000u, 0x80000000u, 0xfefefefeu },
    { 0x00010203u, 0x04050607u, 0x08090a0bu, 0x0c0d0e0fu },
    { 0x1f1e1d1cu, 0x13121110u, 0x0b0a0908u, 0x07060504u },
    { 0x01ff7f80u, 0x8001ffffu, 0x00007fffu, 0x12345678u },
    { 0xdeadbeefu, 0xcafebabeu, 0x0badf00du, 0x8badf00du },
    { 0x00000003u, 0x00000007u, 0x0000001fu, 0x00000021u },
    { 0x03030303u, 0x05050505u, 0x07070707u, 0x0f0f0f0fu },
    { 0xfffefdfcu, 0x0000ffffu, 0x80000001u, 0x7ffffffeu },
    { 0x00ff00ffu, 0xff00ff00u, 0x55aa55aau, 0xaa55aa55u },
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

static void mixsat(void)
{
    vu s;
    __asm__ volatile("mfvscr %0" : "=v"(s));
    mixv(s);
    vu z = { 0, 0, 0, 0 };
    __asm__ volatile("mtvscr %0" : : "v"(z));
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
#define V3(name, insn)                                                      \
    __attribute__((noinline)) static vu name(vu a, vu b, vu c)              \
    {                                                                       \
        vu r;                                                               \
        __asm__ volatile(insn " %0,%1,%2,%3" : "=v"(r) : "v"(a), "v"(b), "v"(c)); \
        return r;                                                           \
    }
#define V1(name, insn)                                                      \
    __attribute__((noinline)) static vu name(vu b)                          \
    {                                                                       \
        vu r;                                                               \
        __asm__ volatile(insn " %0,%1" : "=v"(r) : "v"(b));                 \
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

V2(vaddubm_, "vaddubm") V2(vadduhm_, "vadduhm") V2(vadduwm_, "vadduwm")
V2(vsububm_, "vsububm") V2(vsubuhm_, "vsubuhm") V2(vsubuwm_, "vsubuwm")
V2(vaddubs_, "vaddubs") V2(vadduhs_, "vadduhs") V2(vadduws_, "vadduws")
V2(vaddsbs_, "vaddsbs") V2(vaddshs_, "vaddshs") V2(vaddsws_, "vaddsws")
V2(vsububs_, "vsububs") V2(vsubuhs_, "vsubuhs") V2(vsubuws_, "vsubuws")
V2(vsubsbs_, "vsubsbs") V2(vsubshs_, "vsubshs") V2(vsubsws_, "vsubsws")
V2(vaddcuw_, "vaddcuw") V2(vsubcuw_, "vsubcuw")
V2(vavgub_, "vavgub") V2(vavguh_, "vavguh") V2(vavguw_, "vavguw")
V2(vavgsb_, "vavgsb") V2(vavgsh_, "vavgsh") V2(vavgsw_, "vavgsw")
V2(vmaxub_, "vmaxub") V2(vmaxuh_, "vmaxuh") V2(vmaxuw_, "vmaxuw")
V2(vmaxsb_, "vmaxsb") V2(vmaxsh_, "vmaxsh") V2(vmaxsw_, "vmaxsw")
V2(vminub_, "vminub") V2(vminuh_, "vminuh") V2(vminuw_, "vminuw")
V2(vminsb_, "vminsb") V2(vminsh_, "vminsh") V2(vminsw_, "vminsw")
V2(vslb_, "vslb") V2(vslh_, "vslh") V2(vslw_, "vslw")
V2(vsrb_, "vsrb") V2(vsrh_, "vsrh") V2(vsrw_, "vsrw")
V2(vsrab_, "vsrab") V2(vsrah_, "vsrah") V2(vsraw_, "vsraw")
V2(vrlb_, "vrlb") V2(vrlh_, "vrlh") V2(vrlw_, "vrlw")
V2(vand_, "vand") V2(vandc_, "vandc") V2(vor_, "vor") V2(vxor_, "vxor") V2(vnor_, "vnor")
V2(vsl_, "vsl") V2(vsr_, "vsr") V2(vslo_, "vslo") V2(vsro_, "vsro")
V2(vmrghb_, "vmrghb") V2(vmrghh_, "vmrghh") V2(vmrghw_, "vmrghw")
V2(vmrglb_, "vmrglb") V2(vmrglh_, "vmrglh") V2(vmrglw_, "vmrglw")
V2(vpkuhum_, "vpkuhum") V2(vpkuwum_, "vpkuwum") V2(vpkuhus_, "vpkuhus") V2(vpkuwus_, "vpkuwus")
V2(vpkshss_, "vpkshss") V2(vpkswss_, "vpkswss") V2(vpkshus_, "vpkshus") V2(vpkswus_, "vpkswus")
V2(vpkpx_, "vpkpx")
V2(vmuleub_, "vmuleub") V2(vmuleuh_, "vmuleuh") V2(vmulesb_, "vmulesb") V2(vmulesh_, "vmulesh")
V2(vmuloub_, "vmuloub") V2(vmulouh_, "vmulouh") V2(vmulosb_, "vmulosb") V2(vmulosh_, "vmulosh")
V2(vsum4ubs_, "vsum4ubs") V2(vsum4sbs_, "vsum4sbs") V2(vsum4shs_, "vsum4shs")
V2(vsum2sws_, "vsum2sws") V2(vsumsws_, "vsumsws")
V2(vcmpequb_, "vcmpequb") V2(vcmpequh_, "vcmpequh") V2(vcmpequw_, "vcmpequw")
V2(vcmpgtub_, "vcmpgtub") V2(vcmpgtuh_, "vcmpgtuh") V2(vcmpgtuw_, "vcmpgtuw")
V2(vcmpgtsb_, "vcmpgtsb") V2(vcmpgtsh_, "vcmpgtsh") V2(vcmpgtsw_, "vcmpgtsw")
VC(vcmpequbr_, "vcmpequb") VC(vcmpgtuhr_, "vcmpgtuh") VC(vcmpgtswr_, "vcmpgtsw")
V3(vperm_, "vperm") V3(vsel_, "vsel")
V3(vmhaddshs_, "vmhaddshs") V3(vmhraddshs_, "vmhraddshs") V3(vmladduhm_, "vmladduhm")
V3(vmsumubm_, "vmsumubm") V3(vmsummbm_, "vmsummbm") V3(vmsumuhm_, "vmsumuhm")
V3(vmsumuhs_, "vmsumuhs") V3(vmsumshm_, "vmsumshm") V3(vmsumshs_, "vmsumshs")
V1(vupkhsb_, "vupkhsb") V1(vupkhsh_, "vupkhsh") V1(vupklsb_, "vupklsb") V1(vupklsh_, "vupklsh")
V1(vupkhpx_, "vupkhpx") V1(vupklpx_, "vupklpx")

typedef vu (*op2)(vu, vu);
typedef vu (*op3)(vu, vu, vu);
typedef vu (*op1)(vu);

static const op2 two[] = {
    vaddubm_, vadduhm_, vadduwm_, vsububm_, vsubuhm_, vsubuwm_, vaddubs_, vadduhs_, vadduws_,
    vaddsbs_, vaddshs_, vaddsws_, vsububs_, vsubuhs_, vsubuws_, vsubsbs_, vsubshs_, vsubsws_,
    vaddcuw_, vsubcuw_, vavgub_, vavguh_, vavguw_, vavgsb_, vavgsh_, vavgsw_, vmaxub_, vmaxuh_,
    vmaxuw_, vmaxsb_, vmaxsh_, vmaxsw_, vminub_, vminuh_, vminuw_, vminsb_, vminsh_, vminsw_,
    vslb_, vslh_, vslw_, vsrb_, vsrh_, vsrw_, vsrab_, vsrah_, vsraw_, vrlb_, vrlh_, vrlw_,
    vand_, vandc_, vor_, vxor_, vnor_, vsl_, vsr_, vslo_, vsro_, vmrghb_, vmrghh_, vmrghw_,
    vmrglb_, vmrglh_, vmrglw_, vpkuhum_, vpkuwum_, vpkuhus_, vpkuwus_, vpkshss_, vpkswss_,
    vpkshus_, vpkswus_, vpkpx_, vmuleub_, vmuleuh_, vmulesb_, vmulesh_, vmuloub_, vmulouh_,
    vmulosb_, vmulosh_, vsum4ubs_, vsum4sbs_, vsum4shs_, vsum2sws_, vsumsws_, vcmpequb_,
    vcmpequh_, vcmpequw_, vcmpgtub_, vcmpgtuh_, vcmpgtuw_, vcmpgtsb_, vcmpgtsh_, vcmpgtsw_,
    vcmpequbr_, vcmpgtuhr_, vcmpgtswr_,
};
static const op3 three[] = {
    vperm_, vsel_, vmhaddshs_, vmhraddshs_, vmladduhm_, vmsumubm_, vmsummbm_, vmsumuhm_,
    vmsumuhs_, vmsumshm_, vmsumshs_,
};
static const op1 one[] = { vupkhsb_, vupkhsh_, vupklsb_, vupklsh_, vupkhpx_, vupklpx_ };

static u64 run_two(unsigned lo, unsigned hi)
{
    sum = 0;
    for (unsigned k = lo; k < hi; k++)
        for (unsigned i = 0; i < NOPS; i++)
            for (unsigned j = 0; j < NOPS; j++) {
                mixv(two[k](ld(i), ld(j)));
                mixsat();
            }
    return sum;
}

static u64 run_three(void)
{
    sum = 0;
    for (unsigned k = 0; k < sizeof(three) / sizeof(three[0]); k++)
        for (unsigned i = 0; i < NOPS; i++)
            for (unsigned j = 0; j < NOPS; j += 2)
                for (unsigned l = 1; l < NOPS; l += 3) {
                    mixv(three[k](ld(i), ld(j), ld(l)));
                    mixsat();
                }
    return sum;
}

#define SLDOI(n)                                                            \
    __asm__ volatile("vsldoi %0,%1,%2," #n : "=v"(r) : "v"(a), "v"(b)); mixv(r);
#define SPLT(insn, n)                                                       \
    __asm__ volatile(insn " %0,%1," #n : "=v"(r) : "v"(a)); mixv(r);
#define SPLTI(insn, n)                                                      \
    __asm__ volatile(insn " %0," #n : "=v"(r)); mixv(r);

static u64 run_misc(void)
{
    static unsigned char mem[64] __attribute__((aligned(16)));
    sum = 0;
    for (unsigned k = 0; k < sizeof(one) / sizeof(one[0]); k++)
        for (unsigned i = 0; i < NOPS; i++)
            mixv(one[k](ld(i)));
    for (unsigned i = 0; i < NOPS; i++) {
        vu a = ld(i), b = ld((i + 5) % NOPS), r;
        SLDOI(0) SLDOI(1) SLDOI(7) SLDOI(8) SLDOI(15)
        SPLT("vspltb", 0) SPLT("vspltb", 9) SPLT("vspltb", 15)
        SPLT("vsplth", 0) SPLT("vsplth", 5) SPLT("vsplth", 7)
        SPLT("vspltw", 0) SPLT("vspltw", 3)
    }
    {
        vu r;
        SPLTI("vspltisb", 0) SPLTI("vspltisb", 15) SPLTI("vspltisb", -16) SPLTI("vspltisb", -1)
        SPLTI("vspltish", 7) SPLTI("vspltish", -9) SPLTI("vspltisw", 15) SPLTI("vspltisw", -16)
    }
    for (unsigned off = 0; off < 16; off++) {
        vu r;
        __asm__ volatile("lvsl %0,0,%1" : "=v"(r) : "r"(mem + off));
        mixv(r);
        __asm__ volatile("lvsr %0,0,%1" : "=v"(r) : "r"(mem + off));
        mixv(r);
    }
    for (unsigned off = 0; off < 16; off++) {
        for (unsigned i = 0; i < 64; i++)
            mem[i] = (unsigned char)(i * 7 + 3);
        vu v = ld(7);
        __asm__ volatile("stvebx %0,0,%1" : : "v"(v), "r"(mem + 16 + off) : "memory");
        __asm__ volatile("stvehx %0,0,%1" : : "v"(v), "r"(mem + 32 + off) : "memory");
        __asm__ volatile("stvewx %0,0,%1" : : "v"(v), "r"(mem + 48 + off) : "memory");
        __asm__ volatile("stvx %0,0,%1" : : "v"(v), "r"(mem + off) : "memory");
        for (unsigned i = 0; i < 64; i += 8) {
            u64 w = 0;
            for (unsigned j = 0; j < 8; j++)
                w = (w << 8) | mem[i + j];
            mix(w);
        }
        vu r;
        __asm__ volatile("lvx %0,0,%1" : "=v"(r) : "r"(mem + 16 + off) : "memory");
        mixv(r);
        __asm__ volatile("lvxl %0,0,%1" : "=v"(r) : "r"(mem + 32 + off) : "memory");
        mixv(r);
    }
    return sum;
}

void _start_c(void)
{
    vu z = { 0, 0, 0, 0 };
    __asm__ volatile("mtvscr %0" : : "v"(z));
    hex(run_two(0, 33));
    hex(run_two(33, 66));
    hex(run_two(66, sizeof(two) / sizeof(two[0])));
    hex(run_three());
    hex(run_misc());
    out[outn - 1] = '\n';
    sys3(4, 1, (long)out, outn);
    sys3(1, 0, 0, 0);
    for (;;) {
    }
}
