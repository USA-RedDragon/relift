/* Draw sync through the gather pipe, polling the PI sources with MSR[EE]
 * clear. Bound every wait so a missing interrupt gives a UART failure. */
#include "exi_uart.h"

#define PE_CTRL (*(volatile unsigned short *)0xCC00100A)
#define PE_TOKEN (*(volatile unsigned short *)0xCC00100E)
#define PI_INTSR (*(volatile u32 *)0xCC003000)
#define TOKEN 0x200u
#define FINISH 0x400u

static void bp(u32 word)
{
	*(volatile u8 *)0xCC008000 = 0x61;
	*(volatile u32 *)0xCC008000 = word;
}

static void report(u32 expected)
{
	u32 pending, n = 10000;
	do {
		pending = PI_INTSR & (TOKEN | FINISH);
	} while (pending != expected && --n);
	out_hex(pending);
	out_c(' ');
	out_hex(PE_TOKEN);
	out_c('\n');
}

void main_(void)
{
	PE_CTRL = 15;
	bp(0x45AB0003); /* Not SetDrawDone. */
	bp(0x47AB1234);
	report(0);
	PE_CTRL = 2;
	bp(0x48ABCDEF);
	bp(0x4700CDEF); /* GX_SetDrawSync follows the IRQ token with a plain one. */
	report(0);
	PE_CTRL = 3;
	report(TOKEN);
	PE_CTRL = 7;
	report(0);
	bp(0x48ABCDEF); /* Equal writes still interrupt. */
	report(TOKEN);
	bp(0x45AB0002);
	report(TOKEN | FINISH);
	PE_CTRL |= 4; /* libogc reads the enables back before acknowledging. */
	report(FINISH);
	bp(0x480055AA);
	PE_CTRL |= 8;
	report(TOKEN);
	PE_CTRL = 7;
	report(0);
	for (;;)
		;
}
