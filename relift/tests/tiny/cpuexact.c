// A guest program for the host CPU target test (e2e_cpu_exact.rs): it runs
// AArch64 FP, SIMD, crypto and integer instructions over special and random
// operands under eight FPCR modes (rounding modes, FZ, DN, AHP) and prints,
// per mode and operation, a hash of every result and the FPSR flags it set.
// The lifted program must print the same lines whatever host CPU it was
// compiled for. Rebuild cpuexact.bin with `sh cpuexact.sh`.

__asm__(".section .text.start, \"ax\"\n"
        "        .globl _start\n"
        "_start: b start\n"
        "        .long mod0 - _start\n"
        "mod0:   .ascii \"MOD0\"\n"
        "        .long 0xa000 - 8\n"
        "        .long 0xb000 - 8\n"
        "        .long 0x13000 - 8\n"
        "        .long 0\n"
        "        .long 0\n"
        "        .long 0xa000 - 8\n"
        "start:  adr x9, _start\n"
        "        add x9, x9, #0x13, lsl #12\n"
        "        mov sp, x9\n"
        "        bl main\n"
        "        svc #0x7\n"
        "        b .\n");

typedef unsigned long u64;
typedef unsigned int u32;
typedef unsigned short u16;
typedef unsigned long v2 __attribute__((vector_size(16)));

static void print(const char *s, u64 n) {
    register const char *x0 __asm__("x0") = s;
    register u64 x1 __asm__("x1") = n;
    __asm__ volatile("svc #0x27" : : "r"(x0), "r"(x1) : "memory");
}

/* Special values first, then random bit patterns and random normals. */
static const u32 SP32[] = {
    0x00000000, 0x80000000, 0x3f800000, 0xbf800000, 0x00000001, 0x807fffff, 0x00800000, 0x7f7fffff,
    0xff7fffff, 0x7f800000, 0xff800000, 0x7fc00001, 0x7f800001, 0xffbfffff, 0x3fc00000, 0x3f000000,
    0x4f000000, 0xcf000000, 0x5f000000, 0x5f800000, 0x3effffff, 0x3f800001, 0x4b000001, 0x00400000,
    0x34000000, 0x0c000000, 0x7e800000, 0x40490fdb, 0xc0490fdb, 0x3eaaaaab, 0x477fe000, 0x387fc000,
    0x33800000, 0x4effffff, 0xdf000001, 0x3f7fffff,
};
static const u64 SP64[] = {
    0x0000000000000000, 0x8000000000000000, 0x3ff0000000000000, 0xbff0000000000000, 0x0000000000000001,
    0x800fffffffffffff, 0x0010000000000000, 0x7fefffffffffffff, 0xffefffffffffffff, 0x7ff0000000000000,
    0xfff0000000000000, 0x7ff8000000000001, 0x7ff0000000000001, 0xfff7ffffffffffff, 0x3ff8000000000000,
    0x3fe0000000000000, 0x41e0000000000000, 0xc1e0000000000000, 0x43e0000000000000, 0x43f0000000000000,
    0x3fdfffffffffffff, 0x3ff0000000000001, 0x4330000000000001, 0x0008000000000000, 0x3810000000000000,
    0x36a0000000000000, 0x47efffffe0000000, 0x400921fb54442d18, 0xc00921fb54442d18, 0x3fd5555555555555,
    0x380fffffe0000000, 0x41dfffffffc00000, 0xc3e0000000000001, 0x3fefffffffffffff,
};
static const u16 SP16[] = {
    0x0000, 0x8000, 0x0001, 0x03ff, 0x0400, 0x7bff, 0x7c00, 0xfc00,
    0x7c01, 0x7e00, 0xfe01, 0x3c00, 0xbc00, 0x3555, 0x3e00, 0x83ff,
};

#define N 48
enum { S, D, H, R };

/* One array, indexed by the input kind: a table of pointers to four arrays would
 * hold absolute addresses, and the program does not know where it is loaded. */
static v2 ins[4][N];
static u64 lcg; /* in .bss: the program has no writable data segment */

static u64 rnd(void) {
    lcg = lcg * 6364136223846793005ul + 1442695040888963407ul;
    return lcg ^ (lcg >> 29);
}

static u32 rnd32(int k) {
    if (k < (int)(sizeof SP32 / 4))
        return SP32[k];
    u64 r = rnd();
    if (r & 1) /* a normal of moderate size */
        return (u32)((r >> 8) & 0x807fffff) | ((u32)(100 + ((r >> 40) % 56)) << 23);
    return (u32)(r >> 16);
}

static u64 rnd64(int k) {
    if (k < (int)(sizeof SP64 / 8))
        return SP64[k];
    u64 r = rnd();
    if (r & 1)
        return (r & 0x800fffffffffffff) | ((u64)(1000 + ((r >> 40) % 48)) << 52);
    return r;
}

static void setup(void) {
    lcg = 0x243f6a8885a308d3;
    u32 s32[N];
    u64 s64[N];
    for (int k = 0; k < N; k++) {
        s32[k] = rnd32(k);
        s64[k] = rnd64(k);
    }
    for (int k = 0; k < N; k++) {
        ins[S][k] = (v2){s32[k] | (u64)s32[(k + 5) % N] << 32, s32[(k + 11) % N] | (u64)s32[(k + 23) % N] << 32};
        ins[D][k] = (v2){s64[k], s64[(k + 7) % N]};
        u64 h[2] = {0, 0};
        for (int l = 0; l < 8; l++) {
            u64 x = k < 16 && l == 0 ? SP16[k] : (l & 1 ? SP16[(k + l) % 16] : (rnd() >> 20) & 0xffff);
            h[l / 4] |= x << (16 * (l % 4));
        }
        ins[H][k] = (v2){h[0], h[1]};
        ins[R][k] = k < 8 ? (v2){s64[k * 3], (u64)s32[k] * 0x9e3779b97f4a7c15} : (v2){rnd(), rnd()};
    }
}

/* Operations on vector registers: %0 is the result, holding c before (for
 * accumulating and inserting instructions), %1 is a and %2 is b. */
#define VOP(name, insn)                                                                                                \
    static v2 name(v2 a, v2 b, v2 c) {                                                                                 \
        __asm__ volatile(insn : "+w"(c) : "w"(a), "w"(b) : "v30", "v31", "cc");                                                             \
        return c;                                                                                                      \
    }
/* Results in a general register (x), from vector inputs. */
#define GOP(name, insn)                                                                                                \
    static v2 name(v2 a, v2 b, v2 c) {                                                                                 \
        u64 x = c[0];                                                                                                  \
        __asm__ volatile(insn : "+r"(x) : "w"(a), "w"(b) : "v31", "cc");                                                             \
        return (v2){x, 0};                                                                                             \
    }
/* Vector results from general-register inputs: %1 is a[0], %2 is b[0]. */
#define IOP(name, insn)                                                                                                \
    static v2 name(v2 a, v2 b, v2 c) {                                                                                 \
        __asm__ volatile(insn : "+w"(c) : "r"(a[0]), "r"(b[0]) : "cc");                                                       \
        return c;                                                                                                      \
    }
/* General-register results from general-register inputs. */
#define XOP(name, insn)                                                                                                \
    static v2 name(v2 a, v2 b, v2 c) {                                                                                 \
        u64 x = c[0];                                                                                                  \
        __asm__ volatile(insn : "+r"(x) : "r"(a[0]), "r"(b[0]) : "x16", "x17", "cc");                                                       \
        return (v2){x, 0};                                                                                             \
    }

/* Scalar single and double. */
VOP(fadd_s, "fadd %s0, %s1, %s2") VOP(fadd_d, "fadd %d0, %d1, %d2")
VOP(fsub_s, "fsub %s0, %s1, %s2") VOP(fsub_d, "fsub %d0, %d1, %d2")
VOP(fmul_s, "fmul %s0, %s1, %s2") VOP(fmul_d, "fmul %d0, %d1, %d2")
VOP(fdiv_s, "fdiv %s0, %s1, %s2") VOP(fdiv_d, "fdiv %d0, %d1, %d2")
VOP(fnmul_s, "fnmul %s0, %s1, %s2") VOP(fnmul_d, "fnmul %d0, %d1, %d2")
VOP(fmax_s, "fmax %s0, %s1, %s2") VOP(fmin_d, "fmin %d0, %d1, %d2")
VOP(fmaxnm_s, "fmaxnm %s0, %s1, %s2") VOP(fminnm_d, "fminnm %d0, %d1, %d2")
VOP(fabd_s, "fabd %s0, %s1, %s2") VOP(fmulx_d, "fmulx %d0, %d1, %d2")
VOP(frecps_s, "frecps %s0, %s1, %s2") VOP(frsqrts_d, "frsqrts %d0, %d1, %d2")
VOP(fmadd_s, "fmadd %s0, %s1, %s2, %s0") VOP(fmadd_d, "fmadd %d0, %d1, %d2, %d0")
VOP(fmsub_s, "fmsub %s0, %s1, %s2, %s0") VOP(fnmadd_d, "fnmadd %d0, %d1, %d2, %d0")
VOP(fnmsub_s, "fnmsub %s0, %s1, %s2, %s0") VOP(fmsub_d, "fmsub %d0, %d1, %d2, %d0")
VOP(fsqrt_s, "fsqrt %s0, %s1") VOP(fsqrt_d, "fsqrt %d0, %d1")
VOP(frinta_s, "frinta %s0, %s1") VOP(frinti_d, "frinti %d0, %d1")
VOP(frintm_s, "frintm %s0, %s1") VOP(frintn_d, "frintn %d0, %d1")
VOP(frintp_s, "frintp %s0, %s1") VOP(frintx_d, "frintx %d0, %d1")
VOP(frintz_s, "frintz %s0, %s1") VOP(frintx_s, "frintx %s0, %s1")
VOP(frecpe_s, "frecpe %s0, %s1") VOP(frsqrte_d, "frsqrte %d0, %d1")
VOP(frsqrte_s, "frsqrte %s0, %s1") VOP(frecpx_d, "frecpx %d0, %d1")
VOP(frecpx_s, "frecpx %s0, %s1") VOP(fmulx_el, "fmulx %s0, %s1, %2.s[3]")
VOP(fcvt_sd, "fcvt %d0, %s1") VOP(fcvt_ds, "fcvt %s0, %d1")
VOP(fcvt_sh, "fcvt %h0, %s1") VOP(fcvt_hs, "fcvt %s0, %h1")
VOP(fcvt_dh, "fcvt %h0, %d1") VOP(fcvt_hd, "fcvt %d0, %h1")
VOP(fcvtxn_d, "fcvtxn %s0, %d1")
VOP(fcvtzs_sfix, "fcvtzs %s0, %s1, #16") VOP(scvtf_dfix, "scvtf %d0, %d1, #8")
VOP(fcmge_s, "fcmge %s0, %s1, %s2") VOP(facgt_d, "facgt %d0, %d1, %d2")
GOP(fcvtzs_wx, "fcvtzs %w0, %s1") GOP(fcvtzu_xd, "fcvtzu %x0, %d1")
GOP(fcvtas_xs, "fcvtas %x0, %s1") GOP(fcvtau_wd, "fcvtau %w0, %d1")
GOP(fcvtms_wd, "fcvtms %w0, %d1") GOP(fcvtmu_xs, "fcvtmu %x0, %s1")
GOP(fcvtns_xd, "fcvtns %x0, %d1") GOP(fcvtps_ws, "fcvtps %w0, %s1")
GOP(fcvtzu_wfix, "fcvtzu %w0, %s1, #20")
GOP(fcmp_s, "fcmp %s1, %s2\n mrs %0, nzcv") GOP(fcmpe_d, "fcmpe %d1, %d2\n mrs %0, nzcv")
GOP(fccmp_s, "cmp %0, #2\n fccmp %s1, %s2, #5, hs\n mrs %0, nzcv")
GOP(fcsel_d, "fcmp %d1, #0.0\n fcsel d31, %d1, %d2, mi\n fmov %0, d31")
IOP(scvtf_sx, "scvtf %s0, %x1") IOP(ucvtf_dx, "ucvtf %d0, %x1")
IOP(scvtf_dw, "scvtf %d0, %w1") IOP(ucvtf_sw, "ucvtf %s0, %w1")
IOP(ucvtf_xfix, "ucvtf %s0, %x1, #33")

/* Vector FP. */
VOP(vfadd_s, "fadd %0.4s, %1.4s, %2.4s") VOP(vfadd_d, "fadd %0.2d, %1.2d, %2.2d")
VOP(vfmul_s, "fmul %0.4s, %1.4s, %2.4s") VOP(vfdiv_d, "fdiv %0.2d, %1.2d, %2.2d")
VOP(vfdiv_s, "fdiv %0.4s, %1.4s, %2.4s") VOP(vfsqrt_s, "fsqrt %0.4s, %1.4s")
VOP(vfmla_s, "fmla %0.4s, %1.4s, %2.4s") VOP(vfmls_d, "fmls %0.2d, %1.2d, %2.2d")
VOP(vfmla_el, "fmla %0.4s, %1.4s, %2.s[1]") VOP(vfmul_el, "fmul %0.2d, %1.2d, %2.d[1]")
VOP(vfaddp_s, "faddp %0.4s, %1.4s, %2.4s") VOP(vfmaxp_s, "fmaxp %0.4s, %1.4s, %2.4s")
VOP(vfminnmp_d, "fminnmp %0.2d, %1.2d, %2.2d") VOP(vfmaxnmv_s, "fmaxnmv %s0, %1.4s")
VOP(vfminv_s, "fminv %s0, %1.4s") VOP(vfabd_s, "fabd %0.4s, %1.4s, %2.4s")
VOP(vfmulx_s, "fmulx %0.4s, %1.4s, %2.4s") VOP(vfrecpe_s, "frecpe %0.4s, %1.4s")
VOP(vfmulx_d, "fmulx %0.2d, %1.2d, %2.2d") VOP(vfmulx_el, "fmulx %0.2d, %1.2d, %2.d[1]")
VOP(vfrsqrte_s, "frsqrte %0.4s, %1.4s") VOP(vfrecps_s, "frecps %0.4s, %1.4s, %2.4s")
VOP(vfrsqrts_s, "frsqrts %0.4s, %1.4s, %2.4s") VOP(vfcvtzs_s, "fcvtzs %0.4s, %1.4s")
VOP(vfcvtnu_d, "fcvtnu %0.2d, %1.2d") VOP(vscvtf_s, "scvtf %0.4s, %1.4s")
VOP(vucvtf_d, "ucvtf %0.2d, %1.2d") VOP(vfcvtn_h, "fcvtn %0.4h, %1.4s")
VOP(vfcvtn2_s, "fcvtn2 %0.4s, %1.2d") VOP(vfcvtl_h, "fcvtl %0.4s, %1.4h")
VOP(vfcvtl2_s, "fcvtl2 %0.2d, %1.4s") VOP(vfcvtxn_d, "fcvtxn %0.2s, %1.2d")
VOP(vfrinta_s, "frinta %0.4s, %1.4s") VOP(vfrintx_d, "frintx %0.2d, %1.2d")
VOP(vfcmgt_s, "fcmgt %0.4s, %1.4s, %2.4s") VOP(vfcmeq_d, "fcmeq %0.2d, %1.2d, %2.2d")
VOP(vfacge_s, "facge %0.4s, %1.4s, %2.4s") VOP(vfneg_s, "fneg %0.4s, %1.4s")
VOP(vfcvtzs_fix, "fcvtzs %0.4s, %1.4s, #12") VOP(vurecpe_s, "urecpe %0.4s, %1.4s")
VOP(vursqrte_s, "ursqrte %0.4s, %1.4s")

/* Vector integer. */
VOP(vmul_h, "mul %0.8h, %1.8h, %2.8h") VOP(vmla_s, "mla %0.4s, %1.4s, %2.4s")
VOP(vsqdmulh_h, "sqdmulh %0.8h, %1.8h, %2.8h") VOP(vsqrdmulh_s, "sqrdmulh %0.4s, %1.4s, %2.4s")
VOP(vsqadd_b, "sqadd %0.16b, %1.16b, %2.16b") VOP(vuqsub_h, "uqsub %0.8h, %1.8h, %2.8h")
VOP(vsshl_s, "sshl %0.4s, %1.4s, %2.4s") VOP(vushl_b, "ushl %0.16b, %1.16b, %2.16b")
VOP(vsrshl_h, "srshl %0.8h, %1.8h, %2.8h") VOP(vsqshl_d, "sqshl %0.2d, %1.2d, %2.2d")
VOP(vuqrshl_s, "uqrshl %0.4s, %1.4s, %2.4s") VOP(vurhadd_b, "urhadd %0.16b, %1.16b, %2.16b")
VOP(vshadd_h, "shadd %0.8h, %1.8h, %2.8h") VOP(vaddp_s, "addp %0.4s, %1.4s, %2.4s")
VOP(vumull_h, "umull %0.4s, %1.4h, %2.4h") VOP(vsmull2_s, "smull2 %0.2d, %1.4s, %2.4s")
VOP(vsqdmlal_h, "sqdmlal %0.4s, %1.4h, %2.4h") VOP(vpmull_b, "pmull %0.8h, %1.8b, %2.8b")
VOP(vpmull_q, "pmull %0.1q, %1.1d, %2.1d") VOP(vpmull2_q, "pmull2 %0.1q, %1.2d, %2.2d")
VOP(vcnt_b, "cnt %0.16b, %1.16b") VOP(vclz_s, "clz %0.4s, %1.4s")
VOP(vcls_h, "cls %0.8h, %1.8h") VOP(vrbit_b, "rbit %0.16b, %1.16b")
VOP(vtbl2, "mov v30.16b, %1.16b\n mov v31.16b, %0.16b\n tbl %0.16b, {v30.16b, v31.16b}, %2.16b")
VOP(vtbx1, "tbx %0.16b, {%1.16b}, %2.16b") VOP(vuzp1_h, "uzp1 %0.8h, %1.8h, %2.8h")
VOP(vzip2_b, "zip2 %0.16b, %1.16b, %2.16b") VOP(vtrn1_s, "trn1 %0.4s, %1.4s, %2.4s")
VOP(vext_b, "ext %0.16b, %1.16b, %2.16b, #7") VOP(vaddv_h, "addv %h0, %1.8h")
VOP(vuaddlv_b, "uaddlv %h0, %1.16b") VOP(vsaddlp_h, "saddlp %0.4s, %1.8h")
VOP(vumaxv_s, "umaxv %s0, %1.4s") VOP(vsminp_b, "sminp %0.16b, %1.16b, %2.16b")
VOP(vsqxtn_s, "sqxtn %0.4h, %1.4s") VOP(vuqxtn2_d, "uqxtn2 %0.4s, %1.2d")
VOP(vsqxtun_h, "sqxtun %0.8b, %1.8h") VOP(vxtn_d, "xtn %0.2s, %1.2d")
VOP(vrev64_h, "rev64 %0.8h, %1.8h") VOP(vabs_b, "abs %0.16b, %1.16b")
VOP(vsqabs_s, "sqabs %0.4s, %1.4s") VOP(vsqneg_d, "sqneg %0.2d, %1.2d")
VOP(vcmhi_h, "cmhi %0.8h, %1.8h, %2.8h") VOP(vcmtst_s, "cmtst %0.4s, %1.4s, %2.4s")
VOP(vbsl, "bsl %0.16b, %1.16b, %2.16b") VOP(vbif, "bif %0.16b, %1.16b, %2.16b")
VOP(vsri_s, "sri %0.4s, %1.4s, #9") VOP(vsli_h, "sli %0.8h, %1.8h, #5")
VOP(vsqrshrn_s, "sqrshrn %0.4h, %1.4s, #7") VOP(vuqrshrn2_d, "uqrshrn2 %0.4s, %1.2d, #13")
VOP(vrshrn_h, "rshrn %0.8b, %1.8h, #3") VOP(vursra_d, "ursra %0.2d, %1.2d, #17")
VOP(vsqshlu_b, "sqshlu %0.16b, %1.16b, #3") VOP(vushll2_b, "ushll2 %0.8h, %1.16b, #2")
VOP(vmovi_ins, "ins %0.s[2], %1.s[1]\n dup v31.8h, %2.h[3]\n eor %0.16b, %0.16b, v31.16b")

/* Crypto and CRC. */
VOP(aese_mc, "aese %0.16b, %1.16b\n aesmc %0.16b, %0.16b") VOP(aesd_imc, "aesd %0.16b, %1.16b\n aesimc %0.16b, %0.16b")
VOP(sha1c, "sha1c %q0, %s1, %2.4s") VOP(sha1p, "sha1p %q0, %s1, %2.4s")
VOP(sha1m, "sha1m %q0, %s1, %2.4s") VOP(sha1h, "sha1h %s0, %s1")
VOP(sha1su0, "sha1su0 %0.4s, %1.4s, %2.4s") VOP(sha1su1, "sha1su1 %0.4s, %1.4s")
VOP(sha256h, "sha256h %q0, %q1, %2.4s") VOP(sha256h2, "sha256h2 %q0, %q1, %2.4s")
VOP(sha256su0, "sha256su0 %0.4s, %1.4s") VOP(sha256su1, "sha256su1 %0.4s, %1.4s, %2.4s")
XOP(crc32b, "crc32b %w0, %w1, %w2") XOP(crc32h, "crc32h %w0, %w1, %w2")
XOP(crc32x, "crc32x %w0, %w1, %x2") XOP(crc32cw, "crc32cw %w0, %w1, %w2")
XOP(crc32cx, "crc32cx %w0, %w1, %x2")

/* Scalar integer. */
XOP(umulh, "umulh %0, %1, %2") XOP(smulh, "smulh %0, %1, %2")
XOP(udiv, "udiv %0, %1, %2") XOP(sdiv_w, "sdiv %w0, %w1, %w2")
XOP(madd, "madd %0, %1, %2, %0") XOP(smaddl, "smaddl %0, %w1, %w2, %0")
XOP(adcs, "cmp %0, %1\n adcs %0, %1, %2\n mrs x16, nzcv\n eor %0, %0, x16")
XOP(extr, "extr %0, %1, %2, #23") XOP(clz_rbit, "clz %w0, %w1\n rbit x16, %2\n add %0, %0, x16")
XOP(cls_rev, "cls %0, %1\n rev16 w16, %w2\n eor %0, %0, x16") XOP(bfm, "bfxil %0, %1, #7, #19\n sbfiz x16, %2, #11, #13\n add %0, %0, x16")
XOP(rorv_asrv, "rorv %0, %1, %2\n asrv x16, %1, %2\n eor %0, %0, x16")

/* Code a C compiler makes: element-wise loops it vectorizes and FP it
 * contracts into fused multiply-adds (the guest was built for AArch64,
 * where contraction is on by default). */
static v2 k_saxpy(v2 a, v2 b, v2 c) {
    float x[16], y[16], z[16];
    for (int i = 0; i < 4; i++) {
        __builtin_memcpy(&x[4 * i], &a, 16);
        __builtin_memcpy(&y[4 * i], &b, 16);
        __builtin_memcpy(&z[4 * i], &c, 16);
    }
    for (int i = 0; i < 16; i++)
        z[i] = x[i] * y[(i + 3) & 15] + z[i] * 0.75f - x[(i + 1) & 15];
    __asm__ volatile("" : : "r"(z) : "memory");
    v2 r;
    __builtin_memcpy(&r, &z[5], 16);
    return r;
}

static v2 k_poly(v2 a, v2 b, v2 c) {
    double x[2], y[2];
    __builtin_memcpy(x, &a, 16);
    __builtin_memcpy(y, &b, 16);
    double r0 = ((x[0] * y[0] + 1.25) * x[0] - y[1]) * x[1] + 3.0 / (y[0] + 0.5);
    double r1 = (x[1] - y[1]) * (x[1] + y[1]) / (x[0] * x[0] + 1.0);
    (void)c;
    v2 r;
    __builtin_memcpy(&r, (double[2]){r0, r1}, 16);
    return r;
}

static v2 k_int(v2 a, v2 b, v2 c) {
    unsigned short x[8], y[8];
    unsigned char z[16];
    __builtin_memcpy(x, &a, 16);
    __builtin_memcpy(y, &b, 16);
    __builtin_memcpy(z, &c, 16);
    for (int i = 0; i < 8; i++) {
        unsigned v = ((unsigned)x[i] * y[i]) >> 7;
        z[i] = v > 255 ? 255 : (unsigned char)v;
        z[i + 8] = (unsigned char)((x[i] ^ (y[i] >> 3)) + z[i + 8]);
    }
    v2 r;
    __builtin_memcpy(&r, z, 16);
    return r;
}

/* The operations, called through a switch: the program is loaded at an
 * address it does not know, so it keeps no pointers in data. */
#define OPS(X) X(fadd_s, S) X(fadd_d, D) X(fsub_s, S) X(fsub_d, D) X(fmul_s, S) X(fmul_d, D) X(fdiv_s, S)             \
    X(fdiv_d, D) X(fnmul_s, S) X(fnmul_d, D) X(fmax_s, S) X(fmin_d, D) X(fmaxnm_s, S) X(fminnm_d, D) X(fabd_s, S)     \
    X(frecps_s, S) X(frsqrts_d, D) X(fmadd_s, S) X(fmadd_d, D) X(fmsub_s, S) X(fnmadd_d, D) X(fnmsub_s, S)            \
    X(fmsub_d, D) X(fsqrt_s, S) X(fsqrt_d, D) X(frinta_s, S) X(frinti_d, D) X(frintm_s, S) X(frintn_d, D)             \
    X(frintp_s, S) X(frintx_d, D) X(frintz_s, S) X(frintx_s, S) X(frecpe_s, S) X(frsqrte_d, D) X(frsqrte_s, S)        \
    X(fcvt_sd, S) X(fcvt_ds, D) X(fcvt_sh, S) X(fcvt_hs, H) X(fcvt_dh, D) X(fcvt_hd, H) X(fcvtxn_d, D)                \
    X(fcvtzs_sfix, S) X(scvtf_dfix, R) X(fcmge_s, S) X(facgt_d, D) X(fcvtzs_wx, S) X(fcvtzu_xd, D) X(fcvtas_xs, S)    \
    X(fcvtau_wd, D) X(fcvtms_wd, D) X(fcvtmu_xs, S) X(fcvtns_xd, D) X(fcvtps_ws, S) X(fcvtzu_wfix, S) X(fcmp_s, S)    \
    X(fcmpe_d, D) X(fccmp_s, S) X(fcsel_d, D) X(scvtf_sx, R) X(ucvtf_dx, R) X(scvtf_dw, R) X(ucvtf_sw, R)             \
    X(ucvtf_xfix, R) X(vfadd_s, S) X(vfadd_d, D) X(vfmul_s, S) X(vfdiv_d, D) X(vfdiv_s, S) X(vfsqrt_s, S)             \
    X(vfmla_s, S) X(vfmls_d, D) X(vfmla_el, S) X(vfmul_el, D) X(vfaddp_s, S) X(vfmaxp_s, S) X(vfminnmp_d, D)          \
    X(vfmaxnmv_s, S) X(vfminv_s, S) X(vfabd_s, S) X(vfrecpe_s, S) X(vfrsqrte_s, S) X(vfrecps_s, S) X(vfrsqrts_s, S)   \
    X(vfcvtzs_s, S) X(vfcvtnu_d, D) X(vscvtf_s, R) X(vucvtf_d, R) X(vfcvtn_h, S) X(vfcvtn2_s, D) X(vfcvtl_h, H)       \
    X(vfcvtl2_s, S) X(vfcvtxn_d, D) X(vfrinta_s, S) X(vfrintx_d, D) X(vfcmgt_s, S) X(vfcmeq_d, D) X(vfacge_s, S)      \
    X(vfneg_s, S) X(vfcvtzs_fix, S) X(vurecpe_s, R) X(vursqrte_s, R) X(vmul_h, R) X(vmla_s, R) X(vsqdmulh_h, R)       \
    X(vsqrdmulh_s, R) X(vsqadd_b, R) X(vuqsub_h, R) X(vsshl_s, R) X(vushl_b, R) X(vsrshl_h, R) X(vsqshl_d, R)         \
    X(vuqrshl_s, R) X(vurhadd_b, R) X(vshadd_h, R) X(vaddp_s, R) X(vumull_h, R) X(vsmull2_s, R) X(vsqdmlal_h, R)      \
    X(vpmull_b, R) X(vpmull_q, R) X(vpmull2_q, R) X(vcnt_b, R) X(vclz_s, R) X(vcls_h, R) X(vrbit_b, R) X(vtbl2, R)    \
    X(vtbx1, R) X(vuzp1_h, R) X(vzip2_b, R) X(vtrn1_s, R) X(vext_b, R) X(vaddv_h, R) X(vuaddlv_b, R) X(vsaddlp_h, R)  \
    X(vumaxv_s, R) X(vsminp_b, R) X(vsqxtn_s, R) X(vuqxtn2_d, R) X(vsqxtun_h, R) X(vxtn_d, R) X(vrev64_h, R)          \
    X(vabs_b, R) X(vsqabs_s, R) X(vsqneg_d, R) X(vcmhi_h, R) X(vcmtst_s, R) X(vbsl, R) X(vbif, R) X(vsri_s, R)        \
    X(vsli_h, R) X(vsqrshrn_s, R) X(vuqrshrn2_d, R) X(vrshrn_h, R) X(vursra_d, R) X(vsqshlu_b, R) X(vushll2_b, R)     \
    X(vmovi_ins, R) X(aese_mc, R) X(aesd_imc, R) X(sha1c, R) X(sha1p, R) X(sha1m, R) X(sha1h, R) X(sha1su0, R)        \
    X(sha1su1, R) X(sha256h, R) X(sha256h2, R) X(sha256su0, R) X(sha256su1, R) X(crc32b, R) X(crc32h, R)              \
    X(crc32x, R) X(crc32cw, R) X(crc32cx, R) X(umulh, R) X(smulh, R) X(udiv, R) X(sdiv_w, R) X(madd, R) X(smaddl, R)  \
    X(adcs, R) X(extr, R) X(clz_rbit, R) X(cls_rev, R) X(bfm, R) X(rorv_asrv, R) X(fmulx_d, D) X(frecpx_d, D)         \
    X(frecpx_s, S) X(fmulx_el, S) X(vfmulx_s, S) X(vfmulx_d, D) X(vfmulx_el, D) X(k_saxpy, S) X(k_poly, D)            \
    X(k_int, R)

#define ENUM(f, in) E_##f,
enum { OPS(ENUM) NOPS };

struct op {
    char name[16];
    int in;
};

#define DESC(f, in) {#f, in},
static const struct op DESCS[] = {OPS(DESC)};

#define CASE(f, in)                                                                                                    \
    case E_##f:                                                                                                        \
        return f(a, b, c);
static v2 call(int o, v2 a, v2 b, v2 c) {
    switch (o) {
        OPS(CASE)
    }
    return c;
}

/* FPCR: RMode bits 23:22, FZ 24, DN 25, AHP 26. */
static const u64 MODES[] = {
    0, 1ul << 22, 2ul << 22, 3ul << 22, 1ul << 24, 1ul << 25, 3ul << 24, 7ul << 24 | 1ul << 22,
};

static u64 fold(u64 h, u64 v) {
    for (int i = 0; i < 8; i++) {
        h ^= (v >> (8 * i)) & 0xff;
        h *= 0x100000001b3ul;
    }
    return h;
}

int main(void) {
    setup();
    static const char hex[] = "0123456789abcdef";
    char line[80];
    for (u64 m = 0; m < sizeof MODES / sizeof MODES[0]; m++) {
        for (int o = 0; o < NOPS; o++) {
            const struct op *op = &DESCS[o];
            const v2 *in = ins[op->in];
            u64 h = 0xcbf29ce484222325ul;
            __asm__ volatile("msr fpcr, %0" : : "r"(MODES[m]));
            for (int i = 0; i < N; i++) {
                for (int j = 0; j < N; j++) {
                    v2 c = in[(i * 7 + j * 13 + 3) % N];
                    __asm__ volatile("msr fpsr, xzr");
                    v2 r = call(o, in[i], in[j], c);
                    u64 fpsr;
                    __asm__ volatile("mrs %0, fpsr" : "=r"(fpsr));
                    h = fold(fold(fold(h, r[0]), r[1]), fpsr);
                }
            }
            __asm__ volatile("msr fpcr, xzr");
            u64 n = 0;
            line[n++] = 'm';
            line[n++] = (char)('0' + m);
            line[n++] = ' ';
            for (const char *s = op->name; *s; s++)
                line[n++] = *s;
            line[n++] = ' ';
            for (int k = 15; k >= 0; k--)
                line[n++] = hex[(h >> (4 * k)) & 15];
            print(line, n);
        }
    }
    print("done", 4);
    return 0;
}
