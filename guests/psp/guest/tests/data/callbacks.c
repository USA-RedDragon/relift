/**
 * @file callbacks.c
 * @brief relift's PSP callback fixture (MIT, part of relift): a CB wait runs
 * the thread's notified callbacks in the order they were created, whatever
 * the order of the notifications; sceKernelCheckCallback
 * inside a callback is an illegal context; a CB wait inside a callback runs
 * the callbacks notified meanwhile (one level deep) and the outer wait goes
 * on after it; sceKernelLockMutexCB that takes the mutex at once still runs
 * the notified callbacks; a callback whose function is a kernel address is
 * refused. It prints each step through sceIoWrite on stdout and exits with
 * status 6.
 */
#include <pspiofilemgr.h>
#include <pspkernel.h>
#include <pspthreadman.h>

PSP_MODULE_INFO("relift_callbacks", 0, 1, 0);

int sceKernelExitGameWithStatus(int status);
SceUID sceKernelCreateMutex(const char *name, SceUInt attr, int count, void *option);
int sceKernelLockMutexCB(SceUID id, int count, SceUInt *timeout);
int sceKernelDeleteMutex(SceUID id);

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

static SceUID inner, outer;
static int depth;

static int named(int count, int arg, void *common)
{
    put("  callback ");
    put((const char *)common);
    put("\n");
    return 0;
}

static int inner_fn(int count, int arg, void *common)
{
    line("  inner callback at depth", (unsigned)(depth + 1));
    return 0;
}

static int outer_fn(int count, int arg, void *common)
{
    depth++;
    line("  check callback inside a callback", (unsigned)sceKernelCheckCallback());
    sceKernelNotifyCallback(inner, 1);
    line("  delay CB inside a callback", (unsigned)sceKernelDelayThreadCB(300));
    depth--;
    return 0;
}

int module_start(SceSize args, void *argp)
{
    (void)args;
    (void)argp;
    out = sceKernelStdout();
    put("callbacks fixture\n");

    SceUID b = sceKernelCreateCallback("b", named, "b");
    SceUID a = sceKernelCreateCallback("a", named, "a");
    sceKernelNotifyCallback(a, 1);
    sceKernelNotifyCallback(b, 1);
    put("in creation order:\n");
    sceKernelDelayThreadCB(300);
    sceKernelDeleteCallback(a);
    sceKernelDeleteCallback(b);

    inner = sceKernelCreateCallback("inner", inner_fn, 0);
    outer = sceKernelCreateCallback("outer", outer_fn, 0);
    sceKernelNotifyCallback(outer, 1);
    put("nested:\n");
    line("  outer delay CB", (unsigned)sceKernelDelayThreadCB(300));
    sceKernelDeleteCallback(inner);
    sceKernelDeleteCallback(outer);

    SceUID m = sceKernelCreateMutex("m", 0, 0, 0);
    SceUID c = sceKernelCreateCallback("c", named, "c");
    sceKernelNotifyCallback(c, 1);
    put("lock CB of a free mutex:\n");
    line("  lock", (unsigned)sceKernelLockMutexCB(m, 1, 0));
    sceKernelDeleteCallback(c);
    sceKernelDeleteMutex(m);

    line("kernel address function", (unsigned)sceKernelCreateCallback("k", (SceKernelCallbackFunction)0x88000000, 0));

    put("bye\n");
    sceKernelExitGameWithStatus(6);
    return 0;
}
