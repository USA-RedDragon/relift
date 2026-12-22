#include "wiiu.h"

#include <relift/audio.h>

#include <limits.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>


enum { AX_VOICES = 96, AX_VOICE_BYTES = 0x58, AX_BASE = 0x01F05000, AX_OFFSETS = 0x34 };
_Static_assert(AX_BASE + AX_VOICES * AX_VOICE_BYTES <= 0x01F08000, "AX voices overlap the main thread");
enum { AX_FRAME_MS = 3, AX_32KHZ = 32000, AX_48KHZ = 48000, AX_MAX_FRAME = AX_48KHZ * AX_FRAME_MS / 1000 };
static const uint64_t frame_ns = AX_FRAME_MS * UINT64_C(1000000);
enum { AX_ADPCM = 0, AX_PCM16 = 10, AX_PCM8 = 25, AX_FP_ONE = 0x10000, AX_VOL_ONE = 0x8000 };

typedef struct ax_gain {
    uint16_t volume;
    int16_t delta;
} ax_gain;

typedef struct ax_offsets {
    uint32_t data, current, end, loop;
    uint16_t format;
    bool looping;
} ax_offsets;

typedef struct ax_voice {
    bool active, running, linear, sample_valid;
    ax_offsets off;
    uint32_t ratio, frac, loops;
    ax_gain env, mix[2][2];
    int16_t coeff[16], history[2], loop_history[2], sample;
} ax_voice;

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static ax_voice voices[AX_VOICES];
static rl_audio_out *out, *writing;
static bool close_after_write;
static uint64_t next_frame;
static uint32_t rate, frame_callback, generation;
static bool pumping;
static uint8_t device;
static bool silent;

static uint32_t arg(const rl_ctx *c, unsigned i) { return (uint32_t)c->r[i + 3]; }
static uint64_t ret(rl_ctx *c, uint32_t v) { c->r[3] = v; return c->lr; }
static uint32_t address(unsigned i) { return AX_BASE + i * AX_VOICE_BYTES; }
static ax_voice *voice(uint32_t at)
{
    if (at < AX_BASE || (at - AX_BASE) % AX_VOICE_BYTES)
        return NULL;
    uint32_t i = (at - AX_BASE) / AX_VOICE_BYTES;
    return i < AX_VOICES && voices[i].active ? &voices[i] : NULL;
}

static void st16(uint8_t *mem, uint32_t a, uint16_t v)
{
    v = __builtin_bswap16(v);
    memcpy(mem + a, &v, 2);
}

static int16_t clamp16(int64_t n)
{
    return n < INT16_MIN ? INT16_MIN : n > INT16_MAX ? INT16_MAX : (int16_t)n;
}

static uint64_t sample_byte(const ax_offsets *o, uint32_t offset)
{
    return (uint64_t)o->data + (o->format == AX_ADPCM ? offset / 2u : o->format == AX_PCM16 ? (uint64_t)offset * 2u : offset);
}

static bool valid_offsets(const ax_offsets *o)
{
    if (!o->data || o->current > o->end || (o->looping && o->loop > o->end))
        return false;
    if (o->format != AX_ADPCM && o->format != AX_PCM16 && o->format != AX_PCM8)
        return false;
    if (o->format == AX_ADPCM && ((o->current & 15u) < 2 || (o->end & 15u) < 2 ||
                                 (o->looping && (o->loop & 15u) < 2)))
        return false;
    uint32_t first = o->looping && o->loop < o->current ? o->loop : o->current;
    if (o->format == AX_ADPCM)
        first &= ~15u;
    uint64_t begin = sample_byte(o, first);
    uint64_t end = sample_byte(o, o->end) + (o->format == AX_PCM16 ? 2 : 1);
    return rl_wiiu_span(begin, end - begin, RL_VM_R);
}

static ax_offsets read_offsets(const uint8_t *mem, uint32_t at)
{
    return (ax_offsets){.format = rl_wiiu_ld16(mem, at), .looping = rl_wiiu_ld16(mem, at + 2) != 0,
                        .loop = rl_wiiu_ld32(mem, at + 4), .end = rl_wiiu_ld32(mem, at + 8),
                        .current = rl_wiiu_ld32(mem, at + 0xc), .data = rl_wiiu_ld32(mem, at + 0x10)};
}

static void store_offsets(uint8_t *mem, uint32_t at, const ax_offsets *o)
{
    st16(mem, at, o->format);
    st16(mem, at + 2, o->looping);
    rl_wiiu_st32(mem, at + 4, o->loop);
    rl_wiiu_st32(mem, at + 8, o->end);
    rl_wiiu_st32(mem, at + 0xc, o->current);
    rl_wiiu_st32(mem, at + 0x10, o->data);
}

static void advance(ax_voice *v)
{
    if (v->off.current == v->off.end) {
        if (!v->off.looping) {
            v->running = false;
            return;
        }
        v->off.current = v->off.loop;
        ++v->loops;
        memcpy(v->history, v->loop_history, sizeof v->history);
    } else {
        ++v->off.current;
        if (v->off.format == AX_ADPCM && (v->off.current & 15u) == 0)
            v->off.current += 2;
    }
    v->sample_valid = false;
}

static int16_t pcm_at(const uint8_t *mem, const ax_offsets *o, uint32_t at)
{
    uint32_t byte = (uint32_t)sample_byte(o, at);
    return o->format == AX_PCM16 ? (int16_t)rl_wiiu_ld16(mem, byte) : (int16_t)((int8_t)mem[byte] * 256);
}

static int16_t sample_at(ax_voice *v, const uint8_t *mem)
{
    const uint32_t at = v->off.current;
    if (v->off.format != AX_ADPCM)
        return pcm_at(mem, &v->off, at);
    if (v->sample_valid)
        return v->sample;
    uint8_t header = mem[sample_byte(&v->off, at & ~15u)];
    unsigned predictor = (header >> 4) & 7u;
    int32_t nibble = mem[sample_byte(&v->off, at)];
    nibble = at & 1 ? nibble & 15 : nibble >> 4;
    if (nibble >= 8)
        nibble -= 16;
    int64_t n = (int64_t)nibble * (1u << (header & 15u)) * 2048 + 1024;
    n += (int64_t)v->coeff[2 * predictor] * v->history[0] + (int64_t)v->coeff[2 * predictor + 1] * v->history[1];
    v->sample = clamp16(n >> 11);
    v->history[1] = v->history[0];
    v->history[0] = v->sample;
    v->sample_valid = true;
    return v->sample;
}

static int16_t render_sample(ax_voice *v, const uint8_t *mem)
{
    int32_t s = sample_at(v, mem);
    if (v->linear && v->frac && v->off.format != AX_ADPCM) {
        uint32_t at = v->off.current == v->off.end ? (v->off.looping ? v->off.loop : v->off.end) : v->off.current + 1;
        int32_t next = pcm_at(mem, &v->off, at);
        s += (int32_t)((next - s) * (int64_t)v->frac / AX_FP_ONE);
    }
    v->frac += v->ratio;
    while (v->running && v->frac >= AX_FP_ONE) {
        v->frac -= AX_FP_ONE;
        if (v->off.format == AX_ADPCM && !v->sample_valid)
            (void)sample_at(v, mem);
        advance(v);
    }
    return (int16_t)s;
}

static uint32_t gain_step(ax_gain *g)
{
    uint32_t value = g->volume;
    int32_t next = (int32_t)g->volume + g->delta;
    g->volume = next <= 0 ? 0 : next >= UINT16_MAX ? UINT16_MAX : (uint16_t)next;
    return value;
}

static unsigned mix_frame(uint8_t *mem, int16_t pcm[AX_MAX_FRAME][2])
{
    const unsigned count = rate * AX_FRAME_MS / 1000;
    int32_t acc[AX_MAX_FRAME][2] = {{0}};
    for (unsigned j = 0; j < AX_VOICES; ++j) {
        ax_voice *v = &voices[j];
        if (!v->running)
            continue;
        for (unsigned i = 0; i < count && v->running; ++i) {
            int32_t s = (int32_t)((int64_t)render_sample(v, mem) * gain_step(&v->env) / AX_VOL_ONE);
            for (unsigned ch = 0; ch < 2; ++ch)
                acc[i][ch] += (int32_t)((int64_t)s * gain_step(&v->mix[device][ch]) / AX_VOL_ONE);
        }
        rl_wiiu_st32(mem, address(j) + 4, v->running);
        rl_wiiu_st32(mem, address(j) + AX_OFFSETS + 0xc, v->off.current);
    }
    if (out)
        for (unsigned i = 0; i < count; ++i)
            for (unsigned ch = 0; ch < 2; ++ch)
                pcm[i][ch] = clamp16(acc[i][ch]);
    return count;
}

void rl_wiiu_ax_configure(const rl_wiiu_options *options)
{
    silent = options && options->no_audio;
    device = options && options->audio_gamepad;
}

int rl_wiiu_ax_pump(rl_ctx *c, uint8_t *mem)
{
    pthread_mutex_lock(&lock);
    if (pumping) {
        pthread_mutex_unlock(&lock);
        return RL_OK;
    }
    pumping = true;
    uint64_t now = rl_guest_clock_ns();
    int status = RL_OK;
    bool advanced = false;
    while (rate && now >= next_frame) {
        next_frame += frame_ns;
        advanced = true;
        uint32_t callback = frame_callback;
        uint32_t serial = generation;
        if (callback) {
            pthread_mutex_unlock(&lock);
            status = rl_wiiu_call_callback(c, mem, callback, NULL, 0, NULL);
            pthread_mutex_lock(&lock);
            if (status != RL_OK || serial != generation)
                break;
        }
        int16_t pcm[AX_MAX_FRAME][2];
        unsigned frames = mix_frame(mem, pcm);
        rl_audio_out *sink = out;
        if (sink) {

            writing = sink;
            pthread_mutex_unlock(&lock);
            rl_audio_write(sink, &pcm[0][0], frames);
            pthread_mutex_lock(&lock);
            writing = NULL;
            if (close_after_write) {
                close_after_write = false;
                pthread_mutex_unlock(&lock);
                rl_audio_close(sink);
                pthread_mutex_lock(&lock);
            }
            if (serial != generation)
                break;
        }
    }
    pumping = false;
    pthread_mutex_unlock(&lock);
    if (advanced)
        rl_wiiu_ax_deadline_changed();
    return status;
}

uint64_t rl_wiiu_ax_wait_ns(void)
{
    pthread_mutex_lock(&lock);
    uint64_t now = rl_guest_clock_ns();
    uint64_t wait = !rate || pumping ? UINT64_MAX : next_frame <= now ? 0 : next_frame - now;
    pthread_mutex_unlock(&lock);
    return wait;
}

void rl_wiiu_ax_shutdown(void)
{
    pthread_mutex_lock(&lock);
    rl_audio_out *sink = out;
    out = NULL;
    if (sink && sink == writing) {
        close_after_write = true;
        sink = NULL;
    }
    rate = 0;
    frame_callback = 0;
    ++generation;
    memset(voices, 0, sizeof voices);
    pthread_mutex_unlock(&lock);
    rl_audio_close(sink);
}

static uint64_t init(rl_ctx *c, uint8_t *mem, uint32_t hz)
{
    pthread_mutex_lock(&lock);
    bool started = !rate;
    if (started) {
        if (!silent) {
            out = rl_audio_open(hz, 2);
            if (!out) {
                pthread_mutex_unlock(&lock);
                return rl_guest_fatal(c, "wiiu", "AX cannot open the host audio stream");
            }
            rl_audio_pause(out, false);
        }
        rate = hz;
        next_frame = rl_guest_clock_ns() + frame_ns;
        memset(mem + AX_BASE, 0, AX_VOICES * AX_VOICE_BYTES);
    }
    pthread_mutex_unlock(&lock);
    if (started)
        rl_wiiu_ax_deadline_changed();
    return c->lr;
}

static uint64_t ax_init(rl_ctx *c, uint8_t *mem) { return init(c, mem, AX_32KHZ); }

static uint64_t ax_init_params(rl_ctx *c, uint8_t *mem)
{
    uint32_t at = arg(c, 0);
    if (!rl_wiiu_span(at, 0xc, RL_VM_R))
        return rl_guest_fatal(c, "wiiu", "AXInitWithParams has an invalid parameter block");
    uint32_t renderer = rl_wiiu_ld32(mem, at), pipeline = rl_wiiu_ld32(mem, at + 8);
    if (renderer > 1 || pipeline != 0)
        return rl_guest_fatal(c, "wiiu", "AXInitWithParams: unsupported renderer %u or pipeline %u", renderer, pipeline);
    return init(c, mem, renderer ? AX_48KHZ : AX_32KHZ);
}

static uint64_t ax_quit(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    rl_wiiu_ax_shutdown();
    return c->lr;
}

static uint64_t ax_acquire(rl_ctx *c, uint8_t *mem, bool extended)
{
    pthread_mutex_lock(&lock);
    uint32_t at = 0;
    for (unsigned i = 0; rate && i < AX_VOICES; ++i) {
        if (voices[i].active)
            continue;
        voices[i] = (ax_voice){.active = true, .ratio = AX_FP_ONE, .env = {.volume = AX_VOL_ONE}};
        at = address(i);
        memset(mem + at, 0, AX_VOICE_BYTES);
        rl_wiiu_st32(mem, at, i);
        rl_wiiu_st32(mem, at + 8, AX_VOL_ONE);
        rl_wiiu_st32(mem, at + 0x1c, arg(c, 0));
        rl_wiiu_st32(mem, at + (extended ? 0x48 : 0x20), arg(c, 1));
        rl_wiiu_st32(mem, at + 0x24, arg(c, 2));
        break;
    }
    pthread_mutex_unlock(&lock);
    return ret(c, at);
}
static uint64_t ax_acquire_base(rl_ctx *c, uint8_t *mem) { return ax_acquire(c, mem, false); }
static uint64_t ax_acquire_ex(rl_ctx *c, uint8_t *mem) { return ax_acquire(c, mem, true); }

static uint64_t ax_free(rl_ctx *c, uint8_t *mem)
{
    if (rl_wiiu_ax_pump(c, mem) != RL_OK)
        return RL_PENDING;
    pthread_mutex_lock(&lock);
    uint32_t at = arg(c, 0);
    ax_voice *v = voice(at);
    if (v) {
        memset(v, 0, sizeof *v);
        memset(mem + at, 0, AX_VOICE_BYTES);
    }
    pthread_mutex_unlock(&lock);
    return c->lr;
}

static uint64_t ax_state(rl_ctx *c, uint8_t *mem)
{
    if (rl_wiiu_ax_pump(c, mem) != RL_OK)
        return RL_PENDING;
    pthread_mutex_lock(&lock);
    uint32_t at = arg(c, 0), state = arg(c, 1);
    ax_voice *v = voice(at);
    bool ok = v && state <= 1 && (!state || valid_offsets(&v->off));
    if (ok) {
        v->running = state != 0;
        rl_wiiu_st32(mem, at + 4, state);
    }
    pthread_mutex_unlock(&lock);
    return ok ? c->lr : rl_guest_fatal(c, "wiiu", "AXSetVoiceState on an invalid voice or buffer");
}

static uint64_t ax_check_offsets(rl_ctx *c, uint8_t *mem)
{
    uint32_t at = arg(c, 0);
    if (!rl_wiiu_span(at, 0x14, RL_VM_R))
        return ret(c, 0);
    ax_offsets o = read_offsets(mem, at);
    return ret(c, valid_offsets(&o));
}

static uint64_t ax_set_offsets(rl_ctx *c, uint8_t *mem)
{
    if (rl_wiiu_ax_pump(c, mem) != RL_OK)
        return RL_PENDING;
    uint32_t at = arg(c, 0), src = arg(c, 1);
    if (!rl_wiiu_span(src, 0x14, RL_VM_R))
        return rl_guest_fatal(c, "wiiu", "AXSetVoiceOffsets has an invalid parameter block");
    ax_offsets o = read_offsets(mem, src);
    pthread_mutex_lock(&lock);
    ax_voice *v = voice(at);
    bool ok = v && valid_offsets(&o);
    if (ok) {
        v->off = o;
        v->frac = 0;
        v->sample_valid = false;
        store_offsets(mem, at + AX_OFFSETS, &o);
    }
    pthread_mutex_unlock(&lock);
    return ok ? c->lr : rl_guest_fatal(c, "wiiu", "AXSetVoiceOffsets specifies an unmapped or unsupported buffer");
}

static uint64_t ax_get_offsets(rl_ctx *c, uint8_t *mem)
{
    if (rl_wiiu_ax_pump(c, mem) != RL_OK)
        return RL_PENDING;
    uint32_t dst = arg(c, 1);
    if (!rl_wiiu_span(dst, 0x14, RL_VM_W))
        return rl_guest_fatal(c, "wiiu", "AXGetVoiceOffsets has an invalid output block");
    pthread_mutex_lock(&lock);
    ax_voice *v = voice(arg(c, 0));
    if (v)
        store_offsets(mem, dst, &v->off);
    pthread_mutex_unlock(&lock);
    return v ? c->lr : rl_guest_fatal(c, "wiiu", "AXGetVoiceOffsets has an invalid voice");
}

static uint64_t ax_device_mix(rl_ctx *c, uint8_t *mem)
{
    uint32_t type = arg(c, 1), id = arg(c, 2), mix = arg(c, 3);
    if (type > 1 || id != 0 || !rl_wiiu_span(mix, 0x20, RL_VM_R))
        return ret(c, (uint32_t)-1);
    if (rl_wiiu_ax_pump(c, mem) != RL_OK)
        return RL_PENDING;
    pthread_mutex_lock(&lock);
    ax_voice *v = voice(arg(c, 0));
    if (v)
        for (unsigned i = 0; i < 2; ++i)
            v->mix[type][i] = (ax_gain){rl_wiiu_ld16(mem, mix + 0x10 * i), (int16_t)rl_wiiu_ld16(mem, mix + 0x10 * i + 2)};
    pthread_mutex_unlock(&lock);
    return ret(c, v ? 0 : (uint32_t)-1);
}

static uint64_t ax_envelope(rl_ctx *c, uint8_t *mem, bool delta_only)
{
    uint32_t arg1 = arg(c, 1);
    if (!delta_only && !rl_wiiu_span(arg1, 4, RL_VM_R))
        return rl_guest_fatal(c, "wiiu", "AXSetVoiceVe has an invalid envelope block");
    if (rl_wiiu_ax_pump(c, mem) != RL_OK)
        return RL_PENDING;
    pthread_mutex_lock(&lock);
    ax_voice *v = voice(arg(c, 0));
    if (v) {
        if (delta_only)
            v->env.delta = (int16_t)arg1;
        else
            v->env = (ax_gain){rl_wiiu_ld16(mem, arg1), (int16_t)rl_wiiu_ld16(mem, arg1 + 2)};
    }
    pthread_mutex_unlock(&lock);
    return v ? c->lr : rl_guest_fatal(c, "wiiu", "invalid AX envelope voice");
}
static uint64_t ax_ve(rl_ctx *c, uint8_t *mem) { return ax_envelope(c, mem, false); }
static uint64_t ax_ve_delta(rl_ctx *c, uint8_t *mem) { return ax_envelope(c, mem, true); }

static uint64_t ax_adpcm(rl_ctx *c, uint8_t *mem, bool loop)
{
    uint32_t at = arg(c, 1);
    if (!rl_wiiu_span(at, loop ? 6 : 0x28, RL_VM_R))
        return rl_guest_fatal(c, "wiiu", "AX ADPCM has an invalid coefficients block");
    if (rl_wiiu_ax_pump(c, mem) != RL_OK)
        return RL_PENDING;
    pthread_mutex_lock(&lock);
    ax_voice *v = voice(arg(c, 0));
    if (v && loop) {
        for (unsigned i = 0; i < 2; ++i)
            v->loop_history[i] = (int16_t)rl_wiiu_ld16(mem, at + 2 + 2 * i);
    } else if (v) {
        for (unsigned i = 0; i < 16; ++i)
            v->coeff[i] = (int16_t)rl_wiiu_ld16(mem, at + 2 * i);
        for (unsigned i = 0; i < 2; ++i)
            v->history[i] = (int16_t)rl_wiiu_ld16(mem, at + 0x24 + 2 * i);
        v->sample_valid = false;
    }
    pthread_mutex_unlock(&lock);
    return v ? c->lr : rl_guest_fatal(c, "wiiu", "invalid AX ADPCM voice");
}
static uint64_t ax_adpcm_setup(rl_ctx *c, uint8_t *mem) { return ax_adpcm(c, mem, false); }
static uint64_t ax_adpcm_loop(rl_ctx *c, uint8_t *mem) { return ax_adpcm(c, mem, true); }

static uint64_t ax_ratio(rl_ctx *c, uint8_t *mem)
{
    double ratio;
    memcpy(&ratio, &c->f[1], sizeof ratio);
    if (!(ratio >= 0.0))
        return ret(c, (uint32_t)-1);
    if (ratio > 8.0)
        return ret(c, (uint32_t)-2);
    if (rl_wiiu_ax_pump(c, mem) != RL_OK)
        return RL_PENDING;
    pthread_mutex_lock(&lock);
    ax_voice *v = voice(arg(c, 0));
    if (v)
        v->ratio = (uint32_t)(ratio * AX_FP_ONE);
    pthread_mutex_unlock(&lock);
    return ret(c, v ? 0 : (uint32_t)-1);
}

static uint64_t ax_src_type(rl_ctx *c, uint8_t *mem)
{
    uint32_t type = arg(c, 1);
    if (type > 1)
        return rl_guest_fatal(c, "wiiu", "AX sample converter type %u is unsupported", type);
    if (rl_wiiu_ax_pump(c, mem) != RL_OK)
        return RL_PENDING;
    pthread_mutex_lock(&lock);
    ax_voice *v = voice(arg(c, 0));
    if (v)
        v->linear = type == 1;
    pthread_mutex_unlock(&lock);
    return v ? c->lr : rl_guest_fatal(c, "wiiu", "invalid AX converter voice");
}

typedef enum ax_query { INIT, RATE, FRAME, MAX, RUNNING, CURRENT, LOOPS } ax_query;
static uint64_t query(rl_ctx *c, uint8_t *mem, ax_query kind)
{
    if (rl_wiiu_ax_pump(c, mem) != RL_OK)
        return RL_PENDING;
    pthread_mutex_lock(&lock);
    uint32_t value = 0;
    ax_voice *v = voice(arg(c, 0));
    switch (kind) {
    case INIT: value = rate != 0; break;
    case RATE: value = rate; break;
    case FRAME: value = rate * AX_FRAME_MS / 1000; break;
    case MAX: value = rate ? AX_VOICES : 0; break;
    case RUNNING: value = v && v->running; break;
    case CURRENT: value = v ? v->off.current : 0; break;
    case LOOPS: value = v ? v->loops : 0; break;
    }
    pthread_mutex_unlock(&lock);
    return ret(c, value);
}
static uint64_t ax_is_init(rl_ctx *c, uint8_t *mem) { return query(c, mem, INIT); }
static uint64_t ax_rate(rl_ctx *c, uint8_t *mem) { return query(c, mem, RATE); }
static uint64_t ax_frame(rl_ctx *c, uint8_t *mem) { return query(c, mem, FRAME); }
static uint64_t ax_max(rl_ctx *c, uint8_t *mem) { return query(c, mem, MAX); }
static uint64_t ax_running(rl_ctx *c, uint8_t *mem) { return query(c, mem, RUNNING); }
static uint64_t ax_current(rl_ctx *c, uint8_t *mem) { return query(c, mem, CURRENT); }
static uint64_t ax_loops(rl_ctx *c, uint8_t *mem) { return query(c, mem, LOOPS); }

static uint64_t ax_register_frame(rl_ctx *c, uint8_t *mem)
{
    if (rl_wiiu_ax_pump(c, mem) != RL_OK)
        return RL_PENDING;
    uint32_t callback = arg(c, 0);
    if (callback && !rl_dispatch_find(callback))
        return rl_guest_fatal(c, "wiiu", "AX frame callback names an unlifted address");
    pthread_mutex_lock(&lock);
    uint32_t previous = frame_callback;
    frame_callback = callback;
    pthread_mutex_unlock(&lock);
    return ret(c, previous);
}

rl_fn rl_wiiu_ax_find(const char *name)
{
    static const struct { const char *name; rl_fn fn; } g_fns[] = {
        {"AXInit", ax_init}, {"AXInitWithParams", ax_init_params}, {"AXQuit", ax_quit}, {"AXIsInit", ax_is_init},
        {"AXGetInputSamplesPerSec", ax_rate}, {"AXGetInputSamplesPerFrame", ax_frame}, {"AXGetMaxVoices", ax_max},
        {"AXAcquireVoice", ax_acquire_base}, {"AXAcquireVoiceEx", ax_acquire_ex}, {"AXFreeVoice", ax_free},
        {"AXSetVoiceState", ax_state}, {"AXIsVoiceRunning", ax_running}, {"AXGetVoiceCurrentOffsetEx", ax_current},
        {"AXGetVoiceLoopCount", ax_loops}, {"AXCheckVoiceOffsets", ax_check_offsets}, {"AXSetVoiceOffsets", ax_set_offsets},
        {"AXGetVoiceOffsets", ax_get_offsets}, {"AXSetVoiceDeviceMix", ax_device_mix}, {"AXSetVoiceVe", ax_ve},
        {"AXSetVoiceVeDelta", ax_ve_delta}, {"AXSetVoiceAdpcm", ax_adpcm_setup}, {"AXSetVoiceAdpcmLoop", ax_adpcm_loop},
        {"AXSetVoiceSrcRatio", ax_ratio}, {"AXSetVoiceSrcType", ax_src_type},
        {"AXRegisterFrameCallback", ax_register_frame}, {"AXRegisterCallback", ax_register_frame},
    };
    for (size_t i = 0; i < sizeof g_fns / sizeof *g_fns; ++i)
        if (!strcmp(name, g_fns[i].name))
            return g_fns[i].fn;
    return NULL;
}
