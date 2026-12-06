typedef unsigned int u32;
#define OUT ((volatile u32 *)0x1F801000)
/* The switch of a GCC-built game (printf's): the bound check's branch has
 * the table offset's `sll` in its delay slot, and the jump goes through a
 * word table read with a load delay. */
__attribute__((noinline, naked)) static u32 pick(u32 c)
{
    __asm__ volatile(
        ".set noreorder\n .set noat\n"
        " sltiu $2,$4,4\n"
        " beqz $2,2f\n"
        " sll $2,$4,2\n"
        " lui $1,%%hi(1f)\n"
        " addu $1,$1,$2\n"
        " lw $1,%%lo(1f)($1)\n"
        " nop\n"
        " jr $1\n"
        " nop\n"
        "3: jr $31\n li $2,10\n"
        "4: jr $31\n li $2,20\n"
        "5: jr $31\n li $2,30\n"
        "6: jr $31\n li $2,40\n"
        "2: jr $31\n li $2,1\n"
        ".section .rodata\n .align 2\n"
        "1: .word 3b,4b,5b,6b\n"
        ".text\n .set at\n .set reorder\n" ::: );
}
int main(void)
{
    volatile u32 in[6] = {0, 1, 2, 3, 4, 9};
    u32 sum = 0;
    for (u32 i = 0; i < 6; i++)
        sum = sum * 7 + pick(in[i]);
    OUT[0] = sum;
    OUT[1] = pick(in[5]);
    OUT[2] = 0xC0FFEE;
    for (;;)
        ;
}
void __start(void) { __asm__ volatile("lui $sp, 0x801f\n ori $sp, $sp, 0xff00\n jal main\n nop"); }
