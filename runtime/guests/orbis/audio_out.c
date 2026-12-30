/** @file audio_out.c
 * @brief Legacy AudioOut PCM ports over the shared host audio stream.
 * Legacy ABI reference: Kyty 4733b7e1c91b10554a52007903d74dc76c39a230,
 * Audio.cpp and Libs/Errno.h (MIT). Its Open and GetPortState distinguish
 * type 4 as a one-channel output. This is a native relift implementation.
 */
#include "orbis_int.h"
#include "hle_handlers.h"

#include <relift/menu.h>
#include <relift/pad_audio.h>
#include <relift/pacing.h>

#include <errno.h>
#include <inttypes.h>
#include <math.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define AUDIO_INVALID_PORT UINT64_C(0x80260003)
#define AUDIO_INVALID_POINTER UINT64_C(0x80260004)
#define AUDIO_PORT_FULL UINT64_C(0x80260005)
#define AUDIO_INVALID_SAMPLE_FREQ UINT64_C(0x80260008)
#define AUDIO_OUT_OF_MEMORY UINT64_C(0x8026000d)

enum { PORTS = 32, MAX_FRAMES = 4096, UNITY = 32768, AUDIO_RATE = 48000, PAD_SPEAKER = 4 };

#include "audio_sink.inc"

typedef struct audio_port {
    pthread_mutex_t lock;
    pthread_cond_t closed;
    rl_audio_out *out;
    uint64_t ready_ns, generation, submitted, last_output_us;
    uint32_t frames, channels;
    int32_t volume[2];
    bool floating, playing, pad_speaker, dropped, closing, main_port, closed_main, nonzero;
} audio_port;

static audio_port g_ports[PORTS];
static pthread_once_t g_once = PTHREAD_ONCE_INIT;

static void setup_ports(void)
{
    for (size_t i = 0; i < PORTS; i++)
        if (pthread_mutex_init(&g_ports[i].lock, NULL) || pthread_cond_init(&g_ports[i].closed, NULL) ||
            pthread_mutex_init(&sinks[i].lock, NULL) || pthread_cond_init(&sinks[i].changed, NULL))
            rl_orbis_stop("orbis-audioout", "cannot initialize port synchronization");
}

static bool port_open(const audio_port *p)
{
    return p->out || p->pad_speaker;
}

static audio_port *lock_slot(uint32_t handle)
{
    if (!handle || handle > PORTS)
        return NULL;
    pthread_once(&g_once, setup_ports);
    audio_port *p = &g_ports[handle - 1];
    pthread_mutex_lock(&p->lock);
    return p;
}

static audio_port *lock_port(uint32_t handle)
{
    audio_port *p = lock_slot(handle);
    if (!p)
        return NULL;
    if (port_open(p) && !p->closing)
        return p;
    pthread_mutex_unlock(&p->lock);
    return NULL;
}

static void close_locked(audio_port *p)
{
    rl_audio_out *out = p->out;
    if (port_open(p))
        pthread_cond_broadcast(&p->closed);
    p->out = NULL;
    p->pad_speaker = false;
    p->closing = false;
    pthread_mutex_unlock(&p->lock);
    rl_audio_close(out);
}

static atomic_bool audio_initialized;
static atomic_bool audio2_initialized;

uint64_t h_sceAudioOutInit(rl_orbis_call *k)
{
    (void)k;
    return atomic_exchange(&audio_initialized, true) ? UINT32_C(0x8026000e) : 0;
}

uint64_t h_sceAudioOut2GetSpeakerArrayMemorySize(rl_orbis_call *k)
{
    uint32_t n = (uint32_t)k->a[0], spatial = (uint32_t)k->a[1], ambi = (uint32_t)k->a[2];
    if (!spatial && ambi == 1 && n == 2) return 0xad40;
    if (!spatial && ambi == 1 && n == 6) return 0xada0;
    if (!spatial && (ambi == 1 || ambi == 2) && n == 8) return 0xae00;
    if (!spatial && !ambi && n == 8) return 0x2e0;
    if (spatial == 1 && ambi == 1 && n == 8) return 0xb380;
    rl_orbis_stop("orbis-audioout2", "sceAudioOut2GetSpeakerArrayMemorySize: speakers=%u spatial=%u ambi=%u", n, spatial, ambi);
}

uint64_t h_sceAudioOut2Initialize(rl_orbis_call *k)
{
    (void)k;
    return atomic_exchange(&audio2_initialized, true) ? UINT32_C(0x80268004) : 0;
}

static pthread_mutex_t audio2_lock = PTHREAD_MUTEX_INITIALIZER;
static uint32_t audio2_frames, audio2_limit[2];
static bool audio2_measured;
static const uint32_t audio2_default[16] = {8, 0, 0, 1, 256};
static const uint32_t audio2_first[16] = {4, 72, 0, 2, 256, 1};
static const uint32_t audio2_second[16] = {20, 512, 0, 1, 512, 1};

static bool audio2_access(uint64_t addr, size_t len, uint32_t permission)
{
    return addr && addr <= UINT64_MAX - len && rl_orbis_guest_accessible(addr, len, permission);
}

static bool audio2_store(uint64_t addr, const void *src, size_t len)
{
    return audio2_access(addr, len, RL_VM_W) && rl_orbis_write(addr, src, len);
}

static _Noreturn void audio2_shape(const char *name, const uint32_t p[16])
{
    rl_orbis_stop("orbis-audioout2", "%s: fields=[%u,%u,%u,%u,%u,%u] default-tail=%s", name,
                  p[0], p[1], p[2], p[3], p[4], p[5], memcmp(p + 6, audio2_default + 6, 40) ? "no" : "yes");
}

static void audio2_params(const char *name, uint64_t addr, uint32_t p[16])
{
    if (!atomic_load(&audio2_initialized) || !audio2_access(addr, 64, RL_VM_R) || !rl_orbis_read(addr, p, 64))
        rl_orbis_stop("orbis-audioout2", "%s: uninitialized or unreadable parameters", name);
    if (RL_HOST_BE)
        for (unsigned i = 0; i < 16; ++i)
            p[i] = __builtin_bswap32(p[i]);
}

uint64_t h_sceAudioOut2ContextResetParam(rl_orbis_call *k)
{
    uint32_t p[16];
    for (unsigned i = 0; i < 16; ++i)
        p[i] = RL_HOST_BE ? __builtin_bswap32(audio2_default[i]) : audio2_default[i];
    if (!atomic_load(&audio2_initialized) || !audio2_store(k->a[0], p, sizeof p))
        rl_orbis_stop("orbis-audioout2", "sceAudioOut2ContextResetParam: uninitialized or unwritable parameters");
    return 0;
}

static bool audio2_local_size(const char *name, const uint32_t p[16])
{
    return rl_orbis_local_control(name) && !memcmp(p + 6, audio2_default + 6, 40) &&
           (p[0] || p[1]) && p[0] <= 256 && p[1] <= 1024 && p[2] <= p[1] && p[3] && p[3] <= 16 &&
           p[4] >= 32 && p[4] <= MAX_FRAMES && !(p[4] & (p[4] - 1)) && p[5] <= 1;
}

uint64_t h_sceAudioOut2ContextQueryMemory(rl_orbis_call *k)
{
    const char *name = "sceAudioOut2ContextQueryMemory";
    uint32_t p[16];
    audio2_params(name, k->a[0], p);
    uint64_t size;
    if (!memcmp(p, audio2_first, sizeof p))
        size = 0x45698;
    else if (!memcmp(p, audio2_second, sizeof p))
        size = 0x78e9c;
    else if (audio2_local_size(name, p))
        size = 0x80000;
    else
        audio2_shape(name, p);
    if (RL_HOST_BE)
        size = __builtin_bswap64(size);
    if (!audio2_store(k->a[1], &size, sizeof size))
        audio2_shape(name, p);
    return 0;
}

uint64_t h_sceAudioOut2ContextCreate(rl_orbis_call *k)
{
    const char *name = "sceAudioOut2ContextCreate";
    uint32_t p[16];
    audio2_params(name, k->a[0], p);
    const uint64_t buf = k->a[1], size = k->a[2], out = k->a[3], handle = 0;
    const bool measured = !memcmp(p, audio2_first, sizeof p) && size == 0x45698;
    const bool local = size == 0x80000 && memcmp(p, audio2_first, sizeof p) && memcmp(p, audio2_second, sizeof p) &&
                       audio2_local_size(name, p);
    if ((!measured && !local) || (buf & 15) || !audio2_access(buf, size, RL_VM_RW) ||
        (out < buf ? buf - out < 8 : out - buf < size) ||
        (k->a[0] < buf ? buf - k->a[0] < sizeof p : k->a[0] - buf < size))
        audio2_shape(name, p);
    pthread_mutex_lock(&audio2_lock);
    bool ok = !audio2_frames && audio2_store(out, &handle, sizeof handle);
    if (ok) {
        audio2_frames = p[4];
        audio2_limit[0] = p[0];
        audio2_limit[1] = p[1];
        audio2_measured = measured;
    }
    pthread_mutex_unlock(&audio2_lock);
    if (!ok)
        audio2_shape(name, p);
    return 0;
}

static bool audio2_live_context(void)
{
    pthread_mutex_lock(&audio2_lock);
    bool live = audio2_measured && audio2_frames == 256;
    pthread_mutex_unlock(&audio2_lock);
    return live;
}

static bool audio2_zero_block(uint64_t addr, size_t size)
{
    static const uint8_t zero[0x400];
    uint8_t data[sizeof zero];
    return size <= sizeof data && audio2_access(addr, size, RL_VM_R) && rl_orbis_read(addr, data, size) &&
           !memcmp(data, zero, size);
}

static int16_t pcm_sample(double sample, int32_t volume);

#include "audio2_stream.inc"

uint64_t h_sceAudioOut2ContextPush(rl_orbis_call *k)
{
    if (!k->a[0] && (uint32_t)k->a[2] <= 1 && audio2_live_context() && audio2_zero_block(k->a[1], 0x400))
        return UINT32_C(0x80268001);
    if (rl_orbis_local_control("sceAudioOut2ContextPush"))
        return audio2_push(k);
    rl_orbis_stop("orbis-audioout2", "sceAudioOut2ContextPush: unmeasured context or input");
}

uint64_t h_sceAudioOut2SpeakerArrayCreate(rl_orbis_call *k)
{
    const uint64_t out = k->a[0], a = k->a[1], b = k->a[2];
    if (audio2_live_context() && audio2_zero_block(a, 64) && audio2_zero_block(b, 64) &&
        (a < b ? b - a : a - b) >= 64 && (!out || (audio2_access(out, 8, RL_VM_W) &&
        (out < a ? a - out >= 8 : out - a >= 64) && (out < b ? b - out >= 8 : out - b >= 64))))
        return UINT32_C(0x80268001);
    if (rl_orbis_local_control("sceAudioOut2SpeakerArrayCreate"))
        return audio2_speaker_create(k);
    rl_orbis_stop("orbis-audioout2", "sceAudioOut2SpeakerArrayCreate: unmeasured buffers or context");
}

void rl_orbis_audio_out_reset(void)
{
    pthread_mutex_lock(&audio2_lock);
    audio2_reset_locked();
    atomic_store(&audio_initialized, false);
    pthread_once(&g_once, setup_ports);
    for (size_t i = 0; i < PORTS; i++) {
        pthread_mutex_lock(&g_ports[i].lock);
        g_ports[i].closed_main = false;
        close_locked(&g_ports[i]);
    }
}

uint64_t h_sceAudioOutOpen(rl_orbis_call *k)
{
    uint32_t type = (uint32_t)k->a[1], index = (uint32_t)k->a[2];
    uint32_t frames = (uint32_t)k->a[3], rate = (uint32_t)k->a[4], format = (uint32_t)k->a[5];
    if (rl_orbis_is_ps5() && (uint32_t)k->a[0] == 255 && type == 0 && index == 0 && format == 0 && rate == 44100 &&
        (frames == 256 || frames == 512 || frames == 1024 || frames == 2048))
        return AUDIO_INVALID_SAMPLE_FREQ;
    bool pad = type == PAD_SPEAKER;
    if ((!pad && type > 1) || index || !frames || frames > MAX_FRAMES || rate != AUDIO_RATE)
        rl_orbis_stop("orbis-audioout", "unsupported sceAudioOutOpen port type %u, index %u, frame count %u or rate %u",
                      type, index, frames, rate);
    if ((pad && format != 0 && format != 3) || (format != 0 && format != 1 && format != 3 && format != 4))
        rl_orbis_stop("orbis-audioout", "unsupported sceAudioOutOpen format %u", format);
    pthread_once(&g_once, setup_ports);
    for (uint32_t i = 0; i < PORTS; i++) {
        audio_port *p = &g_ports[i];
        pthread_mutex_lock(&p->lock);
        if (port_open(p)) {
            pthread_mutex_unlock(&p->lock);
            continue;
        }
        p->channels = (format == 0 || format == 3) ? 1u : 2u;
        p->floating = format >= 3;
        p->pad_speaker = pad;
        p->main_port = type == 0;
        p->nonzero = false;
        p->closed_main = false;
        p->dropped = false;
        bool guard = rl_orbis_is_ps5() && (pad || rl_audio_backend_current() != rl_audio_null_backend());
        p->out = guard ? sink_open(pad, p->channels, false) : pad ? NULL : rl_audio_open(rate, p->channels);
        if (guard && !p->out)
            p->pad_speaker = false;
        p->frames = frames;
        p->generation++;
        p->ready_ns = 0;
        p->submitted = 0;
        p->last_output_us = 0;
        p->volume[0] = UNITY;
        p->volume[1] = UNITY;
        p->playing = false;
        bool opened = port_open(p);
        pthread_mutex_unlock(&p->lock);
        return opened ? i + 1 : AUDIO_OUT_OF_MEMORY;
    }
    return AUDIO_PORT_FULL;
}

static int16_t pcm_sample(double sample, int32_t volume)
{
    double scaled = sample * volume / UNITY;
    if (scaled >= INT16_MAX)
        return INT16_MAX;
    if (scaled <= INT16_MIN)
        return INT16_MIN;
    return isnan(scaled) ? 0 : (int16_t)(scaled + (scaled < 0 ? -0.5 : 0.5));
}

/** @brief Wait for existing PCM, bounded by the host drain policy.
 * obSCEne de5efc40 reports a grain-sized result for null output on a
 * 512-frame main port. The same probe observes a wait on queued close.
 */
static uint64_t drain_locked(audio_port *p, bool closing, bool stamp)
{
    uint64_t generation = p->generation, deadline = p->ready_ns, submitted = p->submitted;
    uint64_t now = rl_clock_ns();
    uint64_t started = rl_menu_game_clock_ns();
    uint64_t budget = rl_pacing_audio_drain_budget(p->out, AUDIO_RATE, deadline > now ? deadline - now : 0);
    for (;;) {
        uint64_t newer = p->submitted - submitted;
        if (rl_clock_ns() >= deadline && rl_pacing_audio_drained(p->out, newer)) {
            if (stamp && submitted && !newer)
                p->last_output_us = rl_orbis_elapsed_us();
            return p->frames;
        }
        if (rl_menu_game_clock_ns() - started >= budget) {
            rl_log(RL_LOG_WARN, "orbis-audioout", "host PCM queue did not drain before timeout");
            return p->frames;
        }
        struct timespec until;
        if (timespec_get(&until, TIME_UTC) != TIME_UTC) {
            rl_log(RL_LOG_WARN, "orbis-audioout", "cannot read the clock while draining PCM");
            return p->frames;
        }
        until.tv_nsec += 1000000L;
        if (until.tv_nsec >= 1000000000L) {
            until.tv_nsec -= 1000000000L;
            until.tv_sec++;
        }
        int rc = pthread_cond_timedwait(&p->closed, &p->lock, &until);
        if (!port_open(p) || p->generation != generation || p->closing != closing)
            return AUDIO_INVALID_PORT;
        if (rc && rc != ETIMEDOUT) {
            rl_log(RL_LOG_WARN, "orbis-audioout", "cannot wait for the PCM queue: %d", rc);
            return p->frames;
        }
    }
}

uint64_t h_sceAudioOutClose(rl_orbis_call *k)
{
    audio_port *p = lock_port((uint32_t)k->a[0]);
    if (!p)
        return AUDIO_INVALID_PORT;
    if (rl_orbis_is_ps5() && !p->pad_speaker && p->submitted) {
        p->closing = true;
        pthread_cond_broadcast(&p->closed);
        if (drain_locked(p, true, false) == AUDIO_INVALID_PORT) {
            pthread_mutex_unlock(&p->lock);
            return AUDIO_INVALID_PORT;
        }
    }
    p->closed_main = !rl_orbis_is_ps5() && p->main_port && p->frames == 512 && p->channels == 2 &&
                     !p->floating && !p->submitted;
    close_locked(p);
    return 0;
}

static uint64_t output(audio_port *p, uint64_t data, bool batch)
{
    if (!data) {
        bool measured = !rl_orbis_is_ps5() && p->main_port && p->frames == 512 && p->channels == 2 && !p->floating;
        if (batch && !measured) {
            pthread_mutex_unlock(&p->lock);
            rl_orbis_stop("orbis-audioout", "sceAudioOutOutputs: unsupported null PCM drain");
        }
        return drain_locked(p, false, measured);
    }
    uint64_t interval = (UINT64_C(1000000000) * p->frames + AUDIO_RATE - 1) / AUDIO_RATE;
    union {
        float f32[MAX_FRAMES * 2];
        int16_t s16[MAX_FRAMES * 2];
    } input;
    int16_t pcm[MAX_FRAMES * 2];
    uint32_t samples = p->frames * p->channels;
    size_t bytes = samples * (p->floating ? sizeof input.f32[0] : sizeof input.s16[0]);
    if (!rl_orbis_guest_accessible(data, bytes, RL_VM_R) || !rl_orbis_read(data, &input, bytes))
        return AUDIO_INVALID_POINTER;
    uint64_t generation = p->generation;
    uint64_t now = rl_clock_ns();
    while (now < p->ready_ns) {
        uint64_t delay = p->ready_ns - now;
        pthread_mutex_unlock(&p->lock);
        rl_sleep_ns(delay);
        pthread_mutex_lock(&p->lock);
        if (!port_open(p) || p->generation != generation || p->closing)
            return AUDIO_INVALID_PORT;
        now = rl_clock_ns();
    }
    for (uint32_t i = 0; i < samples; i++) {
        double sample = p->floating ? (double)input.f32[i] * UNITY : input.s16[i];
        pcm[i] = pcm_sample(sample, p->volume[i % p->channels]);
        p->nonzero |= pcm[i] != 0;
    }
    uint64_t base = now - p->ready_ns >= interval ? now : p->ready_ns;
    p->ready_ns = base + interval;
    if (p->pad_speaker) {
        for (uint32_t i = p->frames; i-- > 0;)
            pcm[2 * i + 1] = pcm[2 * i] = pcm[i];
        if (p->out) {
            rl_audio_write(p->out, pcm, p->frames);
        } else if (!rl_pad_audio_write_direct(pcm, p->frames, AUDIO_RATE) && !p->dropped) {
            rl_log(RL_LOG_WARN, "orbis-audioout", "controller speaker unavailable; dropping its PCM");
            p->dropped = true;
        }
    } else {
        rl_audio_write(p->out, pcm, p->frames);
        if (!p->playing) {
            rl_audio_pause(p->out, false);
            p->playing = true;
        }
    }
    if (!p->pad_speaker && !rl_orbis_is_ps5() && (batch || !p->main_port || p->submitted))
        p->last_output_us = rl_orbis_elapsed_us();
    p->submitted += p->frames;
    return p->frames;
}

static bool measured_main(const audio_port *p)
{
    return p->main_port && p->frames == 512 && p->channels == 2 && !p->floating;
}

uint64_t h_sceAudioOutGetPortState(rl_orbis_call *k)
{
    const uint32_t handle = (uint32_t)k->a[0];
    const uint64_t addr = k->a[1];
    if (rl_orbis_is_ps5()) {
        const char *name = "sceAudioOutGetPortState";
        if (!rl_orbis_local_control(name))
            rl_orbis_stop_import_args(k->a, "orbis-import-abi", name, "import is not implemented without the exact local control");
        audio_port *p = atomic_load(&audio_initialized) ? lock_port(handle) : NULL;
        if (p) {
            const bool initial = p->main_port && p->frames == 512 && !p->floating && !p->submitted;
            const uint8_t prefix[3] = {0x81, 0, (uint8_t)p->channels};
            const uint8_t tail[12] = {255, 255, 5};
            pthread_mutex_unlock(&p->lock);
            if (initial && audio2_access(addr, 16, RL_VM_W) && rl_orbis_write(addr, prefix, sizeof prefix) &&
                rl_orbis_write(addr + 4, tail, sizeof tail)) {
                static atomic_bool warned;
                if (!atomic_exchange(&warned, true))
                    rl_log(RL_LOG_WARN, "orbis-assume", "%s: assuming success for the measured initial PS5 route", name);
                return 0;
            }
        }
    } else if (atomic_load(&audio_initialized)) {
        if (handle == UINT32_MAX && audio2_access(addr, 32, RL_VM_W))
            return AUDIO_INVALID_PORT;
        audio_port *p = lock_port(handle);
        if (p) {
            const bool supported = measured_main(p);
            pthread_mutex_unlock(&p->lock);
            if (supported && !addr)
                return AUDIO_INVALID_POINTER;
            static const uint8_t prefix[] = { 0x83, 0, 2 };
            static const uint8_t tail[12] = { 255, 255, 3 };
            if (supported && audio2_access(addr, 32, RL_VM_W) && rl_orbis_write(addr, prefix, sizeof prefix) &&
                rl_orbis_write(addr + 4, tail, sizeof tail))
                return 0;
        }
    }
    rl_orbis_stop("orbis-audioout", "sceAudioOutGetPortState: unmeasured port state or error");
}

uint64_t h_sceAudioOutGetSystemState(rl_orbis_call *k)
{
    if (!rl_orbis_is_ps5() && atomic_load(&audio_initialized)) {
        if (!k->a[0])
            return AUDIO_INVALID_POINTER;
        unsigned live = 0;
        bool supported = true;
        for (unsigned i = 1; i <= PORTS; ++i) {
            audio_port *p = lock_port(i);
            if (p) {
                ++live;
                supported = supported && measured_main(p) && !p->nonzero;
                pthread_mutex_unlock(&p->lock);
            }
        }
        const uint32_t silence = UINT32_C(0xc28c0000);
        if (supported && live == 1 && audio2_access(k->a[0], 32, RL_VM_W) &&
            rl_orbis_write(k->a[0], &silence, sizeof silence))
            return 0;
    }
    rl_orbis_stop("orbis-audioout", "sceAudioOutGetSystemState: unmeasured system state or error");
}

uint64_t h_sceAudioOutGetLastOutputTime(rl_orbis_call *k)
{
    uint32_t handle = (uint32_t)k->a[0];
    audio_port *p = lock_slot(handle);
    if (!p || !port_open(p) || p->closing) {
        bool closed = p && p->closed_main;
        if (p)
            pthread_mutex_unlock(&p->lock);
        if ((closed || handle == UINT32_MAX) && !rl_orbis_is_ps5() && rl_orbis_guest_accessible(k->a[1], 8, RL_VM_W))
            return closed ? UINT64_C(0x80260001) : AUDIO_INVALID_PORT;
        rl_orbis_stop("orbis-audioout", "sceAudioOutGetLastOutputTime: invalid or closing port");
    }
    bool pad = p->pad_speaker;
    uint64_t stamp = p->last_output_us;
    pthread_mutex_unlock(&p->lock);
    if (pad)
        rl_orbis_stop("orbis-audioout", "sceAudioOutGetLastOutputTime: port clock unavailable");
    if (!rl_orbis_guest_accessible(k->a[1], sizeof stamp, RL_VM_W) || !rl_orbis_write(k->a[1], &stamp, sizeof stamp))
        rl_orbis_stop("orbis-audioout", "sceAudioOutGetLastOutputTime: unwritable timestamp");
    return 0;
}

uint64_t h_sceAudioOutOutput(rl_orbis_call *k)
{
    audio_port *p = lock_port((uint32_t)k->a[0]);
    if (!p)
        return AUDIO_INVALID_PORT;
    uint64_t r = output(p, k->a[1], false);
    pthread_mutex_unlock(&p->lock);
    return r;
}

/** @brief Kyty 4733b7e1 (MIT), AudioOutOutputParam and AudioOutOutputs:
 * a 32-bit handle and an aligned PCM pointer, returning the lead port's grain.
 */
uint64_t h_sceAudioOutOutputs(rl_orbis_call *k)
{
    uint32_t count = (uint32_t)k->a[1];
    uint64_t descriptor[2];
    if (!count && !rl_orbis_is_ps5() && rl_orbis_guest_accessible(k->a[0], sizeof descriptor, RL_VM_R))
        return UINT64_C(0x80260005);
    if (count == 2 && !rl_orbis_is_ps5() && atomic_load(&audio_initialized)) {
        uint64_t pair[4];
        if (audio2_access(k->a[0], sizeof pair, RL_VM_R) && rl_orbis_read(k->a[0], pair, sizeof pair) &&
            (uint32_t)pair[2] == UINT32_MAX && audio2_access(pair[1], 2048, RL_VM_R) &&
            audio2_access(pair[3], 2048, RL_VM_R)) {
            audio_port *p = lock_port((uint32_t)pair[0]);
            if (p) {
                const bool supported = measured_main(p);
                pthread_mutex_unlock(&p->lock);
                if (supported)
                    return AUDIO_INVALID_PORT;
            }
        }
    }
    if (count != 1)
        rl_orbis_stop("orbis-audioout", "sceAudioOutOutputs: unsupported descriptor count");
    if (!rl_orbis_guest_accessible(k->a[0], sizeof descriptor, RL_VM_R) ||
        !rl_orbis_read(k->a[0], descriptor, sizeof descriptor))
        rl_orbis_stop("orbis-audioout", "sceAudioOutOutputs: unreadable descriptor");
    audio_port *p = lock_port((uint32_t)descriptor[0]);
    if (!p)
        rl_orbis_stop("orbis-audioout", "sceAudioOutOutputs: invalid or closing port");
    uint64_t result = output(p, descriptor[1], true);
    pthread_mutex_unlock(&p->lock);
    if (result == AUDIO_INVALID_POINTER || result == AUDIO_INVALID_PORT)
        rl_orbis_stop("orbis-audioout", "sceAudioOutOutputs: unreadable PCM or port closed during submit");
    return result;
}

uint64_t h_sceAudioOutSetMixLevelPadSpk(rl_orbis_call *k)
{
    (void)k;
    rl_orbis_stop("orbis-audioout", "sceAudioOutSetMixLevelPadSpk: volume ABI is not implemented");
}

uint64_t h_sceAudioOutSetVolume(rl_orbis_call *k)
{
    audio_port *p = lock_port((uint32_t)k->a[0]);
    if (!p)
        return AUDIO_INVALID_PORT;
    uint32_t flags = (uint32_t)k->a[1];
    int32_t volume[2] = { p->volume[0], p->volume[1] };
    uint64_t result = 0;
    for (uint32_t i = 0; i < p->channels; i++) {
        if (!(flags & (1u << i)))
            continue;
        uint64_t at = k->a[2] + i * sizeof volume[i];
        if (!k->a[2] || at < k->a[2] || !rl_orbis_guest_accessible(at, sizeof volume[i], RL_VM_R) ||
            !rl_orbis_read(at, &volume[i], sizeof volume[i])) {
            result = AUDIO_INVALID_POINTER;
            break;
        }
        if (volume[i] < 0 || volume[i] > UNITY)
            rl_orbis_stop("orbis-audioout", "unsupported sceAudioOutSetVolume gain %" PRId32, volume[i]);
    }
    if (!result)
        memcpy(p->volume, volume, sizeof volume);
    pthread_mutex_unlock(&p->lock);
    return result;
}
