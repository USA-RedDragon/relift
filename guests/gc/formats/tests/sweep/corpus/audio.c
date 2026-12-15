/* One initialized data selector per DOL. Capture the actual AID output on
 * the host; guest verdicts cover DMA, IRQ cadence and mixer activity. */
#include <gccore.h>
#include <aesndlib.h>
#include <ogc/aram.h>
#include <stdio.h>
#include <string.h>

static volatile u32 selector = 0x41554400 | CASE_ID;
static s16 tone[768 * 2] ATTRIBUTE_ALIGN(32), back[768 * 2] ATTRIBUTE_ALIGN(32);
static volatile u32 transfers, callbacks, first, last, mixed;

static u32 tick(void)
{
    u32 v;
    __asm__ volatile("mftb %0" : "=r"(v));
    return v;
}

static void ar_done(void) { transfers++; }
static void dma_done(void)
{
    u32 now = tick();
    if (!callbacks) first = now;
    last = now;
    callbacks++;
}

static void output(void *buf, u32 bytes)
{
    const s16 *samples = buf;
    for (u32 i = 0; i < bytes / 2; i++) {
        if (samples[i]) {
            mixed++;
            break;
        }
    }
    dma_done();
}

static bool await(volatile u32 *counter, u32 count)
{
    u32 start = tick();
    while (*counter < count && tick() - start < 40500000) {}
    return *counter >= count;
}

static bool roundtrip(void)
{
    static u32 blocks[8];
    AR_Init(blocks, 8);
    AR_RegisterCallback(ar_done);
    u32 addr = AR_Alloc(sizeof tone);
    AR_StartDMA(AR_MRAMTOARAM, (u32)tone, addr, sizeof tone);
    if (!await(&transfers, 1)) return false;
    DCInvalidateRange(back, sizeof back);
    AR_StartDMA(AR_ARAMTOMRAM, (u32)back, addr, sizeof back);
    return await(&transfers, 2) && !memcmp(back, tone, sizeof back);
}

int main(void)
{
    SYS_STDIO_Report(true);
    u32 which = selector & 255;
    const char *name = which == 1 ? "aram" : which == 2 ? "ai" : "aesnd";
    printf("audio %s start\n", name);
    fflush(stdout);
    for (int i = 0; i < 768; i++) {
        tone[2*i] = ((i & 31) - 16) * 768;
        tone[2*i+1] = (i & 8) ? -4096 : 4096;
    }
    DCFlushRange(tone, sizeof tone);
    bool ok;
    if (which == 3) {
        AESND_Init();
        AESND_RegisterAudioCallback(output);
        AESNDPB *voice = AESND_AllocateVoice(NULL);
        if (voice) {
            AESND_SetVoiceVolume(voice, 256, 256);
            AESND_PlayVoice(voice, VOICE_STEREO16, tone, sizeof tone, 48000, 0, true);
            AESND_Pause(false);
        }
        ok = voice && await(&callbacks, 128) && mixed > 96;
        AESND_Pause(true);
    } else {
        ok = which != 1 || roundtrip();
        AUDIO_Init(NULL);
        AUDIO_SetDSPSampleRate(which == 1 ? AI_SAMPLERATE_32KHZ : AI_SAMPLERATE_48KHZ);
        AUDIO_RegisterDMACallback(dma_done);
        AUDIO_InitDMA((u32)(which == 1 ? back : tone), sizeof tone);
        AUDIO_StartDMA();
        bool done = await(&callbacks, 17);
        AUDIO_StopDMA();
        u32 ticks = last - first, expected = which == 1 ? 15552000 : 10368000;
        ok = ok && done && ticks > expected * 99 / 100 && ticks < expected * 101 / 100;
    }
    printf("audio %s %s ar=%u callbacks=%u ticks=%u mixed=%u\n", name, ok ? "PASS" : "FAIL",
           transfers, callbacks, last - first, mixed);
    fflush(stdout);
    for (;;) VIDEO_WaitVSync();
}
