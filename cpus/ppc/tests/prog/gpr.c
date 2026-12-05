/*
 * The general-register instructions the compiler rarely emits, through
 * inline assembly: extended add and subtract, byte-reversed loads and
 * stores, load and store multiple and string, load and reserve with store
 * conditional, mcrxr (32-bit only), mtocrf and mfocrf, sync, eieio, isync and dcbz. It
 * prints one line of checksums and exits with the low byte of the last.
 * It reads only the selected field of mfocrf, which mfcr (the 750's
 * reading of the encoding) gives the same.
 */

typedef unsigned long ulong;
typedef unsigned int u32;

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

static void hex(ulong v, int digits)
{
    for (int i = digits - 1; i >= 0; i--)
        out[outn++] = "0123456789abcdef"[(v >> (i * 4)) & 15];
    out[outn++] = ' ';
}

static u32 buf[40] __attribute__((aligned(128)));

__attribute__((noinline)) static ulong extended(ulong a, ulong b)
{
    ulong r = 0, t, x;
    for (int i = 0; i < 4; i++) {
        __asm__ volatile("addc %0,%2,%3\n\taddze %1,%2" : "=&r"(t), "=&r"(x) : "r"(a), "r"(b) : "xer");
        r = r * 31 + t + x;
        __asm__ volatile("subfc %0,%2,%3\n\taddme %1,%2" : "=&r"(t), "=&r"(x) : "r"(a), "r"(b) : "xer");
        r = r * 31 + t + x;
        __asm__ volatile("addc %0,%2,%3\n\tsubfze %1,%2" : "=&r"(t), "=&r"(x) : "r"(a), "r"(b) : "xer");
        r = r * 31 + t + x;
        __asm__ volatile("subfc %0,%2,%3\n\tsubfme %1,%2" : "=&r"(t), "=&r"(x) : "r"(a), "r"(b) : "xer");
        r = r * 31 + t + x;
        a = a * 0x9e3779b9u + 1;
        b ^= a >> 3;
    }
    return r;
}

__attribute__((noinline)) static u32 reversed(u32 v)
{
    u32 w, h;
    buf[0] = v;
    __asm__ volatile("lwbrx %0,0,%1" : "=r"(w) : "r"(&buf[0]) : "memory");
    __asm__ volatile("lhbrx %0,0,%1" : "=r"(h) : "r"(&buf[0]) : "memory");
    __asm__ volatile("stwbrx %0,0,%1" : : "r"(w ^ h), "r"(&buf[1]) : "memory");
    __asm__ volatile("sthbrx %0,0,%1" : : "r"(h), "r"(&buf[2]) : "memory");
    return buf[1] * 3 + buf[2] + w;
}

__attribute__((noinline)) static u32 multiple(u32 seed)
{
    for (int i = 0; i < 8; i++)
        buf[8 + i] = seed * (u32)(i + 1);
    __asm__ volatile("lmw 24,0(%0)\n\t"
                     "addi 24,24,1\n\taddi 31,31,2\n\t"
                     "stmw 24,0(%1)"
                     :
                     : "b"(&buf[8]), "b"(&buf[16])
                     : "r24", "r25", "r26", "r27", "r28", "r29", "r30", "r31", "memory");
    __asm__ volatile("lswi 9,%0,11\n\tstswi 9,%1,11"
                     :
                     : "b"(&buf[16]), "b"(&buf[24])
                     : "r9", "r10", "r11", "memory");
    u32 s = 0;
    for (int i = 16; i < 28; i++)
        s = s * 33 + buf[i];
    return s;
}

__attribute__((noinline)) static u32 reserve(u32 n)
{
    u32 v, ok, s = 0;
    buf[30] = 5;
    for (u32 i = 0; i < n; i++) {
        __asm__ volatile("1: lwarx %0,0,%2\n\t"
                         "addi %0,%0,3\n\t"
                         "stwcx. %0,0,%2\n\t"
                         "bne- 1b\n\t"
                         "mfcr %1"
                         : "=&r"(v), "=&r"(ok)
                         : "r"(&buf[30])
                         : "cr0", "memory");
        s = s * 7 + v + (ok >> 28);
    }
    __asm__ volatile("sync\n\teieio\n\tisync" ::: "memory");
    return s;
}

/* mcrxr is the 750's: the Cell PPE, Xenon's core design, does not
 * implement it. */
#ifdef __powerpc64__
#define MCRXR ""
#else
#define MCRXR ".long 0x7d000400\n\t"
#endif

__attribute__((noinline)) static u32 crx(u32 a)
{
    u32 r, f, z;
    __asm__ volatile("mtocrf 0x08,%2\n\t"
                     "mfocrf %0,0x08\n\t"
                     "addic %1,%2,-1\n\t"
                     MCRXR
                     "mfcr %1"
                     : "=&r"(r), "=&r"(f)
                     : "r"(a)
                     : "cr2", "cr4", "xer");
    for (int i = 32; i < 40; i++)
        buf[i] = 0xffffffffu;
    __asm__ volatile("dcbz 0,%0" : : "r"(&buf[32]) : "memory");
    z = buf[32] | buf[39];
    return (r & 0x0000f000u) ^ f ^ z;
}

void _start_c(void)
{
    ulong e = extended(0x7fffffffu, 0x80000001u);
    u32 r = reversed(0x12345678u);
    u32 m = multiple(0x01020304u);
    u32 v = reserve(9);
    u32 c = crx(0x0000a5c3u);
    hex(e, sizeof(ulong) * 2);
    hex(r, 8);
    hex(m, 8);
    hex(v, 8);
    hex(c, 8);
    out[outn - 1] = '\n';
    sys3(4, 1, (long)out, outn);
    sys3(1, (long)(c & 0xff), 0, 0);
    for (;;) {
    }
}
