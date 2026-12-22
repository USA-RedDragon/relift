/* Calls the platform adapters through compiled cartridge and device APIs. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "core.h"
#include <relift/audio.h>
#include <relift/ports.h>
#include <relift/window.h>
#include <gccore.h>
#include <wiiuse/wpad.h>

static GXRModeObj mode = { 640, 480 };
static void *scanned, *next;
static size_t video_frames;
static const int16_t *dma;
static void (*completion)(void);
static bool started;
static unsigned pad, remote, polls;
static uint64_t now;

void VIDEO_Init(void) {}
GXRModeObj *VIDEO_GetPreferredMode(void *unused) { (void)unused; return &mode; }
void VIDEO_Configure(GXRModeObj *m) { assert(m == &mode); }
size_t VIDEO_GetFrameBufferSize(GXRModeObj *m) { return (size_t)m->fbWidth * m->xfbHeight * 2; }
void *SYS_AllocateFramebuffer(GXRModeObj *m) { return calloc(1, VIDEO_GetFrameBufferSize(m)); }
void VIDEO_ClearFrameBuffer(GXRModeObj *m, void *p, uint32_t color) { assert(!color); memset(p, 0, VIDEO_GetFrameBufferSize(m)); }
unsigned VIDEO_PadFramebufferWidth(unsigned w) { return w; }
void DCFlushRange(void *p, size_t size) { assert(p && size); }
void VIDEO_SetNextFramebuffer(void *p) { next = p; ++video_frames; }
void VIDEO_SetBlack(int black) { (void)black; }
void VIDEO_Flush(void) {}
void VIDEO_WaitVSync(void) { scanned = next; }
void *VIDEO_GetCurrentFramebuffer(void) { return scanned; }
void AUDIO_Init(void *unused) { (void)unused; }
void AUDIO_SetDSPSampleRate(unsigned rate) { assert(rate == AI_SAMPLERATE_48KHZ); }
void AUDIO_RegisterDMACallback(void (*cb)(void)) { completion = cb; }
void AUDIO_InitDMA(uintptr_t addr, size_t size) { assert(size == 1024); dma = (const int16_t *)addr; }
void AUDIO_StartDMA(void) { started = true; }
void AUDIO_StopDMA(void) { started = false; }
uint64_t rl_clock_ns(void) { return now; }
void rl_sleep_ns(uint64_t ns) { now += ns; if (started && completion) completion(); }
void PAD_ScanPads(void) { ++polls; }
unsigned PAD_ButtonsHeld(unsigned i) { assert(!i); return pad; }
void WPAD_ScanPads(void) {}
unsigned WPAD_ButtonsHeld(unsigned i) { assert(!i); return remote; }

extern int rl_cartridge_main(int argc, char **argv);

int main(int argc, char **argv)
{
    assert(argc == 2);
    char *args[] = { "fixture", "--frames", "1", "--stats", "--no-save", NULL };
    assert(rl_cartridge_main(5, args) == 0);
    assert(video_frames == 2 && polls > 0);

    const rl_window_backend *b = rl_window_backend_current();
    rl_window *w = b->open("fixture", 1, 1);
    uint8_t rgb[] = {255, 0, 0};
    assert(rl_window_present_rgb(w, rgb, 1, 1));
    const uint32_t *pixels = next;
    unsigned at = 239 * 320 + 159;
    assert(pixels[at] == 0x525a52f0 && pixels[at + 320] == 0x525a52f0);
    b->close(w);

    rl_audio_out *out = rl_audio_open(48000, 2);
    assert(out != NULL);
    rl_audio_pause(out, false);
    int16_t pcm[256 * 8 * 2];
    for (size_t i = 0; i < sizeof pcm / sizeof pcm[0]; i += 2) {
        pcm[i] = -123;
        pcm[i + 1] = 456;
    }
    rl_audio_write(out, pcm, 256 * 8);
    assert(started && dma[0] == 456 && dma[1] == -123);
    completion();
    assert(dma[0] == 456 && dma[1] == -123);
    rl_audio_close(out);

    pad = PAD_BUTTON_A;
    remote = WPAD_BUTTON_RIGHT;
    rl_ports_script_frame(2);
    assert(rl_ports_read(rl_ports_find("p1", "1")) == 1.0f);
    assert(rl_ports_read(rl_ports_find("p1", "up")) == 1.0f);

    const uint8_t save[] = { 0x00, 0x88, 0xff, 0x05 };
    assert(rl_file_save_write(argv[1], save, sizeof save) == RL_FILE_SAVE_COMMITTED);
    uint8_t readback[sizeof save];
    FILE *f = rl_file_save_open(argv[1]);
    assert(f && fread(readback, 1, sizeof readback, f) == sizeof readback);
    assert(fclose(f) == 0 && !memcmp(save, readback, sizeof save));
    puts("Static frame, Wii framebuffer, stereo DMA, pad, and save passed");
}
