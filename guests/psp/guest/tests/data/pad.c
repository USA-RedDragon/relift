/**
 * @file pad.c
 * @brief relift's PSP controller fixture (MIT, part of relift): samples the
 * pad at each vertical blank in analog mode and prints each change of the
 * buttons and the stick, then the sampling settings' errors, a read of the
 * buffer that waits for the next sample, a negative read and the latch;
 * through sceIoWrite on stdout, exiting with status 6. tests/run.rs drives
 * the pad with an input script.
 */
#include <pspctrl.h>
#include <pspdisplay.h>
#include <pspiofilemgr.h>
#include <pspkernel.h>

PSP_MODULE_INFO("relift_pad", 0, 1, 0);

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

int module_start(SceSize args, void *argp)
{
    (void)args;
    (void)argp;
    out = sceKernelStdout();
    line("cycle", sceCtrlSetSamplingCycle(0));
    line("mode", sceCtrlSetSamplingMode(PSP_CTRL_MODE_ANALOG));
    line("bad mode", sceCtrlSetSamplingMode(2));
    line("bad cycle", sceCtrlSetSamplingCycle(100));
    SceCtrlData d;
    unsigned last = 0xFFFFFFFFu;
    unsigned v0 = sceDisplayGetVcount();
    for (int i = 0; i < 40; i++) {
        sceDisplayWaitVblankStart();
        sceCtrlPeekBufferPositive(&d, 1);
        unsigned now = d.Buttons | (unsigned)d.Lx << 24 | (unsigned)d.Ly << 16;
        if (now != last) {
            line("frame", sceDisplayGetVcount() - v0);
            line("  buttons", d.Buttons);
            line("  stick", (unsigned)d.Lx << 8 | d.Ly);
            last = now;
        }
    }
    SceCtrlData many[8];
    line("first read", sceCtrlReadBufferPositive(many, 8));
    line("read waits for one sample", sceCtrlReadBufferPositive(many, 8));
    sceDisplayWaitVblankStart();
    sceDisplayWaitVblankStart();
    sceDisplayWaitVblankStart();
    line("read after 3 vblanks", sceCtrlReadBufferPositive(many, 8));
    line("peek 8", sceCtrlPeekBufferPositive(many, 8));
    line("peek 65", sceCtrlPeekBufferPositive(many, 65));
    sceCtrlReadBufferNegative(&d, 1);
    line("negative buttons", d.Buttons);
    SceCtrlLatch l;
    sceCtrlReadLatch(&l);
    sceDisplayWaitVblankStart();
    sceDisplayWaitVblankStart();
    line("latch samples", sceCtrlPeekLatch(&l));
    line("  make", l.uiMake);
    line("  break", l.uiBreak);
    line("  press", l.uiPress);
    line("  release", l.uiRelease);
    sceKernelExitGameWithStatus(6);
    return 0;
}
