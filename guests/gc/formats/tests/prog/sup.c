/* The third test DOL: the 750's supervisor instructions as a GameCube
 * program runs them, each result printed in hex through the debug UART so
 * relift and Dolphin's interpreter can be compared line by line. Only
 * deterministic values are printed (no time base or decrementer readings).
 * Freestanding; built by build.sh. */

#include "exi_uart.h"

#define MTSPR(n, v) __asm__ volatile("mtspr " #n ",%0\n\tisync" ::"r"(v))
#define MFSPR(n)                                                     \
	({                                                           \
		u32 v_;                                              \
		__asm__ volatile("mfspr %0," #n : "=r"(v_));         \
		v_;                                                  \
	})

static void say(const char *name, u32 v)
{
	out_s(name);
	out_s(": ");
	out_hex(v);
	out_c('\n');
}

static u32 mfmsr(void)
{
	u32 v;
	__asm__ volatile("mfmsr %0" : "=r"(v));
	return v;
}

static void mtmsr(u32 v) { __asm__ volatile("mtmsr %0\n\tisync" ::"r"(v)); }

/* rfi to the label after it with SRR1 = srr1: the MSR it leaves. */
static u32 rfi_with(u32 srr1)
{
	u32 out;
	__asm__ volatile("lis 9,1f@ha\n\t"
			 "addi 9,9,1f@l\n\t"
			 "mtsrr0 9\n\t"
			 "mtsrr1 %1\n\t"
			 "rfi\n"
			 "1:\tmfmsr %0"
			 : "=r"(out)
			 : "r"(srr1)
			 : "r9", "memory");
	return out;
}

static u32 lc[16] __attribute__((aligned(32)));

void main_(void)
{
	u32 msr, i;
	out_s("relift gc sup test\n");
	msr = mfmsr();
	say("msr at entry", msr);

	/* rfi takes the MSR bits inside 0x87C0FFFF from SRR1, keeps the rest
	 * and clears POW (0x40000). ILE (0x10000) is outside the mask; FE1
	 * (0x100), BE (0x200) and bit 0x00400000 are inside; 0x40 (IP) inside. */
	say("rfi srr1=msr", rfi_with(msr));
	say("rfi srr1=msr|pow", rfi_with(msr | 0x00040000u));
	say("rfi srr1=msr|ile", rfi_with(msr | 0x00010000u));
	say("rfi srr1=msr|fe1", rfi_with(msr | 0x00000100u));
	say("rfi srr1=msr|0x00400000", rfi_with(msr | 0x00400000u));
	say("rfi srr1=msr without fp", rfi_with(msr & ~0x2000u));
	mtmsr(msr);
	say("msr restored", mfmsr());

	/* Plain supervisor SPRs: write a pattern, read it back. */
	MTSPR(272, 0x11111111u);
	MTSPR(273, 0x22222222u);
	MTSPR(274, 0x33333333u);
	MTSPR(275, 0x44444444u);
	say("sprg0", MFSPR(272));
	say("sprg1", MFSPR(273));
	say("sprg2", MFSPR(274));
	say("sprg3", MFSPR(275));
	MTSPR(19, 0x80001234u);
	say("dar", MFSPR(19));
	MTSPR(18, 0x02000000u);
	say("dsisr", MFSPR(18));
	MTSPR(1013, 0x80004563u);
	say("dabr", MFSPR(1013));

	/* The quirks. */
	say("pvr", MFSPR(287));
	MTSPR(1010, 0x80001003u);
	say("iabr", MFSPR(1010));
	MTSPR(1009, 0xFFFFFFFFu);
	say("hid1 after all ones", MFSPR(1009));
	say("hid2 before", MFSPR(920));
	MTSPR(920, MFSPR(920) | 0x10000000u);
	say("hid2 lce", MFSPR(920));
	MTSPR(953, 0x1234u);
	say("upmc1", MFSPR(937));
	MTSPR(937, 0x5555u);
	say("pmc1 after upmc1 write", MFSPR(953));
	say("hid0", MFSPR(1008));

	/* Segment registers. */
	for (i = 0; i < 16; i++)
		__asm__ volatile("mtsrin %0,%1" ::"r"(0x20000000u | i), "r"(i << 28));
	{
		u32 v;
		__asm__ volatile("mfsr %0,5" : "=r"(v));
		say("sr5", v);
		__asm__ volatile("mfsr %0,15" : "=r"(v));
		say("sr15", v);
	}

	/* The locked cache as libogc's __LCEnable sets it up: HID2 |= LCE and
	 * the DMA error enables, DBAT3 mapping 0xE0000000. Then dcbz_l in it
	 * (HID0[DCE] is set by the boot) and a DMA of the line to MEM1. */
	for (i = 0; i < 16; i++)
		lc[i] = 0xA5A5A5A5u;
	MTSPR(920, MFSPR(920) | 0x100F0000u);
	say("hid2 lc on", MFSPR(920));
	MTSPR(543, 0xE0000002u); /* DBAT3L */
	MTSPR(542, 0xE00001FEu); /* DBAT3U */
	__asm__ volatile("dcbz_l 0,%0" ::"r"(0xE0000000u) : "memory");
	*(volatile u32 *)0xE0000004u = 0xCAFEF00Du;
	say("lc word 1", *(volatile u32 *)0xE0000004u);
	say("lc word 0", *(volatile u32 *)0xE0000000u);
	MTSPR(922, (u32)lc & 0x0FFFFFE0u);
	MTSPR(923, 0xE0000000u | 1u << 2 | 2u);
	while (MFSPR(923) & 2u)
		;
	say("dma to mem1 word 0", lc[0]);
	say("dma to mem1 word 1", lc[1]);
	say("mem1 word 8 untouched", lc[8]);
	out_s("the end\n");
	for (;;)
		;
}