/**
 * @file pad_audio.c
 * @brief A controller's own sound output and HD haptics (relift/pad_audio.h): the sound classes, their routes, the
 * pad stream's volume and delay, and the voice coils' signal.
 */
#include "core.h"

#include <relift/mods.h>
#include <relift/pad_audio.h>
#include <relift/settings.h>

#include <math.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#define PAD_SIDES 2u
#define PAD_PLAYERS 8u

static struct {
    pthread_mutex_t lock;
    const rl_sound_class *classes;
    uint32_t n;
    rl_sound_classify_fn *fn;
    void *user;
    int32_t mod;
    const rl_pad_audio_backend *backend;
    const rl_pad_hw *hw;
    rl_pad_out *out;
    bool tried;
    uint32_t rate, channels;
    rl_delay pad_delay;
    rl_haptic haptics[PAD_PLAYERS][PAD_SIDES];
    rl_haptic_phase phase[PAD_SIDES][2];
    bool any_haptics;
    float speaker_set;
    int16_t *buf;
    uint32_t buf_cap;
} g = { .lock = PTHREAD_MUTEX_INITIALIZER, .mod = -1 };

int rl_pad_audio_classes(const rl_sound_class *classes, uint32_t n, rl_sound_classify_fn *classify, void *user,
                         int32_t mod)
{
    if (!classify)
        return -1;
    for (uint32_t i = 0; i < n; i++)
        if (!classes[i].setting)
            return -1;
    pthread_mutex_lock(&g.lock);
    g.classes = classes;
    g.n = n;
    g.fn = classify;
    g.user = user;
    g.mod = mod;
    pthread_mutex_unlock(&g.lock);
    return 0;
}

bool rl_pad_audio_wanted(void)
{
    pthread_mutex_lock(&g.lock);
    bool w = g.fn && g.n && (g.mod < 0 || rl_mod_on((uint32_t)g.mod));
    pthread_mutex_unlock(&g.lock);
    return w;
}

int32_t rl_pad_audio_classify(uint32_t voice, rl_sound_read_fn *read, uint64_t addr, uint64_t size, uint32_t format)
{
    pthread_mutex_lock(&g.lock);
    rl_sound_classify_fn *fn = g.fn;
    void *user = g.user;
    uint32_t n = g.n;
    const rl_sound_class *classes = g.classes;
    bool on = fn && n && (g.mod < 0 || rl_mod_on((uint32_t)g.mod));
    pthread_mutex_unlock(&g.lock);
    if (!on)
        return -1;
    uint32_t id = 0;
    int32_t cls = fn(user, read, addr, size, format, &id);
    if (cls < 0 || (uint32_t)cls >= n)
        cls = -1;
    if (cls >= 0 && rl_settings_def("audio.source_trace") && rl_setting_bool("audio.source_trace"))
        rl_log(RL_LOG_INFO, "pad audio", "voice %u plays %08x: %s", voice, id, classes[cls].name);
    return cls;
}

rl_pad_route rl_pad_audio_route(int32_t cls)
{
    pthread_mutex_lock(&g.lock);
    const char *key = cls >= 0 && (uint32_t)cls < g.n ? g.classes[cls].setting : NULL;
    pthread_mutex_unlock(&g.lock);
    if (!key || !rl_settings_def(key))
        return RL_PAD_ROUTE_TV;
    uint32_t v = rl_setting_enum(key);
    return v > RL_PAD_ROUTE_BOTH ? RL_PAD_ROUTE_TV : (rl_pad_route)v;
}

void rl_pad_hw_set(const rl_pad_hw *hw)
{
    pthread_mutex_lock(&g.lock);
    g.hw = hw;
    pthread_mutex_unlock(&g.lock);
}

void rl_pad_audio_set_backend(const rl_pad_audio_backend *b)
{
    pthread_mutex_lock(&g.lock);
    g.backend = b;
    pthread_mutex_unlock(&g.lock);
}

static int64_t setting_int(const char *key, int64_t def)
{
    return rl_settings_def(key) ? rl_setting_int(key) : def;
}

rl_pad_output_result rl_pad_output(uint32_t player, rl_pad_output_kind kind, const uint8_t *value, size_t bytes)
{
    pthread_mutex_lock(&g.lock);
    const rl_pad_hw *hw = g.hw;
    pthread_mutex_unlock(&g.lock);
    if (!hw || !hw->output)
        return RL_PAD_OUTPUT_NO_DEVICE;
    if (!value)
        return RL_PAD_OUTPUT_FAILED;
    if (kind == RL_PAD_OUTPUT_RUMBLE && bytes == 2) {
        const uint32_t strength = (uint32_t)setting_int("input.rumble_strength", 100);
        const uint64_t low = (uint64_t)value[0] * strength / 100;
        const uint64_t high = (uint64_t)value[1] * strength / 100;
        const uint8_t scaled[2] = { low > 255 ? 255 : (uint8_t)low, high > 255 ? 255 : (uint8_t)high };
        return hw->output(player, kind, scaled, sizeof scaled);
    }
    return hw->output(player, kind, value, bytes);
}

static uint32_t sync_frames(uint32_t rate, bool pad_side)
{
    int64_t ms = setting_int("audio.pad_sync", 0);
    int64_t wait = pad_side ? (ms > 0 ? ms : 0) : (ms < 0 ? -ms : 0);
    return (uint32_t)(wait * (int64_t)rate / 1000);
}

uint32_t rl_pad_audio_tv_delay(void)
{
    int64_t ms = setting_int("audio.pad_sync", 0);
    return ms < 0 ? (uint32_t)-ms : 0;
}

void rl_delay_set(rl_delay *d, uint32_t lag, uint32_t channels)
{
    if (d->channels != channels || lag + 1 > d->cap) {
        uint32_t cap = lag + 1;
        int16_t *ring = calloc((size_t)cap * channels, sizeof *ring);
        if (!ring)
            return;
        free(d->ring);
        d->ring = ring;
        d->cap = cap;
        d->at = 0;
        d->channels = channels;
    }
    d->lag = lag;
}

void rl_delay_run(rl_delay *d, const int16_t *in, int16_t *out, uint32_t n)
{
    if (!d->ring || d->lag == 0) {
        if (out != in)
            memcpy(out, in, (size_t)n * d->channels * sizeof *out);
        return;
    }
    for (uint32_t i = 0; i < n; i++) {
        uint32_t rd = (d->at + d->cap - d->lag) % d->cap;
        for (uint32_t c = 0; c < d->channels; c++) {
            int16_t heard = d->ring[(size_t)rd * d->channels + c];
            d->ring[(size_t)d->at * d->channels + c] = in[(size_t)i * d->channels + c];
            out[(size_t)i * d->channels + c] = heard;
        }
        d->at = (d->at + 1) % d->cap;
    }
}

void rl_delay_free(rl_delay *d)
{
    free(d->ring);
    memset(d, 0, sizeof *d);
}

static float clampf(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }

void rl_haptic_render(rl_haptic_phase *ph, const rl_haptic *h, float gain, uint32_t rate, int16_t *out, uint32_t n)
{
    const double tau = 6.283185307179586;
    double lf = clampf(h->low_freq, 20.0f, 1000.0f) / rate, hf = clampf(h->high_freq, 20.0f, 1000.0f) / rate;
    float la = clampf(h->low_amp, 0.0f, 1.0f) * gain, ha = clampf(h->high_amp, 0.0f, 1.0f) * gain;
    for (uint32_t i = 0; i < n; i++) {
        double v = la * sin(ph->low * tau) + ha * sin(ph->high * tau);
        ph->low += lf;
        ph->high += hf;
        if (ph->low >= 1.0)
            ph->low -= 1.0;
        if (ph->high >= 1.0)
            ph->high -= 1.0;
        v *= 32767.0 * 0.5;
        out[i] = (int16_t)(v > 32767.0 ? 32767 : v < -32768.0 ? -32768 : v);
    }
}

rl_haptic rl_pad_haptics_get(uint32_t player, uint32_t side)
{
    rl_haptic z = { 0 };
    if (player >= PAD_PLAYERS || side >= PAD_SIDES)
        return z;
    pthread_mutex_lock(&g.lock);
    rl_haptic h = g.haptics[player][side];
    pthread_mutex_unlock(&g.lock);
    return h;
}

void rl_pad_haptics(uint32_t player, uint32_t side, const rl_haptic *h)
{
    if (player >= PAD_PLAYERS || side >= PAD_SIDES || !h)
        return;
    pthread_mutex_lock(&g.lock);
    g.haptics[player][side] = *h;
    bool active = h->low_amp > 0.0f || h->high_amp > 0.0f;
    g.any_haptics |= active;
    const rl_pad_hw *hw = g.hw;
    bool coils = g.out && g.channels >= 4;
    pthread_mutex_unlock(&g.lock);
    if (coils || !hw || !hw->rumble)
        return;
    float k = (float)setting_int("input.rumble_strength", 100) / 100.0f;
    hw->rumble(player, clampf(h->low_amp * k, 0.0f, 1.0f), clampf(h->high_amp * k, 0.0f, 1.0f));
}

static bool open_stream(uint32_t rate)
{
    if (g.out)
        return true;
#ifdef RL_HOST_AUDIO
    if (!g.backend)
        g.backend = rl_host_pad_audio_backend();
#endif
    if (g.tried || !g.backend || !g.backend->open)
        return false;
    g.tried = true;
    const char *dev = rl_settings_def("audio.pad_output") ? rl_setting_str("audio.pad_output") : "";
    uint32_t ch = 2;
    g.out = g.backend->open(rate, dev ? dev : "", &ch);
    if (!g.out)
        return false;
    g.rate = rate;
    g.channels = ch >= 4 ? 4 : 2;
    rl_log(RL_LOG_INFO, "pad audio", "controller sound open: %s, %u channels at %u Hz", g.backend->name, g.channels,
           rate);
    return true;
}

static int16_t sat(int32_t v) { return v > 32767 ? 32767 : v < -32768 ? -32768 : (int16_t)v; }

static bool write_pad(const int16_t *stereo, uint32_t frames, uint32_t rate, bool direct)
{
    if (!frames || !rate)
        return false;
    pthread_mutex_lock(&g.lock);
    bool want = direct || (g.fn && g.n && (g.mod < 0 || rl_mod_on((uint32_t)g.mod))) || g.any_haptics;
    if (!want || !open_stream(rate) || (direct && g.rate != rate)) {
        pthread_mutex_unlock(&g.lock);
        return false;
    }
    uint32_t ch = g.channels;
    if (g.buf_cap < frames) {
        free(g.buf);
        g.buf = malloc((size_t)frames * 4 * sizeof *g.buf);
        g.buf_cap = g.buf ? frames : 0;
        if (!g.buf) {
            pthread_mutex_unlock(&g.lock);
            return false;
        }
    }
    int16_t *tmp = g.buf + (size_t)frames * 2;
    int32_t vol = (int32_t)setting_int("audio.pad_volume", 100);
    int32_t gain = vol * 256 / 100;
    for (uint32_t i = 0; i < frames; i++) {
        int32_t l = stereo ? stereo[2 * i] : 0, r = stereo ? stereo[2 * i + 1] : 0;
        g.buf[2 * i] = sat(l * gain / 256);
        g.buf[2 * i + 1] = sat(r * gain / 256);
    }
    rl_delay_set(&g.pad_delay, sync_frames(rate, true), 2);
    rl_delay_run(&g.pad_delay, g.buf, tmp, frames);
    float speaker = vol > 0 ? 1.0f : 0.0f;
    if (g.hw && g.hw->speaker && speaker != g.speaker_set) {
        g.hw->speaker(speaker);
        g.speaker_set = speaker;
    }
    bool queued = ch == 2;
    if (ch == 2) {
        g.backend->write(g.out, tmp, frames);
    } else {
        int16_t *four = malloc((size_t)frames * 4 * sizeof *four);
        int16_t *coil[PAD_SIDES];
        coil[0] = malloc((size_t)frames * sizeof *coil[0]);
        coil[1] = malloc((size_t)frames * sizeof *coil[1]);
        if (four && coil[0] && coil[1]) {
            float k = (float)setting_int("input.rumble_strength", 100) / 100.0f;
            for (uint32_t s = 0; s < PAD_SIDES; s++) {
                rl_haptic h = g.haptics[0][s];
                rl_haptic_phase p = g.phase[s][0];
                rl_haptic_render(&p, &h, k, rate, coil[s], frames);
                g.phase[s][0] = p;
            }
            for (uint32_t i = 0; i < frames; i++) {
                four[4 * i] = tmp[2 * i];
                four[4 * i + 1] = tmp[2 * i + 1];
                four[4 * i + 2] = coil[0][i];
                four[4 * i + 3] = coil[1][i];
            }
            g.backend->write(g.out, four, frames);
            queued = true;
        }
        free(four);
        free(coil[0]);
        free(coil[1]);
    }
    pthread_mutex_unlock(&g.lock);
    return queued;
}

void rl_pad_audio_write(const int16_t *stereo, uint32_t frames, uint32_t rate)
{
    (void)write_pad(stereo, frames, rate, false);
}

bool rl_pad_audio_write_direct(const int16_t *stereo, uint32_t frames, uint32_t rate)
{
    return write_pad(stereo, frames, rate, true);
}

bool rl_pad_audio_active(void)
{
    pthread_mutex_lock(&g.lock);
    bool a = g.out != NULL;
    pthread_mutex_unlock(&g.lock);
    return a;
}

void rl_pad_audio_reset(void)
{
    pthread_mutex_lock(&g.lock);
    if (g.out && g.backend && g.backend->close)
        g.backend->close(g.out);
    g.out = NULL;
    g.backend = NULL;
    g.hw = NULL;
    g.tried = false;
    g.classes = NULL;
    g.n = 0;
    g.fn = NULL;
    g.user = NULL;
    g.mod = -1;
    g.any_haptics = false;
    g.speaker_set = 0;
    memset(g.haptics, 0, sizeof g.haptics);
    memset(g.phase, 0, sizeof g.phase);
    rl_delay_free(&g.pad_delay);
    free(g.buf);
    g.buf = NULL;
    g.buf_cap = 0;
    pthread_mutex_unlock(&g.lock);
}
