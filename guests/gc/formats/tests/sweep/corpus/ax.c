/* AX HLE protocol probe. No retail DSP image: an inert HALT image asks
 * Dolphin's GC fallback to handle the AX command lists. Not a test for LLE
 * or hardware. The CPU only prepares source data, PBs, and command lists. */
#include <gccore.h>
#include <ogc/aram.h>
#include <ogc/dsp.h>
#include <stdio.h>
#include <string.h>

static volatile u32 selector = 0x41584300 | CASE_ID;
static const char *const names[] = {"", "ax16", "ax8", "axadpcm", "axlinear", "axfx", "axroute"};
static u16 halt[16] ATTRIBUTE_ALIGN(32) = {0x0021};
static u16 pb[128] ATTRIBUTE_ALIGN(32), init[32] ATTRIBUTE_ALIGN(32), cmd[64] ATTRIBUTE_ALIGN(32);
static u16 updates[64] ATTRIBUTE_ALIGN(32), ramp[13][160] ATTRIBUTE_ALIGN(32);
static s32 bus[3][160] ATTRIBUTE_ALIGN(32), scratch[3][160] ATTRIBUTE_ALIGN(32);
static u8 src[256] ATTRIBUTE_ALIGN(32);
static s16 out[4][320] ATTRIBUTE_ALIGN(32);
static s32 surround[160] ATTRIBUTE_ALIGN(32);
static dsptask_t task;
static volatile u32 ready, yields, callbacks, first, last;

static u32 tick(void)
{
    u32 v;
    __asm__ volatile("mftb %0" : "=r"(v));
    return v;
}

static void init_done(dsptask_t *t) { (void)t; ready++; }
static void resumed(dsptask_t *t) { (void)t; yields++; }
static void played(void)
{
    last = tick();
    if (!callbacks) first = last;
    callbacks++;
}

static bool await(volatile u32 *value, u32 n)
{
    u32 start = tick();
    while (*value < n && tick() - start < 40500000) {}
    return *value >= n;
}

static void pair(u16 *p, u32 v) { p[0] = v >> 16; p[1] = v; }
static u32 phys(void *p) { return (u32)MEM_VIRTUAL_TO_PHYSICAL(p); }

static bool render(unsigned which)
{
    static u32 blocks[8];
    AR_Init(blocks, 8);
    u32 ar = AR_Alloc(sizeof src);
    for (int i = 0; i < 128; i++) {
        if (which == 2)
            src[i] = (u8)((i & 31) * 6 - 96);
        else if (which == 3) {
            /* ADPCM: a predictor with feedback, 16 groups of 14 nibbles. */
            src[i] = (i & 7) ? (u8)(i * 37) : 9;
        } else {
            s16 v = ((i & 31) - 16) * 768;
            src[2*i] = v >> 8;
            src[2*i+1] = v;
        }
    }
    DCFlushRange(src, sizeof src);
    AR_StartDMA(AR_MRAMTOARAM, (u32)src, ar, sizeof src);
    while (AR_GetDMAStatus()) {}
    AUDIO_Init(NULL);
    AUDIO_SetDSPSampleRate(AI_SAMPLERATE_32KHZ);
    DSP_Init();
    task.prio = 255;
    task.iram_maddr = (void *)phys(halt);
    task.iram_len = sizeof halt;
    task.init_cb = init_done;
    task.res_cb = resumed;
    DCFlushRange(halt, sizeof halt);
    DSP_AddTask(&task);
    if (!await(&ready, 1)) return false;

    pair(pb + 2, phys(pb));
    pb[4] = which == 4 ? 1 : 2; /* linear or unresampled */
    pb[6] = 3; /* main L, R */
    pb[7] = 1; /* running */
    pb[9] = 0x8000;
    pb[11] = 0x4000;
    pb[50] = 0x7fff;
    pb[55] = 1; /* inclusive loop addresses */
    pb[56] = which == 2 ? 0x19 : which == 3 ? 0 : 0x0a;
    u32 pos = which == 2 ? ar : which == 3 ? ar * 2 + 2 : ar / 2;
    pair(pb + 57, pos);
    pair(pb + 59, which == 3 ? ar * 2 + 255 : pos + 127);
    pair(pb + 61, pos);
    pb[79] = which == 2 ? 256 : 2048;
    if (which == 3) {
        pb[63] = 1024;
        pb[80] = pb[90] = 9;
    }
    pair(pb + 83, which == 4 ? 0xc000 : 0x10000);
    cmd[0] = 0; pair(cmd + 1, phys(init));
    cmd[3] = 2; pair(cmd + 4, phys(pb));
    cmd[6] = 3;
    unsigned n = 7;
    if (which == 5) {
        /* Send nine buses with independent ramps. Feed each AUX upload
         * straight back to the main bus to make the return audible. */
        pb[6] = 0x3fff;
        for (unsigned i = 0; i < 9; i++) {
            pb[9 + i*2] = 0x1800 + i * 0x280;
            pb[10 + i*2] = i + 1;
        }
        pb[93] = 1; pb[95] = 0x5000; pb[96] = 0x3000;
        pb[35] = 1; pb[37] = 1;
        pair(pb + 39, phys(updates));
        updates[0] = 9; updates[1] = 0x1000;
        updates[2] = 11; updates[3] = 0x6000;
        DCFlushRange(updates, sizeof updates);
        cmd[n++] = 4; pair(cmd + n, phys(bus)); n += 2; pair(cmd + n, phys(bus)); n += 2;
        cmd[n++] = 5; pair(cmd + n, phys(bus)); n += 2; pair(cmd + n, phys(bus)); n += 2;
    } else if (which == 6) {
        /* Round-trip the complete L/R/S accumulator, restore it with
         * inverted L and a partial return, then use the compressor. */
        cmd[n++] = 6; pair(cmd + n, phys(bus)); n += 2;
        cmd[n++] = 17; pair(cmd + n, phys(bus)); n += 2;
        cmd[n++] = 1; pair(cmd + n, phys(bus)); n += 2;
        cmd[n++] = 0x3000; cmd[n++] = 0x2000; cmd[n++] = 0x1000;
        cmd[n++] = 16; pair(cmd + n, phys(scratch)); n += 2; pair(cmd + n, phys(bus)); n += 2;
        cmd[n++] = 18; cmd[n++] = 1024; cmd[n++] = 2; pair(cmd + n, phys(ramp)); n += 2;
        for (unsigned i = 0; i < 13; i++)
            for (unsigned j = 0; j < 160; j++) ramp[i][j] = 0x5000 + 73*i + 15*j;
        DCFlushRange(ramp, sizeof ramp);
    }
    cmd[n++] = 14; pair(cmd + n, phys(surround)); n += 2;
    unsigned dest = n;
    n += 2;
    cmd[n++] = 15;
    DCFlushRange(init, sizeof init);
    DCFlushRange(pb, sizeof pb);
    DCInvalidateRange(out, sizeof out);
    DCInvalidateRange(surround, sizeof surround);
    for (unsigned i = 0; i < 4; i++) {
        pair(cmd + dest, phys(out[i]));
        DCFlushRange(cmd, sizeof cmd);
        DSP_SendMailTo(0xbabe0000 | n);
        while (DSP_CheckMailTo()) {}
        DSP_SendMailTo(phys(cmd));
        if (!await(&yields, i + 1)) return false;
    }
    DCInvalidateRange(pb, sizeof pb);
    u32 loud = 0, hash = 2166136261u;
    for (unsigned i = 0; i < sizeof out; i++) {
        u8 v = ((u8 *)out)[i];
        hash = (hash ^ v) * 16777619u;
        if (v) loud++;
    }
    printf("AX mix %08x nz=%u pos=%04x%04x hist=%04x/%04x\n", hash, loud, pb[61], pb[62], pb[81], pb[82]);
    AUDIO_RegisterDMACallback(played);
    AUDIO_InitDMA((u32)out, sizeof out);
    AUDIO_StartDMA();
    bool done = await(&callbacks, 21);
    AUDIO_StopDMA();
    return done && loud > 1000;
}

int main(void)
{
    SYS_STDIO_Report(true);
    unsigned which = selector & 255;
    printf("audio %s HLE-only start\n", names[which]);
    fflush(stdout);
    bool ok = render(which);
    printf("audio %s %s init=%u yields=%u callbacks=%u ticks=%u\n", names[which], ok ? "PASS" : "FAIL",
           ready, yields, callbacks, last - first);
    fflush(stdout);
    for (;;) VIDEO_WaitVSync();
}
