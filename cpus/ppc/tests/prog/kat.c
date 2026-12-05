/*
 * A freestanding big-endian PowerPC Linux program for the lifter's
 * end-to-end check: integer arithmetic, compares, shifts, rotates,
 * multiply and divide, loads and stores of every size, calls, a
 * computed call, loops and a switch. It prints one line of hex checksums
 * through the write system call and exits with the low byte of the last.
 */

typedef unsigned long ulong;
typedef unsigned int u32;
typedef int s32;
typedef unsigned short u16;
typedef unsigned char u8;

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

static char out[256];
static int outn;

static void put(char c)
{
    out[outn++] = c;
}

static void hex(ulong v, int digits)
{
    for (int i = digits - 1; i >= 0; i--)
        put("0123456789abcdef"[(v >> (i * 4)) & 15]);
}

static volatile u32 seed = 0x12345678;
static u8 bytes[64];
static u16 halves[32];
static u32 words[16];

__attribute__((noinline)) static u32 xorshift(u32 x)
{
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    return x;
}

__attribute__((noinline)) static u32 arith(u32 a, u32 b)
{
    s32 sa = (s32)a, sb = (s32)b | 1;
    u32 r = a + b;
    r ^= a - b;
    r += a * b;
    r ^= (u32)((unsigned long long)a * b >> 32);
    r += (u32)(((long long)sa * sb) >> 32);
    r ^= a / (b | 1);
    r += (u32)(sa / sb);
    r ^= a % (b | 1);
    r += (u32)(sa >> (b & 31));
    r ^= a >> (b & 31);
    r += a << (b & 31);
    r ^= (a << 7) | (a >> 25);
    r += __builtin_clz(a | 1);
    r ^= (u32)(s32)(signed char)a;
    r += (u32)(s32)(short)b;
    r ^= (sa < sb) ? 0x1111 : 0x2222;
    r += (a < b) ? 0x3333 : 0x4444;
    r ^= ~(a & b) | (a ^ ~b);
    return r;
}

__attribute__((noinline)) static ulong wide(ulong a, ulong b)
{
    ulong r = a + b;
    r ^= a * b;
    r += a / (b | 1);
    r ^= a >> (b & (sizeof(ulong) * 8 - 1));
    r += a << (b & 7);
    r ^= (long)a >> 3;
    return r;
}

__attribute__((noinline)) static u32 memops(u32 x)
{
    for (int i = 0; i < 64; i++)
        bytes[i] = (u8)(x >> (i & 3) * 8) + (u8)i;
    for (int i = 0; i < 32; i++)
        halves[i] = (u16)(bytes[i * 2] << 8 | bytes[i * 2 + 1]) ^ (u16)x;
    for (int i = 0; i < 16; i++)
        words[i] = (u32)halves[i * 2] << 16 | halves[i * 2 + 1];
    u32 s = 0;
    for (int i = 0; i < 16; i++)
        s = s * 31 + words[i] + (u32)(signed char)bytes[i * 4 + 3] + (u32)(short)halves[i];
    return s;
}

__attribute__((noinline)) static u32 pick(u32 k, u32 v)
{
    switch (k & 7) {
    case 0: return v + 1;
    case 1: return v ^ 0xdeadbeef;
    case 2: return v * 3;
    case 3: return v >> 1;
    case 4: return ~v;
    case 5: return v << 3;
    case 6: return v - 7;
    default: return v;
    }
}

typedef u32 (*fn)(u32);

__attribute__((noinline)) static u32 call_through(fn f, u32 v)
{
    return f(v) + 1;
}

static int recurse(int n)
{
    return n <= 1 ? 1 : n + recurse(n - 1);
}

void _start_c(void)
{
    u32 x = seed;
    u32 a = 0;
    ulong w = 0;
    for (int i = 0; i < 40; i++) {
        x = xorshift(x);
        u32 y = xorshift(x ^ (u32)i);
        a = a * 33 ^ arith(x, y);
        w = w * 7 + wide((ulong)x << (sizeof(ulong) == 8 ? 16 : 0) | y, y);
        a += pick(x, y);
    }
    u32 m = memops(a);
    u32 c = call_through(xorshift, m);
    u32 r = (u32)recurse(50);
    hex(a, 8);
    put(' ');
    hex(w, sizeof(ulong) * 2);
    put(' ');
    hex(m, 8);
    put(' ');
    hex(c, 8);
    put(' ');
    hex(r, 8);
    put('\n');
    sys3(4, 1, (long)out, outn);
    sys3(1, (long)(c & 0xff), 0, 0);
    for (;;) {
    }
}
