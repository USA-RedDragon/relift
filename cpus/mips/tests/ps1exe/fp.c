typedef unsigned int u32;
#define OUT ((volatile u32 *)0x1F801000)
/* Callbacks in a table in data, called through a computed jalr: the
 * addresses appear nowhere in the code. */
static volatile u32 sink;
__attribute__((noinline)) static void touch(void) { sink = sink + 0; }
__attribute__((noinline)) static u32 a(u32 x) { sink = x; touch(); return x + sink + 1; }
__attribute__((noinline)) static u32 b(u32 x) { sink = x * 3; touch(); return sink + 2; }
__attribute__((noinline)) static u32 c(u32 x) { sink = x ^ 0x55; touch(); return sink + 3; }
__attribute__((noinline)) static u32 d(u32 x) { sink = x + 100; touch(); return sink; }
struct ops { u32 (*f[3])(u32); };
static const struct ops table = {{a, b, c}};
static u32 (*volatile cbp)(u32);
__attribute__((noinline)) static void reg_cb(u32 (*f)(u32)) { cbp = f; }
int main(void)
{
    volatile u32 i = 0;
    u32 sum = 0;
    for (i = 0; i < 3; i++)
        sum = sum * 5 + ((const struct ops *)&table)->f[i](i + 10);
    OUT[0] = sum;
    reg_cb(d);
    OUT[1] = cbp(4);
    OUT[2] = 0xC0FFEE;
    for (;;)
        ;
}
void __start(void) { __asm__ volatile("lui $sp, 0x801f\n ori $sp, $sp, 0xff00\n jal main\n nop"); }
