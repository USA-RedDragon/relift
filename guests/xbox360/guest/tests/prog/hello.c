typedef unsigned int u32;
typedef int s32;
typedef unsigned char u8;

#ifdef XEX
void DbgPrint(const char *fmt, ...);
#else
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

static void DbgPrint(const char *fmt, const char *s)
{
    (void)fmt;
    long n = 0;
    while (s[n])
        n++;
    sys3(4, 1, (long)s, n);
}
#endif

static char line[128];
static int at;

static void put(char c) { line[at++] = c; }

static void text(const char *s)
{
    while (*s)
        put(*s++);
}

static void hex(u32 v)
{
    for (int i = 7; i >= 0; i--)
        put("0123456789abcdef"[(v >> (i * 4)) & 15]);
}

static void flush(void)
{
    put('\n');
    put(0);
    DbgPrint("%s", line);
    at = 0;
}

static void say(const char *name, u32 v)
{
    text(name);
    put(' ');
    hex(v);
    flush();
}

__attribute__((noinline)) static u32 pick(u32 k, u32 x)
{
    switch (k) {
    case 0: return x + 1;
    case 1: return x ^ 0x5a5a5a5au;
    case 2: return x << 3;
    case 3: return x >> 2;
    case 4: return x * 7u;
    case 5: return ~x;
    case 6: return x - 0x1234u;
    case 7: return (x << 16) | (x >> 16);
    case 8: return x & 0xff00ff00u;
    case 9: return x | 0x0f0f0f0fu;
    default: return x;
    }
}

__attribute__((noinline)) static u32 twice(u32 x) { return x * 2u + 1u; }
__attribute__((noinline)) static u32 thrice(u32 x) { return x * 3u - 5u; }
__attribute__((noinline)) static u32 square(u32 x) { return x * x; }

static u32 (*const ops[])(u32) = {twice, thrice, square};

__attribute__((noinline)) u32 mix_leaf(u32 x) { return (x * 2654435761u) >> 7; }

u32 saved_mix(u32 n, double *d, u32 *v);

__attribute__((noinline)) static u32 fib(u32 n) { return n < 2 ? n : fib(n - 1) + fib(n - 2); }

static volatile u32 seed = 0x13579bdfu;
static u32 table[64];

int prog_main(void)
{
    text("x360 hello");
    flush();
    u32 s = seed, acc = 0;
    for (u32 i = 0; i < 64; i++) {
        s ^= s << 13;
        s ^= s >> 17;
        s ^= s << 5;
        table[i] = s;
    }
    for (u32 i = 0; i < 64; i++)
        acc = pick(table[i] % 11u, acc + table[i]);
    say("switch", acc);
    u32 f = 0;
    for (u32 i = 0; i < 30; i++)
        f = ops[i % 3](f + i);
    say("pointers", f);
    say("fib", fib(20));
    s32 neg = -(s32)(seed & 0xffff);
    say("divide", (u32)(neg / 7) ^ (u32)(neg % 7));
    static double d[3] = {1.5, 2.25, 0};
    static u32 v[12] __attribute__((aligned(16))) = {1, 2, 3, 4, 0x10, 0x20, 0x30, 0x40};
    u32 m = saved_mix(0x1234u, d, v);
    say("saved", m);
    const volatile u8 *b = (const volatile u8 *)&d[2];
    say("fp", (u32)b[0] << 24 | (u32)b[1] << 16 | (u32)b[2] << 8 | b[3]);
    say("vmx", v[8] ^ v[9] ^ v[10] ^ v[11]);
    return 0;
}
