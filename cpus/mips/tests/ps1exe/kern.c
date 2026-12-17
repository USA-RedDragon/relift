typedef unsigned int u32;
#define OUT ((volatile u32 *)0x1F801000)
/* The Psy-Q call stubs: li $t2,vector; jr $t2; li $t1,number. */
#define STUB(name, vec, num, ...)                                                 \
    __attribute__((noinline, naked)) static u32 name(u32 a, u32 b, u32 c, u32 d) \
    {                                                                             \
        __asm__ volatile(".set noreorder\n li $10," #vec "\n jr $10\n li $9," #num "\n.set reorder"); \
    }
STUB(flush_cache, 0xA0, 0x44)
STUB(open_event, 0xB0, 0x08)
STUB(enable_event, 0xB0, 0x0C)
STUB(test_event, 0xB0, 0x0B)
STUB(deliver_event, 0xB0, 0x07)
STUB(close_event, 0xB0, 0x09)
STUB(disable_event, 0xB0, 0x0D)
STUB(clear_pad, 0xB0, 0x5B)
__attribute__((noinline, naked)) static u32 enter_critical(void)
{
    __asm__ volatile(".set noreorder\n li $4,1\n syscall 0\n jr $31\n nop\n.set reorder");
}
__attribute__((noinline, naked)) static void exit_critical(void)
{
    __asm__ volatile(".set noreorder\n li $4,2\n syscall 0\n jr $31\n nop\n.set reorder");
}
static u32 status(void)
{
    u32 s;
    __asm__ volatile("mfc0 %0,$12" : "=r"(s));
    return s;
}
int main(void)
{
    __asm__ volatile("mfc0 $8,$12\n nop\n ori $8,$8,0x401\n mtc0 $8,$12" ::: "$8");
    flush_cache(0, 0, 0, 0);
    clear_pad(1, 0, 0, 0);
    u32 h = open_event(0xF0000010, 0x20, 0x2000, 0);
    enable_event(h, 0, 0, 0);
    u32 before = test_event(h, 0, 0, 0);
    deliver_event(0xF0000010, 0x20, 0, 0);
    u32 first = test_event(h, 0, 0, 0);
    u32 second = test_event(h, 0, 0, 0);
    u32 closed = close_event(h, 0, 0, 0);
    u32 bad_enable = enable_event(0xDEADBEEF, 0, 0, 0);
    u32 bad_disable = disable_event(0xF10000FF, 0, 0, 0);
    u32 bad_close = close_event(0xF10000FF, 0, 0, 0);
    u32 gone = test_event(h, 0, 0, 0);
    u32 on = status() & 1;
    u32 was = enter_critical();
    u32 inside = status() & 1;
    exit_critical();
    u32 after = status() & 1;
    OUT[0] = (h >> 24) | before << 8 | first << 9 | second << 10 | gone << 11;
    OUT[1] = on | was << 1 | inside << 2 | after << 3 | (closed == 1) << 4 | (bad_enable == 1) << 5 | (bad_disable == 1) << 6 | (bad_close == 1) << 7;
    OUT[2] = 0xC0FFEE;
    for (;;)
        ;
}
void __start(void) { __asm__ volatile("lui $sp, 0x801f\n ori $sp, $sp, 0xff00\n jal main\n nop"); }
