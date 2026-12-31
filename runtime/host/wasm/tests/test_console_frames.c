#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <relift/settings.h>

#if defined(TEST_GBA)
#include "../gba.c"
#elif defined(TEST_N64)
#define main n64_main
#include "../n64.c"
#undef main
#else
#error Select TEST_GBA or TEST_N64
#endif

static unsigned audio_frames;
static unsigned menu_polls;
static unsigned key_polls;
static unsigned video_frames;
static uint16_t sampled_at;

bool rl_channel_keys(uint32_t *mask)
{
    ++key_polls;
    *mask = 0;
    return true;
}

bool rl_channel_video(uint16_t w, uint16_t h, const uint8_t *pixels)
{
    assert(w && h && pixels);
    ++video_frames;
    return true;
}

bool rl_wasm_menu_frame(void) { return ++menu_polls == 1; }
void rl_wasm_battery_prepare(void) {}

static int64_t volume = 50;
const rl_setting_def *rl_settings_def(const char *key)
{
    static const rl_setting_def presence = {0};
    return strcmp(key, "audio.volume") == 0 ? &presence : NULL;
}
int64_t rl_setting_int(const char *key) { assert(strcmp(key, "audio.volume") == 0); return volume; }
bool rl_setting_bool(const char *key) { (void)key; return false; }

bool rl_channel_audio(uint32_t rate, uint16_t channels, const int16_t *pcm, size_t frames)
{
#if defined(TEST_GBA)
    assert(rate == RL_GBA_AUDIO_RATE);
#else
    assert(rate == RL_N64_AUDIO_RATE);
#endif
    assert(channels == 2 && frames == 1 && pcm[0] == 5000 && pcm[1] == -5000);
    audio_frames += frames;
    return true;
}

static unsigned samples_taken;
static unsigned take(int16_t *pcm)
{
    if (samples_taken++)
        return 0;
    pcm[0] = 10000;
    pcm[1] = -10000;
    return 1;
}

void rl_sched_break(rl_sched_cpu *s) { (void)s; abort(); }

#if defined(TEST_GBA)
void rl_gba_keypad_poll(rl_gba *g) { (void)g; sampled_at = key_polls; }
void rl_gba_frame_rgb(const uint16_t *pixels, uint8_t *dst) { (void)pixels; (void)dst; }
void rl_gba_audio_sync(rl_gba *g, uint64_t when) { (void)g; assert(when == 25); }
uint32_t rl_gba_audio_take(rl_gba *g, int16_t *pcm, uint32_t cap) { (void)g; assert(cap >= 1); return take(pcm); }
int rl_gba_save_poll(rl_gba *g, const char *path, uint64_t delay) { (void)g; (void)path; (void)delay; return 0; }
int rl_gba_save_write(rl_gba *g, const char *path) { (void)g; (void)path; abort(); }
bool rl_gba_save_dirty(const rl_gba *g) { (void)g; return false; }
#else
bool rl_n64_p1_mouse_sync(rl_n64 *m) { (void)m; return false; }
void rl_wasm_mouse_mode(bool enabled) { assert(!enabled); }
bool rl_n64_dd_swapping(const rl_n64 *m) { (void)m; return false; }
bool rl_n64_dd_dirty(const rl_n64 *m) { (void)m; return false; }
int rl_n64_dd_save_write(rl_n64 *m, const char *path, uint64_t now) { (void)m; (void)path; (void)now; abort(); }
int rl_n64_dd_swap(rl_n64 *m, uint8_t *next, const uint8_t *errors, uint64_t delay)
{
    (void)m; (void)next; (void)errors; (void)delay; abort();
}
bool rl_n64_dd_save_name(char *out, size_t size, const char *first, const char *sha)
{
    (void)out; (void)size; (void)first; (void)sha; abort();
}
void rl_n64_poll_pad(rl_n64 *m, unsigned port)
{
    (void)m;
    assert(port == 0);
    sampled_at = key_polls;
}
bool rl_n64_scanout(rl_n64 *m, uint8_t *pixels, size_t cap, uint32_t *w, uint32_t *h)
{
    (void)m;
    (void)pixels;
    assert(cap > 0);
    *w = *h = 1;
    return true;
}
size_t rl_n64_audio_take(rl_n64 *m, int16_t *pcm, size_t cap) { (void)m; assert(cap >= 1); return take(pcm); }
int rl_n64_save_poll(rl_n64 *m, const char *path, uint64_t delay) { (void)m; (void)path; (void)delay; return 0; }
int rl_n64_save_write(rl_n64 *m, const char *path) { (void)m; (void)path; abort(); }
bool rl_n64_save_dirty(const rl_n64 *m) { (void)m; return false; }
#endif

int main(void)
{
#if defined(TEST_GBA)
    on_frame(NULL, NULL, 25);
#else
    on_frame(NULL, NULL);
#endif
    const uint16_t expected = 2;
    if (audio_frames != 1 || menu_polls != 2 || key_polls != 2 || video_frames != 1 || sampled_at != expected) {
        fprintf(stderr, "audio=%u menu=%u input=%u video=%u keys=%x expected=%x\n",
                audio_frames, menu_polls, key_polls, video_frames, sampled_at, expected);
        return 1;
    }
    return 0;
}
