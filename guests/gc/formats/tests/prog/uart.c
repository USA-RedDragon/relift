/* The spike program: prints through the debug UART of the IPL chip (EXI
 * channel 0, device 1), the path libogc's SYS_Report takes, then stops.
 * Freestanding: no libogc, no C library. Built by build.sh with
 * devkitPPC. */

typedef unsigned int u32;
typedef unsigned char u8;

#define EXI0 ((volatile u32 *)0xCC006800)
#define CSR 0
#define CR 3
#define DATA 4

/* Selects device 1 on channel 0 at 8 MHz (clock 3, CS bit 8). */
static void select(void) { EXI0[CSR] = (1u << 8) | (3u << 4); }
static void deselect(void) { EXI0[CSR] = 0; }

/* An immediate write of len (1-4) bytes, left-justified in v. */
static void imm_write(u32 v, u32 len)
{
	EXI0[DATA] = v;
	EXI0[CR] = ((len - 1) << 4) | (1u << 2) | 1u;
	while (EXI0[CR] & 1)
		;
}

static void uart_write(const char *s, u32 n)
{
	select();
	imm_write(0xA0010000u, 4);
	while (n) {
		u32 k = n < 4 ? n : 4, v = 0, i;
		for (i = 0; i < 4; i++) {
			u8 c = i < k ? (u8)s[i] : 0;
			if (c == '\n')
				c = '\r';
			v = (v << 8) | c;
		}
		imm_write(v, k);
		s += k;
		n -= k;
	}
	deselect();
}

static u32 len(const char *s)
{
	u32 n = 0;
	while (s[n])
		n++;
	return n;
}

static char *utoa(u32 v, char *end)
{
	*--end = 0;
	do
		*--end = (char)('0' + v % 10);
	while (v /= 10);
	return end;
}

static void puts_(const char *s) { uart_write(s, len(s)); }

static u32 fib(u32 n) { return n < 2 ? n : fib(n - 1) + fib(n - 2); }

void main_(void)
{
	char buf[16];
	u32 i, sum = 0;
	puts_("relift gc spike: hello from a DOL\n");
	for (i = 1; i <= 100; i++)
		sum += i * i;
	puts_("sum of squares 1..100 = ");
	puts_(utoa(sum, buf + sizeof buf));
	puts_("\nfib(20) = ");
	puts_(utoa(fib(20), buf + sizeof buf));
	puts_("\nthe end\n");
	for (;;)
		;
}
