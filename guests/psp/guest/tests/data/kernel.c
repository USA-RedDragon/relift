/**
 * @file kernel.c
 * @brief relift's PSP kernel fixture (MIT, part of relift): threads with
 * priorities, delays and wakeups, a semaphore handing work between threads,
 * an event flag, a semaphore as a lock, a callback run by a CB wait, memory blocks of the
 * user partition and the system clock. It prints each step through
 * sceIoWrite on stdout and exits with status 3.
 */
#include <pspiofilemgr.h>
#include <pspkernel.h>
#include <pspstdio.h>
#include <pspsysmem.h>
#include <pspthreadman.h>

PSP_MODULE_INFO("relift_kernel", 0, 1, 0);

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

static void put_dec(int v)
{
    char b[12];
    int n = 0;
    unsigned u = v < 0 ? (unsigned)-v : (unsigned)v;
    do {
        b[n++] = (char)('0' + u % 10u);
        u /= 10u;
    } while (u);
    if (v < 0)
        b[n++] = '-';
    char r[12];
    for (int i = 0; i < n; i++)
        r[i] = b[n - 1 - i];
    r[n] = 0;
    put(r);
}

static void line(const char *what, int v)
{
    put(what);
    put(" ");
    put_hex((unsigned)v);
    put("\n");
}

static SceUID sema, evf, lock;
static volatile int shared;

static int worker(SceSize args, void *argp)
{
    int id = *(int *)argp;
    put("worker ");
    put_dec(id);
    put(" starts\n");
    sceKernelWaitSema(sema, 1, 0);
    put("worker ");
    put_dec(id);
    put(" got the semaphore\n");
    sceKernelWaitSema(lock, 1, 0);
    shared += id;
    sceKernelDelayThread(1000);
    sceKernelSignalSema(lock, 1);
    sceKernelSetEventFlag(evf, 1u << id);
    return id * 10;
}

static int sleeper(SceSize args, void *argp)
{
    (void)args;
    (void)argp;
    put("sleeper sleeps\n");
    int r = sceKernelSleepThread();
    line("sleeper woke", r);
    unsigned timeout = 500;
    r = sceKernelWaitSema(sema, 1, &timeout);
    line("sleeper wait with timeout", r);
    return 0;
}

static int cb_count;
static SceUID g_cb;

static int callback(int count, int arg, void *common)
{
    (void)common;
    cb_count += count;
    put("callback count ");
    put_dec(count);
    put(" arg ");
    put_dec(arg);
    put("\n");
    return 0;
}

static int cbthread(SceSize args, void *argp)
{
    (void)args;
    (void)argp;
    g_cb = sceKernelCreateCallback("cb", callback, 0);
    put("cb thread sleeps with callbacks\n");
    sceKernelDelayThreadCB(2000);
    put("cb thread done\n");
    return 0;
}

int module_start(SceSize args, void *argp)
{
    (void)args;
    (void)argp;
    out = sceKernelStdout();
    put("kernel fixture\n");
    line("main priority", sceKernelGetThreadCurrentPriority());

    sema = sceKernelCreateSema("work", 0, 0, 4, 0);
    evf = sceKernelCreateEventFlag("done", 0, 0, 0);
    lock = sceKernelCreateSema("lock", 0, 1, 1, 0);
    int ids[3] = {1, 2, 3};
    SceUID th[3];
    for (int i = 0; i < 3; i++) {
        th[i] = sceKernelCreateThread("worker", worker, 0x18 + i, 0x1000, 0, 0);
        sceKernelStartThread(th[i], sizeof ids[i], &ids[i]);
    }
    put("main signals 3\n");
    sceKernelSignalSema(sema, 3);
    u32 bits = 0;
    int r = sceKernelWaitEventFlag(evf, 0xE, PSP_EVENT_WAITAND, &bits, 0);
    line("event flag wait", r);
    line("bits", (int)bits);
    line("shared", shared);
    for (int i = 0; i < 3; i++) {
        r = sceKernelWaitThreadEnd(th[i], 0);
        line("worker exit", r);
        sceKernelDeleteThread(th[i]);
    }
    line("signal past max", sceKernelSignalSema(sema, 10));
    line("poll empty", sceKernelPollSema(sema, 1));
    line("unknown sema", sceKernelSignalSema(0x12345, 1));

    SceUID sl = sceKernelCreateThread("sleeper", sleeper, 0x10, 0x1000, 0, 0);
    sceKernelStartThread(sl, 0, 0);
    put("main wakes the sleeper\n");
    sceKernelWakeupThread(sl);
    r = sceKernelWaitThreadEnd(sl, 0);
    line("sleeper exit", r);

    SceUID cbt = sceKernelCreateThread("cbthread", cbthread, 0x10, 0x1000, 0, 0);
    sceKernelStartThread(cbt, 0, 0);
    put("main notifies\n");
    sceKernelNotifyCallback(g_cb, 7);
    sceKernelNotifyCallback(g_cb, 9);
    line("notify a deleted callback", sceKernelNotifyCallback(0x7777, 1));
    sceKernelWaitThreadEnd(cbt, 0);
    line("callbacks run", cb_count);

    int before = sceKernelTotalFreeMemSize();
    SceUID blk = sceKernelAllocPartitionMemory(2, "block", PSP_SMEM_Low, 0x10000, 0);
    line("block ok", blk > 0);
    void *head = sceKernelGetBlockHeadAddr(blk);
    line("block in user ram", (unsigned)head >= 0x08800000u && (unsigned)head < 0x0A000000u);
    line("free shrank by", before - sceKernelTotalFreeMemSize());
    line("free block", sceKernelFreePartitionMemory(blk));
    line("free again", sceKernelFreePartitionMemory(blk));
    line("bad partition", sceKernelAllocPartitionMemory(9, "x", 0, 16, 0));

    SceKernelSysClock t0, t1;
    sceKernelGetSystemTime(&t0);
    sceKernelDelayThread(5000);
    sceKernelGetSystemTime(&t1);
    line("delay advanced the clock", t1.low - t0.low >= 5000);

    sceKernelDeleteSema(lock);
    sceKernelDeleteEventFlag(evf);
    sceKernelDeleteSema(sema);
    put("bye\n");
    sceKernelExitGameWithStatus(3);
    return 0;
}
