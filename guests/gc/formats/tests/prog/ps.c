/* The second test DOL: the 750's paired singles, quantized loads and
 * stores through the GQRs, and its scalar floating point, each result
 * printed in hex through the debug UART, so a run on relift and a run on
 * Dolphin can be compared line by line. Every case runs twice: FPSCR[NI]
 * clear, then set (Dolphin hwtests cputest/ni.cpp, run on consoles: with
 * NI set, denormal results are flushed to zero; inputs never are).
 * Freestanding; built by build.sh. */

#include "exi_uart.h"

#define MTSPR(n, v) __asm__ volatile("mtspr " #n ",%0\n\tisync" ::"r"(v))

static u32 out[4] __attribute__((aligned(32)));

static void report(const char *name, u32 n)
{
	u32 i;
	out_s(name);
	out_c(':');
	for (i = 0; i < n; i++) {
		out_c(' ');
		out_hex(out[i]);
	}
	out_c('\n');
}

/* Single-precision bit patterns used as operands. */
static const u32 ops[][2] __attribute__((aligned(8))) = {
	{0x3f800000, 0x40400000}, /* 1, 3 */
	{0x3eaaaaab, 0xc0200000}, /* 1/3, -2.5 */
	{0x3f800001, 0x7f7fffff}, /* 1 + ulp, max */
	{0x00000001, 0x80800000}, /* smallest subnormal, -min normal */
	{0x4e6e6b28, 0x3dcccccd}, /* 1e9, 0.1 */
	{0x7f800000, 0x00000000}, /* inf, 0 */
};
#define NOPS (sizeof ops / sizeof ops[0])

/* A paired-single instruction on f1 = ops[a], f2 = ops[b], f3 = ops[c],
 * result f4 stored as two singles. */
#define PSOP(name, insn)                                                     \
	do {                                                                 \
		u32 a, b, c;                                                 \
		for (a = 0; a < NOPS; a += 2)                                \
			for (b = 1; b < NOPS; b += 2) {                      \
				c = (a + b) % NOPS;                          \
				out[0] = out[1] = 0;                         \
				__asm__ volatile(                            \
				    "psq_l 1,0(%1),0,0\n\t"                  \
				    "psq_l 2,0(%2),0,0\n\t"                  \
				    "psq_l 3,0(%3),0,0\n\t"                  \
				    "ps_mr 4,1\n\t" insn "\n\t"              \
				    "psq_st 4,0(%0),0,0" ::"b"(out),         \
				    "b"(ops[a]), "b"(ops[b]), "b"(ops[c])    \
				    : "fr1", "fr2", "fr3", "fr4", "memory"); \
				report(name, 2);                             \
			}                                                    \
	} while (0)

static const u8 qbytes[8] __attribute__((aligned(8))) = {0x80, 0x7f, 0x01, 0xff,
							0x80, 0x00, 0x7f, 0xfe};

static void quantized_loads(void)
{
	static const u32 types[] = {4, 5, 6, 7};
	static const u32 scales[] = {0, 3, 63, 32};
	u32 t, s, w;
	for (t = 0; t < 4; t++)
		for (s = 0; s < 4; s++)
			for (w = 0; w < 2; w++) {
				u32 gqr = (scales[s] << 24) | (types[t] << 16);
				MTSPR(913, gqr);
				out[0] = out[1] = 0;
				if (w)
					__asm__ volatile("psq_l 1,0(%1),1,1\n\t"
							 "psq_st 1,0(%0),0,0" ::"b"(out),
							 "b"(qbytes)
							 : "fr1", "memory");
				else
					__asm__ volatile("psq_l 1,0(%1),0,1\n\t"
							 "psq_st 1,0(%0),0,0" ::"b"(out),
							 "b"(qbytes)
							 : "fr1", "memory");
				out[2] = gqr | w;
				report("psq_l", 3);
			}
}

static const u32 svals[][2] __attribute__((aligned(8))) = {
	{0x43964000, 0xc0e80000}, /* 300.5, -7.25 */
	{0xce6e6b28, 0x477fffc0}, /* -1e9, 65535.75 */
	{0x3f000000, 0xbf000000}, /* 0.5, -0.5 */
	{0x3fc00000, 0xc0200000}, /* 1.5, -2.5 */
	{0x7f800000, 0xff800000}, /* inf, -inf */
};

static void quantized_stores(void)
{
	static const u32 types[] = {4, 5, 6, 7};
	static const u32 scales[] = {0, 2, 62};
	u32 v, t, s;
	for (v = 0; v < sizeof svals / sizeof svals[0]; v++)
		for (t = 0; t < 4; t++)
			for (s = 0; s < 3; s++) {
				u32 gqr = (scales[s] << 8) | types[t];
				MTSPR(914, gqr);
				out[0] = out[1] = 0;
				__asm__ volatile("psq_l 1,0(%1),0,0\n\t"
						 "psq_st 1,0(%0),0,2" ::"b"(out),
						 "b"(svals[v])
						 : "fr1", "memory");
				out[2] = gqr;
				report("psq_st", 3);
			}
}

/* Scalar single and double operations on the 750. */
#define FOP(name, insn)                                                      \
	do {                                                                 \
		u32 a, b;                                                    \
		for (a = 0; a < NOPS; a++)                                   \
			for (b = 0; b < 2; b++) {                            \
				out[0] = out[1] = 0;                         \
				__asm__ volatile(                            \
				    "lfs 1,0(%1)\n\t"                        \
				    "lfs 2,4(%1)\n\t"                        \
				    "lfs 3,0(%2)\n\t" insn "\n\t"            \
				    "stfd 4,0(%0)" ::"b"(out),               \
				    "b"(ops[a]), "b"(ops[(a + b + 1) % NOPS]) \
				    : "fr1", "fr2", "fr3", "fr4", "memory"); \
				report(name, 2);                             \
			}                                                    \
	} while (0)

/* Prints FPSCR as it is (the boot's, then the first pass's), then sets it
 * to `v` (all fields). */
static void fpscr(u32 v)
{
	static u32 in[2] __attribute__((aligned(8)));
	__asm__ volatile("mffs 0\n\tstfd 0,0(%0)" ::"b"(out) : "fr0", "memory");
	out_s("fpscr before:");
	out_c(' ');
	out_hex(out[1]);
	out_c('\n');
	in[0] = 0;
	in[1] = v;
	__asm__ volatile("lfd 0,0(%0)\n\tmtfsf 0xff,0" ::"b"(in) : "fr0", "memory");
}

/* Every case, under FPSCR `v` (round to nearest; NI from `v`). */
static void cases(u32 v)
{
	out_s(v & 4 ? "NI=1\n" : "NI=0\n");
	PSOP("ps_add", "ps_add 4,1,2");
	PSOP("ps_sub", "ps_sub 4,1,2");
	PSOP("ps_mul", "ps_mul 4,1,3");
	PSOP("ps_div", "ps_div 4,1,2");
	PSOP("ps_madd", "ps_madd 4,1,3,2");
	PSOP("ps_nmsub", "ps_nmsub 4,1,3,2");
	PSOP("ps_muls0", "ps_muls0 4,1,3");
	PSOP("ps_madds1", "ps_madds1 4,1,3,2");
	PSOP("ps_sum0", "ps_sum0 4,1,3,2");
	PSOP("ps_sum1", "ps_sum1 4,1,3,2");
	PSOP("ps_merge01", "ps_merge01 4,1,2");
	PSOP("ps_merge10", "ps_merge10 4,1,2");
	PSOP("ps_sel", "ps_sel 4,1,2,3");
	PSOP("ps_neg", "ps_neg 4,1");
	PSOP("ps_res", "ps_res 4,2");
	PSOP("ps_rsqrte", "ps_rsqrte 4,1");
	quantized_loads();
	quantized_stores();
	FOP("fmadds", "fmadds 4,1,3,2");
	FOP("fmadd", "fmadd 4,1,3,2");
	FOP("fdivs", "fdivs 4,1,2");
	FOP("fres", "fres 4,1");
	FOP("frsqrte", "frsqrte 4,1");
	FOP("frsp", "fmul 4,1,3\n\tfrsp 4,4");
	FOP("fctiwz", "fctiwz 4,1");
}

void main_(void)
{
	MTSPR(920, 0xa0000000u); /* HID2: LSQE, PSE */
	MTSPR(912, 0u);		 /* GQR0: floats */
	out_s("relift gc ps test\n");
	fpscr(0);
	cases(0);
	fpscr(4);
	cases(4);
	out_s("the end\n");
	for (;;)
		;
}