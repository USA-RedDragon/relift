typedef unsigned int u32;
#define OUT ((volatile u32 *)0x1F801000)
#define ISTAT (*(volatile u32 *)0x1F801070)
#define IMASK (*(volatile u32 *)0x1F801074)
#define T2_COUNT (*(volatile u32 *)0x1F801120)
#define T2_MODE (*(volatile u32 *)0x1F801124)
#define T2_TARGET (*(volatile u32 *)0x1F801128)
/* An interrupt chain element (SysEnqIntRP): next, second function, first
 * function, unused. The first function acknowledges IRQ6 (timer 2) and
 * counts it; the second runs only because the first returned nonzero. */
static volatile u32 hits, seconds, noise;
__attribute__((noinline)) static void note(void) { noise = noise + 1; }
static u32 on_irq(void)
{
    note();
    if (!(ISTAT & 0x40))
        return 0;
    ISTAT = ~0x40u;
    hits++;
    return 1;
}
static u32 after(void) { seconds++; note(); return 0; }
struct elem { struct elem *next; u32 (*second)(void); u32 (*first)(void); u32 pad; };
static struct elem el = {0, after, on_irq, 0};
#define STUB(name, vec, num)                                                 \
    __attribute__((noinline, naked)) static u32 name(u32 a, u32 b)           \
    {                                                                        \
        __asm__ volatile(".set noreorder\n li $10," #vec "\n jr $10\n li $9," #num "\n.set reorder"); \
    }
static volatile u32 exit_calls;
static u32 exit_state[12];
STUB(enq, 0xC0, 0x02)
STUB(deq, 0xC0, 0x03)
STUB(return_from_exception, 0xB0, 0x17)
STUB(set_default_exit, 0xB0, 0x18)
STUB(set_custom_exit, 0xB0, 0x19)

static void custom_exit(void)
{
    ++exit_calls;
    ISTAT = ~0x40u;
    return_from_exception(0, 0);
    exit_calls += 100;
}
__attribute__((noinline, naked)) static u32 enter_critical(void) { __asm__ volatile(".set noreorder\n li $4,1\n syscall 0\n jr $31\n nop\n.set reorder"); }
__attribute__((noinline, naked)) static void exit_critical(void) { __asm__ volatile(".set noreorder\n li $4,2\n syscall 0\n jr $31\n nop\n.set reorder"); }
int main(void)
{
    for (u32 i = 0; i < 3000; i++) /* more calls than the host frame stack holds: returns must close their frames */
        note();
    enq(1, (u32)&el);
    T2_COUNT = 0;
    T2_TARGET = 2000;
    T2_MODE = 0x0058; /* reset at target, IRQ at target, repeat */
    IMASK = 0x40;
    exit_critical();
    u32 spin = 0;
    while (hits < 3 && spin < 5000000)
        spin++;
    enter_critical();
    IMASK = 0;
    u32 gone = deq(1, (u32)&el);
    u32 original = hits;
    u32 second_original = seconds;
    exit_state[0] = (u32)custom_exit;
    exit_state[1] = 0x801EFFF0u;
    set_custom_exit((u32)exit_state, 0);
    ISTAT = ~0x40u;
    T2_COUNT = 0;
    IMASK = 0x40;
    exit_critical();
    spin = 0;
    while (!exit_calls && spin++ < 5000000) {
    }
    enter_critical();
    IMASK = 0;
    set_default_exit(0, 0);
    enq(1, (u32)&el);
    ISTAT = ~0x40u;
    T2_COUNT = 0;
    IMASK = 0x40;
    exit_critical();
    spin = 0;
    while (hits == original && spin++ < 5000000) {
    }
    enter_critical();
    IMASK = 0;
    OUT[0] = original | (exit_calls == 1 && hits == original + 1) << 8;
    OUT[1] = (gone == (u32)&el) | second_original << 8;
    OUT[2] = 0xC0FFEE;
    for (;;)
        ;
}
void __start(void) { __asm__ volatile("lui $sp, 0x801f\n ori $sp, $sp, 0xff00\n jal main\n nop"); }
