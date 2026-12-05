/* Output through the IPL chip's debug UART (EXI channel 0, device 1), the
 * path libogc's SYS_Report takes, for freestanding test programs. */

typedef unsigned int u32;
typedef unsigned char u8;

#define EXI0 ((volatile u32 *)0xCC006800)

static void exi_imm_write(u32 v, u32 len)
{
	EXI0[4] = v;
	EXI0[3] = ((len - 1) << 4) | (1u << 2) | 1u;
	while (EXI0[3] & 1)
		;
}

static void uart_write(const char *s, u32 n)
{
	EXI0[0] = (1u << 8) | (3u << 4);
	exi_imm_write(0xA0010000u, 4);
	while (n) {
		u32 k = n < 4 ? n : 4, v = 0, i;
		for (i = 0; i < 4; i++) {
			u8 c = i < k ? (u8)s[i] : 0;
			if (c == '\n')
				c = '\r';
			v = (v << 8) | c;
		}
		exi_imm_write(v, k);
		s += k;
		n -= k;
	}
	EXI0[0] = 0;
}

/* Line buffer: text is collected and sent one line at a time. */
static char line[128];
static u32 line_len;

static void out_c(char c)
{
	if (line_len < sizeof line)
		line[line_len++] = c;
	if (c == '\n') {
		uart_write(line, line_len);
		line_len = 0;
	}
}

static void out_s(const char *s)
{
	while (*s)
		out_c(*s++);
}

static void out_hex(u32 v)
{
	int i;
	for (i = 28; i >= 0; i -= 4)
		out_c("0123456789abcdef"[(v >> i) & 15]);
}
