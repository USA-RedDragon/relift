/**
 * @file alarms.c
 * @brief relift's PSP alarm and clock fixture (MIT, part of relift): an
 * alarm wakes the sleeping main thread from its handler, which runs on no
 * thread of its own (sceKernelGetThreadId fails there) about 41
 * microseconds past its time (never sooner than 215 after the call); a
 * handler that returns a time goes off again; a cancelled alarm does not
 * run, and cancelling or referring to it after is an unknown alarm; an
 * alarm goes off while the main thread spins in a loop that makes no kernel
 * call, since the clock counts the instructions a thread runs. It prints
 * each step through sceIoWrite on stdout and exits with status 5.
 */
#include <pspiofilemgr.h>
#include <pspkernel.h>
#include <pspthreadman.h>

PSP_MODULE_INFO("relift_alarms", 0, 1, 0);

int sceKernelExitGameWithStatus(int status);

static SceUID out;
static SceUID self;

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

static volatile unsigned handler_at;
static volatile unsigned handler_tid;
static volatile int hits;

static SceUInt wake(void *common)
{
    handler_at = sceKernelGetSystemTimeLow();
    handler_tid = (unsigned)sceKernelGetThreadId();
    sceKernelWakeupThread(self);
    return 0;
}

static SceUInt again(void *common)
{
    hits++;
    return hits < 3 ? 500 : 0;
}

static SceUInt quiet(void *common)
{
    handler_at = sceKernelGetSystemTimeLow();
    return 0;
}

static const char *when(unsigned t, unsigned lo, unsigned hi)
{
    return t < lo ? "early" : t > hi ? "late" : "on time";
}

static void wakes(unsigned us)
{
    unsigned t0 = sceKernelGetSystemTimeLow();
    SceUID a = sceKernelSetAlarm(us, wake, 0);
    sceKernelSleepThread();
    unsigned woke = sceKernelGetSystemTimeLow();
    unsigned lo = us < 215 ? 245 : us + 30;
    put("alarm ");
    put_hex(us);
    put(": handler ");
    put(when(handler_at - t0, lo, lo + 25));
    put(", main ");
    put(when(woke - handler_at, 40, 60));
    put(" after it, ");
    put(a > 0 ? "uid ok" : "no uid");
    put("\n");
    line("  thread id in the handler", handler_tid);
    line("  cancel after it ran", (unsigned)sceKernelCancelAlarm(a));
}

int module_start(SceSize args, void *argp)
{
    (void)args;
    (void)argp;
    out = sceKernelStdout();
    self = sceKernelGetThreadId();
    put("alarms fixture\n");
    wakes(0);
    wakes(200);
    wakes(1000);

    hits = 0;
    sceKernelSetAlarm(100, again, 0);
    sceKernelDelayThread(3000);
    line("handler returning 500, hits", (unsigned)hits);

    hits = 0;
    unsigned before = sceKernelGetSystemTimeLow();
    SceUID a = sceKernelSetAlarm(500, again, 0);
    SceKernelAlarmInfo info;
    info.size = sizeof info;
    line("refer pending", (unsigned)sceKernelReferAlarmStatus(a, &info));
    line("  size", (unsigned)info.size);
    line("  schedule from the call, in 100 us", (info.schedule.low - before + 10) / 100);
    line("  handler is again", info.handler == again);
    line("cancel pending", (unsigned)sceKernelCancelAlarm(a));
    sceKernelDelayThread(2000);
    line("cancelled, hits", (unsigned)hits);
    line("refer cancelled", (unsigned)sceKernelReferAlarmStatus(a, &info));
    line("null handler", (unsigned)sceKernelSetAlarm(100, 0, 0));

    handler_at = 0;
    unsigned t0 = sceKernelGetSystemTimeLow();
    sceKernelSetAlarm(1000, quiet, 0);
    volatile unsigned spins = 0;
    while (handler_at == 0 && spins < 100000000u)
        spins++;
    put("spinning main: alarm ");
    put(handler_at != 0 ? "ran" : "never ran");
    put(", ");
    put(when(handler_at - t0, 1030, 1055));
    put("\n");

    put("bye\n");
    sceKernelExitGameWithStatus(5);
    return 0;
}
