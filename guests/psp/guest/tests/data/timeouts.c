/**
 * @file timeouts.c
 * @brief relift's PSP wait-timeout fixture (MIT, part of relift): a thread
 * that waits on a semaphore with a timeout of 1 microsecond, in a loop,
 * stays waiting while the main thread reads the clock, signals another
 * semaphore and deletes the one it waits on, so it wakes once, with the
 * deletion's error, after the main thread's call; and a wait that times out
 * with no other thread to run takes max(timeout, 205) + 35 microseconds, or
 * returns at once for a timeout of 0 or 1 and leaves the timeout as it was.
 * It prints each step through sceIoWrite on stdout and exits with status 4.
 */
#include <pspiofilemgr.h>
#include <pspkernel.h>
#include <pspthreadman.h>

PSP_MODULE_INFO("relift_timeouts", 0, 1, 0);

int sceKernelExitGameWithStatus(int status);

static SceUID out;

static void put(const char *s)
{
    unsigned n = 0;
    while (s[n])
        n++;
    sceIoWrite(out, s, n);
}

static void put_hex(unsigned v)
{
    char b[11] = "0x";
    for (int i = 0; i < 8; i++)
        b[2 + i] = "0123456789abcdef"[(v >> (28 - 4 * i)) & 15u];
    b[10] = 0;
    put(b);
}

static void line(const char *what, unsigned v)
{
    put(what);
    put(" ");
    put_hex(v);
    put("\n");
}

static volatile int placement;
static volatile int loops;
static int thread_result;
static char order[32];
static int order_n;

static void mark(char c)
{
    order[order_n++] = c;
    order[order_n++] = (char)('0' + placement);
    order[order_n] = 0;
}

static int waiter(SceSize args, void *argp)
{
    (void)args;
    SceUID sema = *(SceUID *)argp;
    int r = 0x800201A8;
    mark('B');
    placement = 2;
    while (r == 0x800201A8) {
        placement = 2;
        loops++;
        SceUInt timeout = 1;
        r = sceKernelWaitSemaCB(sema, 1, &timeout);
    }
    mark('D');
    placement = 2;
    thread_result = r;
    return 0;
}

static void two_threads(const char *title, int delete_it)
{
    SceUID th = sceKernelCreateThread("waiter", waiter, 0x12, 0x10000, 0, 0);
    SceUID s1 = sceKernelCreateSema("s1", 0, 0, 1, 0);
    SceUID s2 = sceKernelCreateSema("s2", 0, 1, 1, 0);
    order_n = 0;
    loops = 0;
    thread_result = -1;
    placement = 1;
    mark('A');
    placement = 1;
    sceKernelStartThread(th, sizeof s1, &s1);
    mark('C');
    placement = 1;
    sceKernelGetSystemTimeLow();
    sceKernelGetSystemTimeLow();
    int main_result = sceKernelSignalSema(s2, 0);
    mark('E');
    placement = 1;
    if (delete_it)
        main_result = sceKernelDeleteSema(s1);
    else
        main_result = sceKernelSignalSema(s1, 1);
    mark('F');
    placement = 1;
    put(title);
    put(": ");
    put(order);
    put("\n");
    line("  waiter result", (unsigned)thread_result);
    line("  main result", (unsigned)main_result);
    line("  waits", (unsigned)loops);
    sceKernelWaitThreadEnd(th, 0);
    sceKernelDeleteThread(th);
    if (!delete_it)
        sceKernelDeleteSema(s1);
    sceKernelDeleteSema(s2);
}

static void alone(unsigned us)
{
    SceUID s = sceKernelCreateSema("alone", 0, 0, 1, 0);
    SceUInt timeout = us;
    unsigned t0 = sceKernelGetSystemTimeLow();
    int r = sceKernelWaitSema(s, 1, &timeout);
    unsigned t = sceKernelGetSystemTimeLow() - t0;
    put("alone ");
    put_hex(us);
    put(": result ");
    put_hex((unsigned)r);
    put(t < 50 ? " at once" : t >= 230 && t <= 250 && us <= 205 ? " 240us" : t + 10 >= us + 35 && t <= us + 45 ? " timeout+35us" : " other");
    put(" left ");
    put_hex(timeout);
    put("\n");
    sceKernelDeleteSema(s);
}

int module_start(SceSize args, void *argp)
{
    (void)args;
    (void)argp;
    out = sceKernelStdout();
    put("timeouts fixture\n");
    two_threads("delete the waited semaphore", 1);
    two_threads("signal the waited semaphore", 0);
    alone(0);
    alone(1);
    alone(100);
    alone(205);
    alone(1000);
    put("bye\n");
    sceKernelExitGameWithStatus(4);
    return 0;
}
