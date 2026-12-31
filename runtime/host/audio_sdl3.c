/**
 * @file audio_sdl3.c
 * @brief Host audio output through SDL3 (zlib license). Built with AUDIO=real.
 */
#include <relift/audio.h>
#include <relift/pad_audio.h>

#include "core.h"
#include "../core/audio_recovery.h"

#include <SDL3/SDL.h>

#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif
#if defined(__APPLE__) && TARGET_OS_IPHONE
#include <relift/ios.h>
#endif

#include <relift/settings.h>

#include <limits.h>
#include <stdlib.h>
#include <string.h>

typedef struct sdl_out {
    rl_audio_out head;
    SDL_AudioStream *stream;
    /** @brief The logical device the stream is bound to, and the audio.output name it was opened for. */
    SDL_AudioDeviceID dev;
    char output[128];
    bool paused;
    uint32_t frame_bytes;
    /**
     * @brief Frames kept queued ahead of the guest's (rl_audio_lead_visible):
     * the device's buffer and one 5 ms guest mixing period. A stream that is
     * paused while empty, or runs dry while playing, gets this much silence,
     * so playback starts with it.
     */
    uint32_t lead;
    /** @brief Frames put into the stream in all, the lead included. */
    uint64_t put;
    rl_audio_clock clock;
    /** @brief Steers the stream's rate onto the system clock; used only under the stream's lock. */
    rl_audio_drift drift;
    rl_audio_recovery recovery;
    /** @brief Input frames the device has asked for in all, and the rate applied last. */
    uint64_t asked;
    float applied;
    /** @brief The device asked for more than the stream held since the last write (set on the device's thread). */
    bool dry;
} sdl_out;

static const rl_audio_backend g_sdl;

static void SDLCALL sdl_asked(void *user, SDL_AudioStream *s, int additional, int total)
{
    sdl_out *o = user;
    if (additional > 0)
        __atomic_store_n(&o->dry, true, __ATOMIC_RELAXED);
    uint32_t request = (uint32_t)total / o->frame_bytes;
    int bytes = SDL_GetAudioStreamQueued(s);
    uint32_t held = bytes > 0 ? (uint32_t)bytes / o->frame_bytes : 0;
    float r = (float)rl_audio_pull_ratio(&o->recovery, &o->drift, o->asked, rl_clock_ns(), held, request);
    o->asked += request;
    if (r != o->applied && SDL_SetAudioStreamFrequencyRatio(s, r))
        o->applied = r;
}

/** @brief The playback device named name (audio.output), or the default one for an empty or unknown name. */
static SDL_AudioDeviceID device_named(const char *name)
{
    SDL_AudioDeviceID want = SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK;
    if (!name || !*name)
        return want;
    int n = 0;
    SDL_AudioDeviceID *ids = SDL_GetAudioPlaybackDevices(&n);
    for (int i = 0; ids && i < n; i++) {
        const char *d = SDL_GetAudioDeviceName(ids[i]);
        if (d && !strcmp(d, name))
            want = ids[i];
    }
    if (want == SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK)
        rl_log(RL_LOG_WARN, "audio", "no output named %s: using the default one", name);
    SDL_free(ids);
    return want;
}

static uint32_t sdl_outputs(char (*names)[128], uint32_t max)
{
    if (!SDL_WasInit(SDL_INIT_AUDIO) && !SDL_InitSubSystem(SDL_INIT_AUDIO))
        return 0;
    int n = 0;
    SDL_AudioDeviceID *ids = SDL_GetAudioPlaybackDevices(&n);
    uint32_t k = 0;
    for (int i = 0; ids && i < n && k < max; i++) {
        const char *d = SDL_GetAudioDeviceName(ids[i]);
        if (d && *d)
            SDL_strlcpy(names[k++], d, sizeof names[0]);
    }
    SDL_free(ids);
    return k;
}

/** @brief Moves the stream to the device audio.output names now, when it changed (the writer's thread). */
static void follow_output(sdl_out *o)
{
    const char *want = rl_setting_str("audio.output");
    if (!want)
        want = "";
    if (!strcmp(want, o->output))
        return;
    SDL_strlcpy(o->output, want, sizeof o->output);
    SDL_AudioSpec spec;
    SDL_GetAudioStreamFormat(o->stream, &spec, NULL);
    SDL_AudioDeviceID dev = SDL_OpenAudioDevice(device_named(want), &spec);
    if (!dev) {
        rl_log(RL_LOG_WARN, "audio", "SDL could not open output %s: %s", *want ? want : "(default)", SDL_GetError());
        return;
    }
    if (o->paused)
        SDL_PauseAudioDevice(dev);
    SDL_UnbindAudioStream(o->stream);
    if (!SDL_BindAudioStream(dev, o->stream)) {
        rl_log(RL_LOG_WARN, "audio", "SDL could not move to output %s: %s", want, SDL_GetError());
        SDL_CloseAudioDevice(dev);
        SDL_BindAudioStream(o->dev, o->stream);
        return;
    }
    SDL_CloseAudioDevice(o->dev);
    o->dev = dev;
    const char *name = SDL_GetAudioDeviceName(dev);
    rl_log(RL_LOG_INFO, "audio", "output now %s", name ? name : "?");
}

static rl_audio_out *sdl_open(uint32_t rate, uint32_t channels)
{
    SDL_SetHint(SDL_HINT_NO_SIGNAL_HANDLERS, "1");
    if (!SDL_WasInit(SDL_INIT_AUDIO) && !SDL_InitSubSystem(SDL_INIT_AUDIO)) {
        rl_log(RL_LOG_WARN, "audio", "SDL audio init failed: %s", SDL_GetError());
        return NULL;
    }
    SDL_AudioSpec spec = { .format = SDL_AUDIO_S16, .channels = (int)channels, .freq = (int)rate };
    const char *want = rl_setting_str("audio.output");
    SDL_AudioDeviceID opened = SDL_OpenAudioDevice(device_named(want), &spec);
    SDL_AudioStream *s = opened ? SDL_CreateAudioStream(&spec, NULL) : NULL;
    if (!s || !SDL_BindAudioStream(opened, s)) {
        rl_log(RL_LOG_WARN, "audio", "SDL could not open the output: %s", SDL_GetError());
        if (s)
            SDL_DestroyAudioStream(s);
        if (opened)
            SDL_CloseAudioDevice(opened);
        return NULL;
    }
    SDL_PauseAudioDevice(opened);
    sdl_out *o = calloc(1, sizeof *o);
    if (!o) {
        SDL_DestroyAudioStream(s);
        SDL_CloseAudioDevice(opened);
        return NULL;
    }
    o->head.b = &g_sdl;
    o->stream = s;
    o->dev = opened;
    o->paused = true;
    SDL_strlcpy(o->output, want ? want : "", sizeof o->output);
    o->frame_bytes = channels * (uint32_t)sizeof(int16_t);
    SDL_AudioDeviceID dev = opened;
    SDL_AudioSpec have = { 0 };
    int device_frames = 0;
    if (!SDL_GetAudioDeviceFormat(dev, &have, &device_frames) || device_frames <= 0)
        device_frames = 1024;
    if (have.freq > 0 && (uint32_t)have.freq != rate)
        device_frames = (int)((uint64_t)device_frames * rate / (uint32_t)have.freq + 1);
    o->lead = (uint32_t)device_frames + rate / 200;
    o->clock = (rl_audio_clock){ .rate = rate, .device = (uint32_t)device_frames };
    o->drift = (rl_audio_drift){ .rate = rate };
    o->applied = 1.0f;
    SDL_SetAudioStreamGetCallback(s, sdl_asked, o);
    const char *name = SDL_GetAudioDeviceName(dev);
    rl_log(RL_LOG_INFO, "audio", "SDL %s output %s, %u Hz, %u channels, device buffer %d frames", SDL_GetCurrentAudioDriver(),
           name ? name : "?", rate, channels, device_frames);
#if defined(__APPLE__) && TARGET_OS_IPHONE
    rl_ios_log_audio_route();
#endif
    return &o->head;
}

static void sdl_close(rl_audio_out *h)
{
    sdl_out *o = (sdl_out *)h;
    SDL_DestroyAudioStream(o->stream);
    SDL_CloseAudioDevice(o->dev);
    free(o);
}

static uint32_t sdl_held(rl_audio_out *h)
{
    sdl_out *o = (sdl_out *)h;
    int bytes = SDL_GetAudioStreamQueued(o->stream);
    return bytes > 0 ? (uint32_t)bytes / o->frame_bytes : 0;
}

/** @brief Queues the lead as silence, ahead of the guest's frames. */
static void put_lead(sdl_out *o)
{
    void *zero = calloc(o->lead, o->frame_bytes);
    if (zero) {
        SDL_PutAudioStreamData(o->stream, zero, (int)(o->lead * o->frame_bytes));
        o->put += o->lead;
    }
    free(zero);
}

/**
 * Guests play on the system clock, so a queue that ran dry (the guest was
 * late, or the device runs faster than the drift steering reaches) does not
 * refill by itself: the lead goes back in first.
 */
static void sdl_write(rl_audio_out *h, const int16_t *pcm, uint32_t frames)
{
    sdl_out *o = (sdl_out *)h;
    follow_output(o);
    if (__atomic_exchange_n(&o->dry, false, __ATOMIC_RELAXED) && o->clock.running)
        put_lead(o);
    SDL_PutAudioStreamData(o->stream, pcm, (int)(frames * o->frame_bytes));
    o->put += frames;
}

/** @brief Statistics: a queue the device found short counts as empty, though the resampler may keep a few frames. */
static uint32_t sdl_held_stats(rl_audio_out *h)
{
    sdl_out *o = (sdl_out *)h;
    return __atomic_load_n(&o->dry, __ATOMIC_RELAXED) ? 0 : sdl_held(h);
}

static uint32_t sdl_queued(rl_audio_out *h)
{
    sdl_out *o = (sdl_out *)h;
    uint64_t played = rl_audio_clock_played(&o->clock, o->put - sdl_held(h), rl_clock_ns());
    uint64_t q = o->put - played;
    return rl_audio_lead_visible(q > UINT32_MAX ? UINT32_MAX : (uint32_t)q, o->lead);
}

static void sdl_pause(rl_audio_out *h, bool paused)
{
    sdl_out *o = (sdl_out *)h;
    rl_audio_clock_run(&o->clock, !paused, o->put - sdl_held(h), rl_clock_ns());
    if (paused) {
        SDL_PauseAudioDevice(o->dev);
        o->paused = true;
        SDL_LockAudioStream(o->stream);
        rl_audio_drift_pause(&o->drift);
        SDL_UnlockAudioStream(o->stream);
        if (SDL_GetAudioStreamQueued(o->stream) == 0) {
            put_lead(o);
            __atomic_store_n(&o->dry, false, __ATOMIC_RELAXED);
        }
    } else {
        SDL_ResumeAudioDevice(o->dev);
        o->paused = false;
    }
}

typedef struct sdl_input {
    rl_audio_input head;
    SDL_AudioStream *stream;
    uint32_t rate;
} sdl_input;

static void SDLCALL input_bound(void *user, SDL_AudioStream *stream, int additional, int total)
{
    (void)user;
    (void)additional;
    (void)total;
    SDL_AudioSpec src;
    if (SDL_GetAudioStreamFormat(stream, &src, NULL) && src.freq > 0 &&
        SDL_GetAudioStreamQueued(stream) > (int64_t)src.freq * SDL_AUDIO_FRAMESIZE(src) / 4)
        SDL_ClearAudioStream(stream);
}

static rl_audio_input *input_open(void)
{
    if (!SDL_WasInit(SDL_INIT_AUDIO) && !SDL_InitSubSystem(SDL_INIT_AUDIO))
        return NULL;
    sdl_input *in = calloc(1, sizeof *in);
    if (!in)
        return NULL;
    SDL_AudioSpec mono = {.format = SDL_AUDIO_S16, .channels = 1, .freq = 48000};
    in->rate = (uint32_t)mono.freq;
    in->stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_RECORDING, &mono, NULL, NULL);
    if (!in->stream || !SDL_SetAudioStreamPutCallback(in->stream, input_bound, NULL) ||
        !SDL_ResumeAudioStreamDevice(in->stream)) {
        if (in->stream)
            SDL_DestroyAudioStream(in->stream);
        free(in);
        return NULL;
    }
    return &in->head;
}

static uint32_t input_read(rl_audio_input *h, uint32_t rate, int16_t *pcm, uint32_t max)
{
    sdl_input *in = (sdl_input *)h;
    if (rate > INT_MAX)
        return 0;
    if (rate != in->rate) {
        SDL_AudioSpec mono = {.format = SDL_AUDIO_S16, .channels = 1, .freq = (int)rate};
        if (!SDL_SetAudioStreamFormat(in->stream, NULL, &mono))
            return 0;
        in->rate = rate;
    }
    if (max > INT_MAX / sizeof *pcm)
        max = INT_MAX / sizeof *pcm;
    int bytes = SDL_GetAudioStreamData(in->stream, pcm, (int)(max * sizeof *pcm));
    return bytes > 0 ? (uint32_t)bytes / sizeof *pcm : 0;
}

static void input_close(rl_audio_input *h)
{
    sdl_input *in = (sdl_input *)h;
    SDL_DestroyAudioStream(in->stream);
    free(in);
}

static const rl_audio_backend g_sdl = {
    .name = "sdl3",
    .open = sdl_open,
    .close = sdl_close,
    .write = sdl_write,
    .queued = sdl_queued,
    .pause = sdl_pause,
    .held = sdl_held_stats,
    .outputs = sdl_outputs,
    .input_open = input_open,
    .input_read = input_read,
    .input_close = input_close,
};

const rl_audio_backend *rl_host_audio_backend(void) { return &g_sdl; }

/** @brief A stream on a controller's own sound card (relift/pad_audio.h). */
typedef struct pad_out {
    SDL_AudioStream *stream;
    uint32_t channels;
} pad_out;

static bool pad_card(const char *name, const char *want)
{
    if (want && *want)
        return SDL_strcasestr(name, want) != NULL;
    return SDL_strcasestr(name, "DualSense") || SDL_strcasestr(name, "Wireless Controller");
}

static rl_pad_out *pad_open(uint32_t rate, const char *device, uint32_t *channels)
{
    if (!SDL_WasInit(SDL_INIT_AUDIO) && !SDL_InitSubSystem(SDL_INIT_AUDIO))
        return NULL;
    int n = 0;
    SDL_AudioDeviceID *ids = SDL_GetAudioPlaybackDevices(&n);
    SDL_AudioDeviceID found = 0;
    for (int i = 0; ids && i < n && !found; i++) {
        const char *d = SDL_GetAudioDeviceName(ids[i]);
        if (d && pad_card(d, device))
            found = ids[i];
    }
    SDL_free(ids);
    if (!found)
        return NULL;
    SDL_AudioSpec have = { 0 };
    SDL_GetAudioDeviceFormat(found, &have, NULL);
    uint32_t ch = have.channels >= 4 ? 4 : 2;
    SDL_AudioSpec spec = { .format = SDL_AUDIO_S16, .channels = (int)ch, .freq = (int)rate };
    SDL_AudioStream *st = SDL_OpenAudioDeviceStream(found, &spec, NULL, NULL);
    if (!st) {
        rl_log(RL_LOG_WARN, "pad audio", "SDL could not open %s: %s", SDL_GetAudioDeviceName(found), SDL_GetError());
        return NULL;
    }
    SDL_ResumeAudioStreamDevice(st);
    pad_out *o = calloc(1, sizeof *o);
    if (!o) {
        SDL_DestroyAudioStream(st);
        return NULL;
    }
    o->stream = st;
    o->channels = ch;
    *channels = ch;
    return (rl_pad_out *)o;
}

static void pad_close(rl_pad_out *p)
{
    pad_out *o = (pad_out *)p;
    if (!o)
        return;
    SDL_DestroyAudioStream(o->stream);
    free(o);
}

static void pad_write(rl_pad_out *p, const int16_t *pcm, uint32_t frames)
{
    pad_out *o = (pad_out *)p;
    int queued = SDL_GetAudioStreamQueued(o->stream);
    if (queued > 0 && (uint32_t)queued > frames * o->channels * 2u * 20u)
        return;
    SDL_PutAudioStreamData(o->stream, pcm, (int)(frames * o->channels * sizeof *pcm));
}

static uint32_t pad_queued(rl_pad_out *p)
{
    pad_out *o = (pad_out *)p;
    int q = SDL_GetAudioStreamQueued(o->stream);
    return q > 0 ? (uint32_t)q / (o->channels * 2u) : 0;
}

static const rl_pad_audio_backend g_pad_sdl = { "SDL3", pad_open, pad_close, pad_write, pad_queued };

const rl_pad_audio_backend *rl_host_pad_audio_backend(void) { return &g_pad_sdl; }
