/**
 * @file vsync.c
 * @brief relift's PSP vertical blank fixture (MIT, part of relift): the
 * timing and state sceDisplay and sceCtrl report around the vertical blank:
 * the foreground latch, sceDisplayWaitVblank inside the blank,
 * sceDisplayWaitVblankStartMulti, the accumulated line count and its
 * adjustment, the lines left of the blank, the vertical sync, the waits
 * with dispatch suspended, the blank's length, what a controller peek
 * costs, the idle cancel threshold, the RTC tick and a vertical blank
 * sub-interrupt handler; prints through sceIoWrite on stdout and exits with
 * status 6. The handler's address is read from a data word so that discovery
 * finds it as a pointer root.
 */
#include <pspctrl.h>
#include <pspdisplay.h>
#include <pspintrman.h>
#include <pspiofilemgr.h>
#include <pspkernel.h>
#include <psprtc.h>
#include <psputils.h>

PSP_MODULE_INFO("relift_vsync", 0, 1, 0);

int sceKernelExitGameWithStatus(int status);
int sceDisplayWaitVblankStartMulti(int vblanks);
int sceDisplayAdjustAccumulatedHcount(int value);
int sceDisplayGetVblankRest(void);
int sceDisplayIsVsync(void);
int sceDisplayGetCurrentHcount(void);
int sceDisplayGetAccumulatedHcount(void);
int sceDisplayGetBrightness(int *level, int *unk);

static SceUID out;

static void put(const char *s)
{
    unsigned n = 0;
    while (s[n])
        n++;
    sceIoWrite(out, s, n);
}

static void line(const char *what, unsigned v)
{
    char b[11] = "0x";
    for (int i = 0; i < 8; i++)
        b[2 + i] = "0123456789abcdef"[(v >> (28 - 4 * i)) & 15u];
    b[10] = 0;
    put(what);
    put(" ");
    put(b);
    put("\n");
}

static volatile unsigned intr_count, intr_vcount, intr_hcount, intr_vblank, intr_arg;

static void vblank_handler(int no, void *arg)
{
    intr_count++;
    intr_vcount = sceDisplayGetVcount();
    intr_hcount = (unsigned)sceDisplayGetCurrentHcount();
    intr_vblank = (unsigned)sceDisplayIsVblank();
    intr_arg = (unsigned)arg + (unsigned)no;
}

static void *volatile handler = (void *)vblank_handler;

static void busy(unsigned us)
{
    unsigned t0 = sceKernelGetSystemTimeLow();
    while (sceKernelGetSystemTimeLow() - t0 < us)
        continue;
}

int module_start(SceSize args, void *argp)
{
    (void)args;
    (void)argp;
    out = sceKernelStdout();
    sceDisplaySetFrameBuf((void *)0x04000000, 512, 3, 1);
    sceDisplayWaitVblankStart();
    line("foreground", sceDisplayIsForeground());
    sceDisplaySetFrameBuf(0, 512, 3, 0);
    line("foreground after an immediate off", sceDisplayIsForeground());
    sceDisplayWaitVblankStart();
    line("foreground after the next vblank", sceDisplayIsForeground());
    sceDisplaySetFrameBuf((void *)0x04000000, 512, 3, 0);

    sceDisplayWaitVblankStart();
    line("vsync early in the blank", sceDisplayIsVsync());
    line("lines left early in the blank", sceDisplayGetVblankRest());
    line("waitvblank inside the blank", sceDisplayWaitVblank());
    unsigned v0 = sceDisplayGetVcount();
    unsigned t0 = sceKernelGetSystemTimeLow();
    while (!sceDisplayIsVsync())
        continue;
    line("vsync starts after (us)", sceKernelGetSystemTimeLow() - t0);
    while (sceDisplayIsVblank())
        continue;
    line("blank ends after (us)", sceKernelGetSystemTimeLow() - t0);
    line("lines left outside the blank", sceDisplayGetVblankRest());
    line("vcount stays", sceDisplayGetVcount() - v0);

    line("multi 0", sceDisplayWaitVblankStartMulti(0));
    sceDisplayWaitVblankStart();
    v0 = sceDisplayGetVcount();
    sceDisplayWaitVblankStartMulti(3);
    line("multi 3 from a vblank wait", sceDisplayGetVcount() - v0);
    busy(21700);
    sceDisplayWaitVblankStartMulti(1);
    line("multi 1 called a frame late", sceDisplayGetVcount() - v0);

    line("adjust -1", sceDisplayAdjustAccumulatedHcount(-1));
    line("adjust 1000", sceDisplayAdjustAccumulatedHcount(1000));
    line("accumulated", sceDisplayGetAccumulatedHcount());
    sceDisplayAdjustAccumulatedHcount(0x7FFFFFFF);
    busy(100);
    line("accumulated after the wrap", sceDisplayGetAccumulatedHcount());

    int state = sceKernelSuspendDispatchThread();
    line("waitvblankstart with dispatch suspended", sceDisplayWaitVblankStart());
    sceKernelResumeDispatchThread(state);

    SceCtrlData pad[64];
    unsigned best = 1000;
    for (int i = 0; i < 8; i++) {
        t0 = sceKernelGetSystemTimeLow();
        sceCtrlPeekBufferPositive(pad, 1);
        unsigned d = sceKernelGetSystemTimeLow() - t0;
        best = d < best ? d : best;
    }
    line("peek between clock reads (us)", best);
    line("peek 64 at start", sceCtrlPeekBufferPositive(pad, 64));

    int reset = 5, back = 5;
    line("idle threshold", sceCtrlGetIdleCancelThreshold(&reset, &back));
    line("  reset", (unsigned)reset);
    line("  back", (unsigned)back);
    line("set idle threshold 129", sceCtrlSetIdleCancelThreshold(129, 0));
    line("set idle threshold 0 -1", sceCtrlSetIdleCancelThreshold(0, -1));
    sceCtrlGetIdleCancelThreshold(&reset, &back);
    line("  reset", (unsigned)reset);
    line("  back", (unsigned)back);
    line("bad pointer", sceCtrlGetIdleCancelThreshold((int *)0xDEADBEEF, 0));

    u64 tick0, tick1;
    sceRtcGetCurrentTick(&tick0);
    sceDisplayWaitVblankStart();
    sceRtcGetCurrentTick(&tick1);
    line("rtc tick high", (unsigned)(tick0 >> 32));
    line("rtc ticks over a vblank wait above 1000", tick1 - tick0 > 1000);
    sceKernelDcacheWritebackAll();
    sceKernelDcacheWritebackInvalidateAll();

    line("register", sceKernelRegisterSubIntrHandler(PSP_VBLANK_INT, 2, handler, (void *)0x100));
    line("register bad", sceKernelRegisterSubIntrHandler(PSP_VBLANK_INT, 16, handler, 0));
    sceDisplayWaitVblankStart();
    line("handler runs before enable", intr_count);
    line("enable", sceKernelEnableSubIntr(PSP_VBLANK_INT, 2));
    v0 = sceDisplayGetVcount();
    for (int i = 0; i < 3; i++)
        sceDisplayWaitVblankStart();
    line("handler runs over 3 vblanks", intr_count);
    line("  vcount", intr_vcount - v0);
    line("  hcount", intr_hcount);
    line("  vblank", intr_vblank);
    line("  arg + no", intr_arg);
    unsigned n0 = intr_count;
    busy(40000);
    line("handler runs while a thread spins 40 ms", intr_count - n0);
    line("disable", sceKernelDisableSubIntr(PSP_VBLANK_INT, 2));
    n0 = intr_count;
    sceDisplayWaitVblankStart();
    line("handler runs disabled", intr_count - n0);
    line("release", sceKernelReleaseSubIntrHandler(PSP_VBLANK_INT, 2));

    void *top;
    int stride = 7, fmt = 7;
    line("getframebuf NULL top", sceDisplayGetFrameBuf(0, &stride, &fmt, 0));
    line("getframebuf kernel stride", sceDisplayGetFrameBuf(&top, (int *)((unsigned)&stride | 0x80000000u), &fmt, 0));
    line("  stride untouched", (unsigned)stride);
    int level = -1, unk = -1;
    line("getbrightness", sceDisplayGetBrightness(&level, &unk));
    line("  unk", (unsigned)unk);
    static const unsigned addrs[] = {0x84000000u, 0x04600000u, 0x0C000000u, 0x24000000u, 0x04800000u, 0x10000000u};
    for (unsigned i = 0; i < sizeof addrs / sizeof addrs[0]; i++) {
        line("setframebuf at", addrs[i]);
        line("  result", sceDisplaySetFrameBuf((void *)addrs[i], 512, 3, 1));
    }
    sceDisplaySetFrameBuf((void *)0x04000000, 512, 3, 1);
    sceKernelExitGameWithStatus(6);
    return 0;
}
