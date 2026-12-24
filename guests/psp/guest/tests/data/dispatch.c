/**
 * @file dispatch.c
 * @brief relift's PSP dispatch fixture (MIT, part of relift): with dispatch
 * suspended, a better thread a semaphore signal makes ready waits for the
 * resume, but a better thread sceKernelStartThread starts runs at once; a
 * better thread that waits for a thread's end and is woken by its terminate
 * runs only when the caller blocks, not at the caller's next start of a
 * worse thread. It prints the order the threads ran in through sceIoWrite on stdout and exits
 * with status 8.
 */
#include <pspiofilemgr.h>
#include <pspkernel.h>
#include <pspthreadman.h>

PSP_MODULE_INFO("relift_dispatch", 0, 1, 0);

int sceKernelExitGameWithStatus(int status);

static SceUID out;
static SceUID sema;
static char order[16];
static int n;

static void put(const char *s)
{
    unsigned k = 0;
    while (s[k])
        k++;
    sceIoWrite(out, s, k);
}

static void mark(char c)
{
    order[n++] = c;
    order[n] = 0;
}

static int waiter(SceSize args, void *argp)
{
    sceKernelWaitSema(sema, 1, 0);
    mark('T');
    return 0;
}

static int runner(SceSize args, void *argp)
{
    mark('T');
    return 0;
}

static SceUID target;

static int end_waiter(SceSize args, void *argp)
{
    sceKernelWaitThreadEnd(target, 0);
    mark('W');
    return 0;
}

static int sleeper(SceSize args, void *argp)
{
    sceKernelSleepThread();
    return 0;
}

static int worse(SceSize args, void *argp)
{
    mark('L');
    return 0;
}

static void report(const char *title)
{
    put(title);
    put(": ");
    put(order);
    put("\n");
    n = 0;
    order[0] = 0;
}

int module_start(SceSize args, void *argp)
{
    (void)args;
    (void)argp;
    out = sceKernelStdout();
    sema = sceKernelCreateSema("s", 0, 0, 1, 0);
    put("dispatch fixture\n");

    SceUID t = sceKernelCreateThread("waiter", waiter, 0x10, 0x1000, 0, 0);
    sceKernelStartThread(t, 0, 0);
    int state = sceKernelSuspendDispatchThread();
    sceKernelSignalSema(sema, 1);
    mark('M');
    sceKernelResumeDispatchThread(state);
    mark('R');
    sceKernelWaitThreadEnd(t, 0);
    sceKernelDeleteThread(t);
    report("signalled while suspended");

    state = sceKernelSuspendDispatchThread();
    t = sceKernelCreateThread("runner", runner, 0x10, 0x1000, 0, 0);
    sceKernelStartThread(t, 0, 0);
    mark('M');
    sceKernelResumeDispatchThread(state);
    mark('R');
    sceKernelWaitThreadEnd(t, 0);
    sceKernelDeleteThread(t);
    report("started while suspended");

    target = sceKernelCreateThread("sleeper", sleeper, 0x10, 0x1000, 0, 0);
    sceKernelStartThread(target, 0, 0);
    SceUID w = sceKernelCreateThread("endwaiter", end_waiter, 0x10, 0x1000, 0, 0);
    sceKernelStartThread(w, 0, 0);
    SceUID l = sceKernelCreateThread("worse", worse, 0x30, 0x1000, 0, 0);
    sceKernelTerminateThread(target);
    mark('M');
    sceKernelStartThread(l, 0, 0);
    mark('S');
    sceKernelDelayThread(300);
    mark('D');
    sceKernelWaitThreadEnd(w, 0);
    sceKernelDeleteThread(w);
    sceKernelDeleteThread(l);
    sceKernelDeleteThread(target);
    report("terminate wakes a better waiter");

    put("bye\n");
    sceKernelExitGameWithStatus(8);
    return 0;
}
