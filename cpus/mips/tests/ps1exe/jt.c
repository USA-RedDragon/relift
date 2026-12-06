typedef unsigned int u32;
#define OUT ((volatile u32 *)0x1F801000)
/* A dense switch: clang lowers it to a bounds check and a jump table,
 * `sltiu; beqz; sll; lui; addu; lw; nop; jr`, the shape of printf's. */
static volatile u32 sink;
__attribute__((noinline)) static u32 f0(void) { sink = 11; return sink; }
__attribute__((noinline)) static u32 f1(void) { sink = 22; return sink; }
__attribute__((noinline)) static u32 f2(void) { sink = 33; return sink; }
__attribute__((noinline)) static u32 f3(void) { sink = 44; return sink; }
__attribute__((noinline)) static u32 f4(void) { sink = 55; return sink; }
__attribute__((noinline)) static u32 f5(void) { sink = 66; return sink; }
__attribute__((noinline)) static u32 f6(void) { sink = 77; return sink; }
__attribute__((noinline)) static u32 f7(void) { sink = 88; return sink; }
__attribute__((noinline)) static u32 f9(void) { sink = 99; return sink; }
__attribute__((noinline)) static u32 pick(u32 c)
{
    switch (c) {
    case 0: return f0();
    case 1: return f1();
    case 2: return f2();
    case 3: return f3();
    case 4: return f4();
    case 5: return f5();
    case 6: return f6();
    case 7: return f7();
    case 9: return f9();
    default: return 1;
    }
}
int main(void)
{
    volatile u32 in[10] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9};
    u32 sum = 0;
    for (u32 i = 0; i < 10; i++)
        sum = sum * 3 + pick(in[i]);
    OUT[0] = sum;
    OUT[1] = pick(in[9] + 5);
    OUT[2] = 0xC0FFEE;
    for (;;)
        ;
}
void __start(void) { __asm__ volatile("lui $sp, 0x801f\n ori $sp, $sp, 0xff00\n jal main\n nop"); }
