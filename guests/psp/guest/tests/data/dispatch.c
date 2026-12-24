/**
 * @file dispatch.c
 * @brief relift's PSP dispatch fixture (MIT, part of relift): with dispatch
 * suspended, a better thread a semaphore signal makes ready waits for the
 * resume, but a better thread sceKernelStartThread starts runs at once. It
 * prints the order the threads ran in through sceIoWrite on stdout and exits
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

    put("bye\n");
    sceKernelExitGameWithStatus(8);
    return 0;
}
