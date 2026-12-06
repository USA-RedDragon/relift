typedef unsigned int u32;
#define OUT ((volatile u32 *)0x1F801000)
/* What a libcard init does (PSXFunkin's, at 8001b198): GetB0Table, take
 * its entry 91 (+364), keep the kernel function addresses at +2180 and
 * +2196 and later jump through them. The kernel's card slots must answer. */
__attribute__((noinline, naked)) static u32 get_b0_table(void)
{
    __asm__ volatile(".set noreorder\n li $10,0xB0\n jr $10\n li $9,0x57\n.set reorder");
}
static u32 (*volatile slot_a)(void);
static u32 (*volatile slot_b)(void);
int main(void)
{
    u32 t = get_b0_table();
    u32 k = *(volatile u32 *)(t + 364);
    slot_a = (u32 (*)(void))(k + 2180);
    slot_b = (u32 (*)(void))(k + 2196);
    u32 ra = slot_a();
    u32 rb = slot_b();
    OUT[0] = (k != 0) | (ra == 0) << 1 | (rb == 0) << 2;
    OUT[1] = 0;
    OUT[2] = 0xC0FFEE;
    for (;;)
        ;
}
void __start(void) { __asm__ volatile("lui $sp, 0x801f\n ori $sp, $sp, 0xff00\n jal main\n nop"); }
