/*
 * The native side of the XSAVE-family known answers in 64-bit mode
 * (cpus/x86/tests/kat64-xsave/xsave.txt, checked by cpus/x86/tests/kat64_xsave.rs).
 *
 * Each vector sets a fixed state (sixteen YMM registers, MXCSR, and an
 * x87 stack after FNINIT and one or two loads, so every component XCR0
 * enables is out of its initial configuration and XINUSE is all ones),
 * then runs one form with RDI = the 64-byte aligned save area, EDX:EAX =
 * the requested-feature mask. A save form prints the 1024-byte area
 * after it (filled with AAH before); a restore form restores an image
 * the CPU itself saved from a second state, and prints the state after
 * it (FXSAVE image fields, the YMM upper halves).
 *
 *   zig cc -target x86_64-linux-musl -O2 -static -o kat-xsave cpus/x86/gen/kat/runner64-xsave.c
 *   ./kat-xsave > cpus/x86/tests/kat64-xsave/xsave.txt
 *
 * Line formats (hex):
 *   save CODE MASK STATE -> AREA
 *   rstr CODE MASK STATE IMAGE -> STATE
 * STATE is seven fields as FXSAVE and VEXTRACTI128 read them: MXCSR, FCW,
 * FSW, the abridged FTW, ST0 to ST7 (stack order, 80 bits each), XMM0 to
 * XMM15 and the upper halves of YMM0 to YMM15 (comma-separated 128-bit
 * numbers). AREA and IMAGE are the 1024-byte area.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define AREA 1024

static uint8_t area[AREA] __attribute__((aligned(64)));
static uint8_t image[AREA] __attribute__((aligned(64)));
static uint8_t ymm_a[16][32], ymm_b[16][32];
static uint8_t fx[512] __attribute__((aligned(64)));
static uint8_t ymmh_out[16][16];

static void fill(uint8_t y[16][32], uint64_t seed)
{
	for (int r = 0; r < 16; r++)
		for (int i = 0; i < 32; i++) {
			seed = seed * 6364136223846793005ull + 1442695040888963407ull;
			y[r][i] = (uint8_t)(seed >> 56);
		}
}

/* Loads state A or B: the sixteen YMM registers, MXCSR and the x87 stack. */
#define LOAD_STATE(y, x87) \
	"vmovdqu 0*32(%[y]), %%ymm0\n vmovdqu 1*32(%[y]), %%ymm1\n vmovdqu 2*32(%[y]), %%ymm2\n vmovdqu 3*32(%[y]), %%ymm3\n" \
	"vmovdqu 4*32(%[y]), %%ymm4\n vmovdqu 5*32(%[y]), %%ymm5\n vmovdqu 6*32(%[y]), %%ymm6\n vmovdqu 7*32(%[y]), %%ymm7\n" \
	"vmovdqu 8*32(%[y]), %%ymm8\n vmovdqu 9*32(%[y]), %%ymm9\n vmovdqu 10*32(%[y]), %%ymm10\n vmovdqu 11*32(%[y]), %%ymm11\n" \
	"vmovdqu 12*32(%[y]), %%ymm12\n vmovdqu 13*32(%[y]), %%ymm13\n vmovdqu 14*32(%[y]), %%ymm14\n vmovdqu 15*32(%[y]), %%ymm15\n" \
	"ldmxcsr %[mx]\n fninit\n " x87 "\n"

#define CLOBBERS "memory", "xmm0", "xmm1", "xmm2", "xmm3", "xmm4", "xmm5", "xmm6", "xmm7", "xmm8", \
	"xmm9", "xmm10", "xmm11", "xmm12", "xmm13", "xmm14", "xmm15", "st", "st(1)", "st(2)", \
	"st(3)", "st(4)", "st(5)", "st(6)", "st(7)"

#define X87_A "fld1"
#define X87_B "fldpi\n fldl2t"

/* One instruction form, as bytes and as the asm text that emits them. */
#define FORMS(X) \
	X(xsave, "0fae27", "xsave (%%rdi)") \
	X(xsave64, "480fae27", "xsave64 (%%rdi)") \
	X(xsaveopt, "0fae37", "xsaveopt (%%rdi)") \
	X(xsavec, "0fc727", "xsavec (%%rdi)") \
	X(xsavec64, "480fc727", "xsavec64 (%%rdi)")

#define SAVE_FN(name, code, text) \
	static void run_##name(int b, uint32_t mask, uint32_t mx) \
	{ \
		uint8_t(*y)[32] = b ? ymm_b : ymm_a; \
		if (b) \
			__asm__ volatile(LOAD_STATE(y, X87_B) text "\n" : : [y] "r"(y), [mx] "m"(mx), "D"(area), "a"(mask), "d"(0) : CLOBBERS); \
		else \
			__asm__ volatile(LOAD_STATE(y, X87_A) text "\n" : : [y] "r"(y), [mx] "m"(mx), "D"(area), "a"(mask), "d"(0) : CLOBBERS); \
	}
FORMS(SAVE_FN)

typedef void (*form_fn)(int, uint32_t, uint32_t);

static void state_in(int b, uint32_t mx);

static void hex(const uint8_t *p, size_t n)
{
	for (size_t i = 0; i < n; i++)
		printf("%02x", p[i]);
}

static void csv128(const uint8_t *base, size_t stride)
{
	for (int r = 0; r < 16; r++) {
		if (r)
			putchar(',');
		/* little-endian 128-bit number, printed most significant first */
		for (int i = 15; i >= 0; i--)
			printf("%02x", base[r * stride + i]);
	}
}

static void save(const char *code, form_fn f, int b, uint32_t mask, uint32_t mx)
{
	memset(area, 0xAA, AREA);
	/* a valid header: XSTATE_BV, XCOMP_BV and the rest 0, as a fresh area */
	memset(area + 512, 0, 64);
	printf("save %s %x ", code, mask);
	state_in(b, mx);
	f(b, mask, mx);
	printf(" -> ");
	hex(area, AREA);
	putchar('\n');
}

static void dump_state(void)
{
	__asm__ volatile("fxsave64 %0\n"
			 "vextracti128 $1, %%ymm0, 0*16(%1)\n vextracti128 $1, %%ymm1, 1*16(%1)\n"
			 "vextracti128 $1, %%ymm2, 2*16(%1)\n vextracti128 $1, %%ymm3, 3*16(%1)\n"
			 "vextracti128 $1, %%ymm4, 4*16(%1)\n vextracti128 $1, %%ymm5, 5*16(%1)\n"
			 "vextracti128 $1, %%ymm6, 6*16(%1)\n vextracti128 $1, %%ymm7, 7*16(%1)\n"
			 "vextracti128 $1, %%ymm8, 8*16(%1)\n vextracti128 $1, %%ymm9, 9*16(%1)\n"
			 "vextracti128 $1, %%ymm10, 10*16(%1)\n vextracti128 $1, %%ymm11, 11*16(%1)\n"
			 "vextracti128 $1, %%ymm12, 12*16(%1)\n vextracti128 $1, %%ymm13, 13*16(%1)\n"
			 "vextracti128 $1, %%ymm14, 14*16(%1)\n vextracti128 $1, %%ymm15, 15*16(%1)\n"
			 : "=m"(fx)
			 : "r"(ymmh_out)
			 : "memory");
}

static void print_state(void)
{
	uint32_t mxo;
	uint16_t fcw, fsw;
	memcpy(&mxo, fx + 24, 4);
	memcpy(&fcw, fx + 0, 2);
	memcpy(&fsw, fx + 2, 2);
	printf("%x %x %x %x ", mxo, fcw, fsw, fx[4]);
	for (int i = 0; i < 8; i++) {
		if (i)
			putchar(',');
		for (int k = 9; k >= 0; k--)
			printf("%02x", fx[32 + 16 * i + k]);
	}
	putchar(' ');
	csv128(fx + 160, 16);
	putchar(' ');
	csv128(&ymmh_out[0][0], 16);
}

/* Loads state A or B with MXCSR `mx` and prints it. */
static void state_in(int b, uint32_t mx)
{
	if (b)
		__asm__ volatile(LOAD_STATE(ymm_b, X87_B) : : [y] "r"(ymm_b), [mx] "m"(mx) : CLOBBERS);
	else
		__asm__ volatile(LOAD_STATE(ymm_a, X87_A) : : [y] "r"(ymm_a), [mx] "m"(mx) : CLOBBERS);
	dump_state();
	print_state();
}

/* Restores `image` with `mask` over state A, then prints the state. */
#define RSTR_FN(name, code, text) \
	static void rstr_##name(uint32_t mask, uint32_t mx) \
	{ \
		memcpy(area, image, AREA); \
		__asm__ volatile(LOAD_STATE(ymm_a, X87_A) text "\n" : : [y] "r"(ymm_a), [mx] "m"(mx), "D"(area), "a"(mask), "d"(0) : CLOBBERS); \
		dump_state(); \
	}
RSTR_FN(xrstor, "0fae2f", "xrstor (%%rdi)")
RSTR_FN(xrstor64, "480fae2f", "xrstor64 (%%rdi)")

static void rstr(const char *code, void (*f)(uint32_t, uint32_t), uint32_t mask, uint32_t mx)
{
	printf("rstr %s %x ", code, mask);
	state_in(0, mx);
	putchar(' ');
	hex(image, AREA);
	f(mask, mx);
	printf(" -> ");
	print_state();
	putchar('\n');
}

int main(void)
{
	fill(ymm_a, 0x0123456789abcdefull);
	fill(ymm_b, 0xfedcba9876543210ull);
	static const uint32_t masks[] = {1, 2, 3, 4, 5, 6, 7};
	for (int b = 0; b < 2; b++)
		for (unsigned m = 0; m < sizeof masks / sizeof masks[0]; m++)
			for (int mx = 0; mx < 2; mx++) {
				uint32_t mxv = mx ? 0x9fc0 : 0x1f80;
				save("0fae27", run_xsave, b, masks[m], mxv);
				save("480fae27", run_xsave64, b, masks[m], mxv);
				save("0fae37", run_xsaveopt, b, masks[m], mxv);
				save("0fc727", run_xsavec, b, masks[m], mxv);
				save("480fc727", run_xsavec64, b, masks[m], mxv);
			}
	/* Images of state B, standard form; then one with the AVX component in
	 * its initial configuration (XSTATE_BV[2] = 0). */
	for (int wide = 0; wide < 2; wide++)
		for (int init_avx = 0; init_avx < 2; init_avx++) {
			memset(area, 0xAA, AREA);
			memset(area + 512, 0, 64);
			if (wide)
				run_xsave64(1, 7, 0x9fc0);
			else
				run_xsave(1, 7, 0x9fc0);
			memcpy(image, area, AREA);
			if (init_avx)
				image[512] &= (uint8_t)~4;
			for (unsigned m = 0; m < sizeof masks / sizeof masks[0]; m++) {
				if (wide)
					rstr("480fae2f", rstr_xrstor64, masks[m], 0x1f80);
				else
					rstr("0fae2f", rstr_xrstor, masks[m], 0x1f80);
			}
		}
	return 0;
}
