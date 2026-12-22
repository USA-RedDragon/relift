typedef unsigned int u32;
#define OUT ((volatile u32 *)0x1F801000)

#define A0(name, num)                                                      \
    __attribute__((noinline, naked)) static u32 name(u32 a)                \
    {                                                                      \
        __asm__ volatile(".set noreorder\n li $10,0xA0\n jr $10\n li $9," #num "\n.set reorder"); \
    }
A0(bios_puts, 0x3E)
A0(bios_putchar, 0x3C)
A0(bios_malloc, 0x33)
A0(bios_free, 0x34)
A0(bios_setjmp, 0x13)

#define A0_PAIR(name, num)                                                     \
    __attribute__((noinline, naked)) static u32 name(u32 a, u32 b)              \
    {                                                                         \
        __asm__ volatile(".set noreorder\n li $10,0xA0\n jr $10\n li $9," #num "\n.set reorder"); \
    }
A0_PAIR(bios_init_heap, 0x39)
A0_PAIR(bios_longjmp, 0x14)

static volatile u32 passes;
static u32 jump_buffer[12];

#define BIOS_CALL(name, vec) \
    __attribute__((noinline, naked)) static u32 name(u32 fn, u32 a, u32 b, u32 c) \
    { \
        __asm__ volatile(".set noreorder\n move $9,$4\n move $4,$5\n move $5,$6\n move $6,$7\n li $10," #vec "\n jr $10\n nop\n.set reorder"); \
    }
BIOS_CALL(call_a0, 0xA0)
BIOS_CALL(call_b0, 0xB0)

static volatile unsigned char buf[8];

static u32 helpers(void)
{
    u32 d = (u32)buf;
    u32 value = (u32)"abc";
    u32 ok = call_a0(0x2A, d, value, 4) == d && buf[0] == 'a' && buf[3] == 0;
    ok &= call_a0(0x27, (u32)"def", d, 4) == (u32)"def" && buf[2] == 'f';
    ok &= call_a0(0x2B, d, 'x', 4) == d && buf[2] == 'x' && buf[3] == 'x';
    ok &= call_a0(0x28, d + 1, 3, 0) == d + 1 && buf[0] == 'x' && buf[1] == 0 && buf[3] == 0;
    buf[6] = 0x5A;
    ok &= call_a0(0x2C, d + 4, d, 2) == d + 4 && buf[4] == 'x' && buf[5] == 0 && buf[6] == 0;
    ok &= call_a0(0x2D, (u32)"az", (u32)"bw", 2) == 3;
    ok &= call_a0(0x19, d, value, 0) == d && buf[2] == 'c' && buf[3] == 0;
    ok &= call_a0(0x15, d, (u32)"d", 0) == d && buf[3] == 'd' && buf[4] == 0;
    ok &= call_a0(0x1B, d, 0, 0) == 4 && call_a0(0x17, d, (u32)"abcd", 0) == 0;
    ok &= call_a0(0x25, 'q', 0, 0) == 'Q' && call_a0(0x26, 'P', 0, 0) == 'p';
    ok &= call_a0(0x30, 1, 0, 0) == 0 && call_a0(0x2F, 0, 0, 0) == 16838;
    ok &= call_b0(0x3C, 0, 0, 0) == 0;
    call_b0(0x3D, '{', 0, 0);
    call_b0(0x3F, d, 0, 0);
    call_a0(0x3F, (u32)":%u}", 7, 0);
    return ok;
}

/* $v0 starts at a nonzero value. Store the result and verify that the BIOS
 * call preserved $s0, restoring the caller's original $s0 on return. */
__attribute__((noinline, naked)) static void gpu_cw(u32 word, volatile u32 *out)
{
    __asm__ volatile(".set noreorder\n"
                     "addiu $sp,$sp,-8\n sw $31,4($sp)\n sw $16,0($sp)\n"
                     "li $16,0x1234\n li $2,7\n li $10,0xA0\n jalr $10\n li $9,0x49\n"
                     "sw $2,0($5)\n sw $16,4($5)\n"
                     "lw $31,4($sp)\n lw $16,0($sp)\n jr $31\n addiu $sp,$sp,8\n"
                     ".set reorder");
}

int main(void)
{
    bios_putchar('[');
    bios_puts(0);
    bios_putchar(']');
    gpu_cw(0, OUT); /* GP0 NOP */
    u32 gpu_ok = OUT[0] == 0;
    bios_init_heap(0x80100000u, 0x1000u);
    u32 p = bios_malloc(10);
    u32 q = bios_malloc(10);
    u32 used = *(volatile u32 *)(p - 4);
    bios_free(p);
    u32 freed = *(volatile u32 *)(p - 4);
    u32 reused = bios_malloc(8);
    OUT[0] = gpu_ok | ((p == 0x80100004u) << 1) | ((q == p + 16) << 2)
             | ((used == 12 && freed == 13) << 3) | ((reused == p) << 4);
    u32 resumed = bios_setjmp((u32)jump_buffer);
    if (++passes == 1)
        bios_longjmp((u32)jump_buffer, 0);
    OUT[0] |= ((passes == 2) << 5) | ((resumed == 0) << 6) | (helpers() << 7);
    OUT[2] = 0xC0FFEE;
    for (;;)
        ;
}

void __start(void) { __asm__ volatile("lui $sp,0x801f\n ori $sp,$sp,0xff00\n jal main\n nop"); }
