#define ASYNC_POLL
#define _start unused_poll_entry
#include "aio-lifetime.c"
#undef _start

static long delayed_release(void)
{
    long kid = call(57, 0, 0, 0, 0, 0, 0);
    if (kid < 0)
        finish(130);
    if (!kid) {
        long delay[2] = {0, 100000000};
        if (call(35, (long)delay, 0, 0, 0, 0, 0))
            finish(131);
        release();
        finish(0);
    }
    return kid;
}

static void joined(long kid)
{
    unsigned status = 0;
    if (call(61, kid, (long)&status, 0, 0, 0, 0) != kid || status)
        finish(132);
}

#if defined(SIGNAL_WAIT)
static volatile unsigned delivered;

static void on_signal(int n)
{
    if (n == 10)
        delivered++;
}

__asm__(".text\n"
        ".type restore,@function\n"
        "restore:\n"
        "mov $15,%eax\n"
        "syscall\n"
        "ud2\n"
        ".size restore,.-restore\n");
extern void restore(void);

static void signal_cases(void)
{
    struct {
        void (*handler)(int);
        unsigned long flags;
        void (*restorer)(void);
        unsigned long mask;
    } action = { on_signal, 0x4000000, restore, 0 };
    const long normal[2] = {1, 0};
    const long zero[2] = {0, 0};
    for (int i = 0; i < 3; i++) {
        if (i)
            action.flags |= 0x10000000;
        if (call(13, 10, (long)&action, 0, 8, 0, 0))
            finish(143 + i);
        if (i == 2) {
            release();
            struct poll_entry { int fd; short events, result; } notifier = {poll_req.counter, 1, 0};
            if (call(7, (long)&notifier, 1, 1000, 0, 0, 0) != 1 || !(notifier.result & 1))
                finish(146);
        }
        long pid = call(39, 0, 0, 0, 0, 0, 0);
        long kid = call(57, 0, 0, 0, 0, 0, 0);
        if (kid < 0)
            finish(147);
        if (!kid) {
            long delay[2] = {0, 100000000};
            if (call(35, (long)delay, 0, 0, 0, 0, 0) || call(62, pid, 10, 0, 0, 0, 0))
                finish(148);
            finish(0);
        }
        long want = i == 2 ? 2 : 1;
        long out[8] = {0};
        long n = call(208, ctx, want, want, (long)out, (long)normal, 0);
        joined(kid);
        if (n != (i == 2 ? 1 : -4) || delivered != (unsigned)(i + 1))
            finish(149 + i);
        if (i == 2 && (out[0] != 71 || !(out[2] & 1)))
            finish(152);
        if (call(208, ctx, 0, 1, (long)event, (long)zero, 0) != 0)
            finish(153);
    }
}
#endif

#ifdef DESTROY_WAIT
static long destroy_result;
static int destroy_done;

__attribute__((used, noreturn)) static void destroy_thread(void)
{
    const long delay[2] = {0, 100000000};
    if (call(35, (long)delay, 0, 0, 0, 0, 0))
        finish(154);
    destroy_result = call(207, ctx, 0, 0, 0, 0, 0);
    __atomic_store_n(&destroy_done, 1, __ATOMIC_RELEASE);
    call(202, (long)&destroy_done, 129, 1, 0, 0, 0);
    call(60, 0, 0, 0, 0, 0, 0);
    __builtin_unreachable();
}

__asm__(".pushsection .bss\n"
        ".balign 16\n"
        "destroy_stack: .skip 65536\n"
        "destroy_stack_end:\n"
        ".popsection\n"
        ".text\n"
        ".type spawn_destroy,@function\n"
        "spawn_destroy:\n"
        "mov $56,%eax\n"
        "mov $0x50f00,%edi\n"
        "lea destroy_stack_end(%rip),%rsi\n"
        "xor %edx,%edx\n"
        "xor %r10d,%r10d\n"
        "xor %r8d,%r8d\n"
        "syscall\n"
        "test %eax,%eax\n"
        "jnz 1f\n"
        "call destroy_thread\n"
        "ud2\n"
        "1: ret\n"
        ".size spawn_destroy,.-spawn_destroy\n");
extern long spawn_destroy(void);

__attribute__((noreturn)) static void destroy_case(void)
{
    if (spawn_destroy() < 0)
        finish(155);
    const long normal[2] = {1, 0};
    long n = call(208, ctx, 1, 1, (long)event, (long)normal, 0);
    while (!__atomic_load_n(&destroy_done, __ATOMIC_ACQUIRE)) {
        long r = call(202, (long)&destroy_done, 128, 0, (long)normal, 0, 0);
        if (r && r != -11 && r != -4)
            finish(156);
    }
    if (destroy_result || n != -22)
        finish(n == 0 ? 157 : n == 1 ? 158 : 159);
    finish(0);
}
#endif

__attribute__((noreturn)) void _start(void)
{
    setup();
#if defined(DESTROY_WAIT)
    destroy_case();
#elif defined(SIGNAL_WAIT)
    signal_cases();
    finish(call(207, ctx, 0, 0, 0, 0, 0) ? 142 : 0);
#else
#ifdef MOVE_RING
    long old = ctx;
    unsigned nr = ((volatile const unsigned *)old)[1];
    long bytes = (32L + 32L * nr + 4095) & -4096L;
    long dst = call(9, 0, bytes, 3, 34, -1, 0);
    if (dst < 0)
        finish(133);
    if (call(25, old, bytes, bytes, 3, dst, 0) != dst)
        finish(134);
    const long zero[2] = {0, 0};
    if (call(208, old, 0, 1, (long)event, (long)zero, 0) != -22)
        finish(135);
    ctx = dst;
#endif
    long kid = delayed_release();
    const long huge[2] = {9223372036854775807L, 999999999};
    const long normal[2] = {1, 0};
#ifdef MOVE_RING
    long n = call(208, ctx, 1, 1, (long)event, (long)normal, 0);
#else
    long n = call(208, ctx, 1, 1, (long)event, (long)huge, 0);
#endif
    joined(kid);
    if (n != 1)
        finish(n == 0 ? 136 : n == -22 ? 137 : 138);
    if (event[0] != 71 || event[1] != (long)&poll_req || !(event[2] & 1))
        finish(139);
    if (counter(poll_req.counter) != 1)
        finish(140);
    if (call(208, ctx, 1, 1, (long)event, (long)normal, 0) != 0)
        finish(141);
    finish(call(207, ctx, 0, 0, 0, 0, 0) ? 142 : 0);
#endif
}
