/* The sixth test DOL: a decrementer interrupt that falls due in the middle
 * of a long straight-line run (no stores but through r1, no transfers), so
 * the interrupt must be taken at the exact instruction the 750 takes it at.
 * The run adds 1 to r3 once per instruction, so the r3 the handler finds in
 * the interrupted context must be the number of instructions before SRR0:
 * the value at the instruction it was taken at. The program checks that
 * itself (no oracle: Dolphin does not take this decrementer interrupt, its
 * decrementer being coarser than the run). The run is assembly; the
 * handler is written to 0x900 at run time (the boot trace lifts it). */

#include "exi_uart.h"

static void show(const char *name, u32 v)
{
	out_s(name);
	out_s(": ");
	out_hex(v);
	out_c('\n');
}

/* Filled by the handler: SRR0, the r3 of the interrupted run and a count,
 * in this order (the handler stores at +0, +4 and +8). */
static volatile struct {
	u32 srr0, r3, count;
} seen;

/* The run: 256 instructions of `addi r3,r3,1`, then return r3. */
extern u32 run256(u32 start);
__asm__(".global run256\n"
	"run256:\n"
	".rept 256\n"
	"\taddi 3,3,1\n"
	".endr\n"
	"\tblr\n");

void main_(void)
{
	out_s("relift gc midrun test\n");
	/* The decrementer handler at 0x900, written here with the variables'
	 * physical addresses: it records SRR0 and r3, counts itself, sets DEC
	 * far away so it does not fire again and returns with rfi. It uses r4
	 * and r5, saved in SPRG0 and SPRG1. */
	/* The handler runs with translation off: the physical address. */
	u32 a = (u32)&seen & 0x3FFFFFFFu;
	u32 hi = (a + 0x8000) >> 16, lo = a & 0xFFFF;
	u32 code[] = {
		0x7C9043A6,               /* mtsprg 0,r4 */
		0x7CB143A6,               /* mtsprg 1,r5 */
		0x7C9A02A6,               /* mfsrr0 r4 */
		0x3CA00000 | hi,          /* lis r5,hi */
		0x90850000 | lo,          /* stw r4,lo(r5) */
		0x90650000 | (lo + 4),    /* stw r3,lo+4(r5) */
		0x80850000 | (lo + 8),    /* lwz r4,lo+8(r5) */
		0x38840001,               /* addi r4,r4,1 */
		0x90850000 | (lo + 8),    /* stw r4,lo+8(r5) */
		0x3C804000,               /* lis r4,0x4000 */
		0x7C9603A6,               /* mtdec r4 */
		0x7C9042A6,               /* mfsprg r4,0 */
		0x7CB142A6,               /* mfsprg r5,1 */
		0x4C000064,               /* rfi */
	};
	volatile u32 *vec = (volatile u32 *)0x80000900u;
	u32 i;
	for (i = 0; i < sizeof code / 4; i++)
		vec[i] = code[i];
	for (i = 0; i < sizeof code / 4; i++)
		__asm__ volatile("dcbst 0,%0\n\tsync\n\ticbi 0,%0" ::"r"(&vec[i]));
	__asm__ volatile("sync\n\tisync");
	/* DEC so that it passes 0 during the run, then EE on, then the run. */
	{
		u32 msr, r;
		__asm__ volatile("mfmsr %0" : "=r"(msr));
		/* A decrementer interrupt may be pending from before (DEC passed
		 * 0 since the boot): set DEC far away and let EE take it now, then
		 * start counting from zero. */
		__asm__ volatile("mtdec %0" ::"r"(0x40000000u));
		__asm__ volatile("mtmsr %0\n\tisync\n\tnop\n\tnop\n\tnop\n\tnop" ::"r"(msr | 0x8000u));
		__asm__ volatile("mtmsr %0\n\tisync" ::"r"(msr));
		seen.count = 0;
		seen.srr0 = 0;
		seen.r3 = 0;
		__asm__ volatile("mtdec %0" ::"r"(10u));
		__asm__ volatile("mtmsr %0\n\tisync" ::"r"(msr | 0x8000u));
		r = run256(0);
		__asm__ volatile("mtmsr %0\n\tisync" ::"r"(msr));
		show("run result", r);
	}
	show("interrupts", seen.count);
	{
		/* SRR0 is the virtual address of the instruction the interrupt
		 * was taken before; the run is 256 instructions at run256. */
		u32 at = seen.srr0 - (u32)run256;
		u32 inside = seen.count == 1 && at > 0 && at < 256 * 4 && at % 4 == 0;
		show("taken inside the run", inside);
		/* Each instruction before it added 1 to r3: the r3 saved at the
		 * interrupt is the number of them, the value at that instruction. */
		show("saved r3 is r3 at srr0", inside && seen.r3 == at / 4);
	}
	out_s("the end\n");
	for (;;)
		;
}
