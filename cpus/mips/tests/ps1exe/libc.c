typedef unsigned int u32;
#define OUT ((volatile u32 *)0x1F801000)

#define A0(name, num)                                                      \
    __attribute__((noinline, naked)) static u32 name(u32 a)                \
    {                                                                      \
        __asm__ volatile(".set noreorder\n li $10,0xA0\n jr $10\n li $9," #num "\n.set reorder"); \
    }
A0(bios_puts, 0x3E)
A0(bios_putchar, 0x3C)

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
    OUT[2] = 0xC0FFEE;
    for (;;)
        ;
}

void __start(void) { __asm__ volatile("lui $sp,0x801f\n ori $sp,$sp,0xff00\n jal main\n nop"); }
