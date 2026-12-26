/**
 * @file frame.c
 * @brief relift's PSP display fixture (MIT, part of relift): draws a known
 * pattern with plain CPU stores into a 32-bit framebuffer in VRAM and a
 * 16-bit (565) one after it, shows each through a latched
 * sceDisplaySetFrameBuf and waits for vertical blanks; prints what the
 * display reports through sceIoWrite on stdout and exits with status 5.
 * The pictures are checked by tests/run.rs from the frames the harness
 * reads back.
 */
#include <pspdisplay.h>
#include <pspiofilemgr.h>
#include <pspkernel.h>

PSP_MODULE_INFO("relift_frame", 0, 1, 0);

int sceKernelExitGameWithStatus(int status);
float sceDisplayGetFramePerSec(void);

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

static void frame_buf(const char *what, int sync)
{
    void *addr;
    int bufw, fmt;
    sceDisplayGetFrameBuf(&addr, &bufw, &fmt, sync);
    put(what);
    put(" ");
    put_hex((unsigned)addr);
    put(" ");
    put_hex((unsigned)bufw);
    put(" ");
    put_hex((unsigned)fmt);
    put("\n");
}

int module_start(SceSize args, void *argp)
{
    (void)args;
    (void)argp;
    out = sceKernelStdout();
    line("setmode", sceDisplaySetMode(0, 480, 272));
    line("vblank after setmode", sceDisplayIsVblank());
    volatile unsigned *a = (volatile unsigned *)0x44000000;
    for (unsigned y = 0; y < 272; y++)
        for (unsigned x = 0; x < 512; x++)
            a[y * 512 + x] = 0xFF000000u | ((x ^ y) & 255u) << 16 | y << 8 | (x & 255u);
    line("immediate format change", sceDisplaySetFrameBuf((void *)0x04000000, 512, 0, 0));
    line("misaligned", sceDisplaySetFrameBuf((void *)0x04000004, 512, 3, 1));
    line("stride 480", sceDisplaySetFrameBuf((void *)0x04000000, 480, 3, 1));
    line("latched 8888", sceDisplaySetFrameBuf((void *)0x04000000, 512, 3, 1));
    frame_buf("latched", 1);
    frame_buf("shown", 0);
    line("foreground", sceDisplayIsForeground());
    line("wait", sceDisplayWaitVblankStart());
    frame_buf("shown after vblank", 0);
    line("foreground", sceDisplayIsForeground());
    line("vblank", sceDisplayIsVblank());
    line("hcount", sceDisplayGetCurrentHcount());
    unsigned v0 = sceDisplayGetVcount();
    for (int i = 0; i < 3; i++)
        sceDisplayWaitVblankStart();
    line("vcount after 3 waits", sceDisplayGetVcount() - v0);
    sceKernelDelayThread(2000);
    line("vblank 2 ms later", sceDisplayIsVblank());
    v0 = sceDisplayGetVcount();
    sceDisplayWaitVblank();
    line("waitvblank outside the blank", sceDisplayGetVcount() - v0);
    v0 = sceDisplayGetVcount();
    sceDisplayWaitVblank();
    line("waitvblank inside the blank", sceDisplayGetVcount() - v0);
    volatile unsigned short *b = (volatile unsigned short *)0x44088000;
    for (unsigned y = 0; y < 272; y++)
        for (unsigned x = 0; x < 512; x++)
            b[y * 512 + x] = (unsigned short)((x >> 3 & 31u) | (y >> 2 & 63u) << 5 | ((x + y) >> 4 & 31u) << 11);
    line("latched 565", sceDisplaySetFrameBuf((void *)0x04088000, 512, 0, 1));
    sceDisplayWaitVblankStart();
    sceDisplayWaitVblankStart();
    frame_buf("shown after vblank", 0);
    union {
        float f;
        unsigned u;
    } fps = {sceDisplayGetFramePerSec()};
    line("frames per second (float bits)", fps.u);
    int mode, w, h;
    sceDisplayGetMode(&mode, &w, &h);
    line("mode", (unsigned)mode);
    line("width", (unsigned)w);
    line("height", (unsigned)h);
    sceKernelExitGameWithStatus(5);
    return 0;
}
