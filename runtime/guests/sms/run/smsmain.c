/**
 * @file smsmain.c
 * @brief The program of a lifted Master System or Game Gear ROM: the window
 * or headless run, the scripted input, frame hashes, PNG and raw frame
 * dumps.
 */
#include <relift/finish.h>
#include "sms.h"
#include "crc32.h"
#include "png.h"
#include "wav.h"
#include "smsmain.h"
#include "msxkeys.h"

#include "audio.h"
#include "core.h"
#include "word_io.h"
#include "frame_pacing.h"
#include "number.h"

#include <relift/audio.h>
#include <relift/menu.h>
#include <relift/pacing.h>
#include <relift/ports.h>
#include <relift/post.h>
#include <relift/settings.h>
#include <relift/window.h>

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define AUDIO_CHUNK 1024u

typedef struct input_event {
    uint64_t frame;
    uint32_t mask;
    uint8_t keys[SMS_PPI_ROWS];
} input_event;

typedef struct press {
    uint64_t frame, hold;
    uint32_t bit;
    int key;
} press;

typedef struct host {
    const rl_sms_program *p;
    char save[RL_FILE_SAVE_PATH_CAP], legacy_save[RL_FILE_SAVE_PATH_CAP];
    uint64_t frames;
    uint64_t stop_frames;
    bool stats;
    rl_window *win;
    const char *png;
    const char *dump_ram;
    const char *png_dir;
    uint64_t png_every;
    const char *raw_dir;
    uint64_t raw_from, raw_to;
    FILE *frame_log;
    FILE *state_log;
    FILE *insn_log;
    FILE *ram_log;
    uint64_t insn_count;
    input_event *inputs;
    size_t input_count, input_cap;
    uint64_t input_end, input_frame;
    press *presses;
    size_t press_count, press_cap;
    bool cv;
    bool msx;
    uint8_t cur_keys[SMS_PPI_ROWS];
    rl_pacing_frame_clock frame_clock;
    bool quit;
    uint16_t px[SMS_VDP_W * SMS_VDP_H];
    uint8_t rgb[SMS_VDP_W * SMS_VDP_H * 3];
    uint32_t w, h;
    uint32_t last_crc;
    int code;
    bool audio;
    bool audio_ready;
    sms_audio mix;
    rl_audio_out *out;
    const char *wav;
    int16_t *wav_pcm;
    size_t wav_frames, wav_cap;
    uint64_t audio_frames;
    uint64_t audio_hash;
    int audio_peak;
} host;

static void audio_keep(host *H, const int16_t *pcm, size_t frames)
{
    for (size_t i = 0; i < frames * 2; i++) {
        uint16_t v = (uint16_t)pcm[i];
        H->audio_hash = (H->audio_hash ^ (v & 0xFFu)) * 0x100000001b3ull;
        H->audio_hash = (H->audio_hash ^ (v >> 8)) * 0x100000001b3ull;
        int a = pcm[i] < 0 ? -(int)pcm[i] : pcm[i];
        if (a > H->audio_peak)
            H->audio_peak = a;
    }
    H->audio_frames += frames;
    if (!H->wav)
        return;
    if (H->wav_frames + frames > H->wav_cap) {
        size_t cap = H->wav_cap ? H->wav_cap * 2 : 65536;
        while (cap < H->wav_frames + frames)
            cap *= 2;
        int16_t *n = realloc(H->wav_pcm, cap * 4);
        if (!n) {
            H->wav = NULL;
            return;
        }
        H->wav_pcm = n;
        H->wav_cap = cap;
    }
    memcpy(H->wav_pcm + H->wav_frames * 2, pcm, frames * 4);
    H->wav_frames += frames;
}

static void audio_drain(host *H, sms *m)
{
    if (!H->audio)
        return;
    if (!H->audio_ready) {
        sms_audio_init(&H->mix, m, SMS_AUDIO_RATE);
        H->audio_ready = true;
    }
    int16_t pcm[AUDIO_CHUNK * 2];
    size_t n;
    while ((n = sms_audio_take(&H->mix, m, m->cycles, pcm, AUDIO_CHUNK)) > 0) {
        audio_keep(H, pcm, n);
        if (H->out)
            rl_audio_write(H->out, pcm, (uint32_t)n);
    }
}

static bool wav_write(const host *H)
{
    return rl_wav_write(H->wav, SMS_AUDIO_RATE, 2, H->wav_pcm, H->wav_frames);
}

static uint32_t fnv32(const uint8_t *b, size_t n)
{
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; i++)
        h = (h ^ b[i]) * 16777619u;
    return h;
}

/** @brief The console's work RAM and its size: the MSX1's 64 KiB, the TMS consoles' 1 KiB, else 8 KiB. */
static const uint8_t *work_ram(const sms *m, size_t *n)
{
    if (m->system == SMS_SYSTEM_MSX1) {
        *n = sizeof m->msx.ram;
        return m->msx.ram;
    }
    *n = sms_system_tms(m->system) ? 0x400u : sizeof m->ram;
    return m->ram;
}

/** @brief Writes w by h RGB pixels as an RGB PNG. */
static bool write_png(const char *path, const uint8_t *rgb, uint32_t w, uint32_t h)
{
    return rl_png_write_rgb24(path, w, h, rgb, (size_t)w * 3);
}

static void to_rgb(host *H, const sms *m)
{
    for (uint32_t i = 0; i < H->w * H->h; i++)
        sms_rgb(m, H->px[i], H->rgb + 3 * i);
}

extern const rl_port_decl rl_sms_ports[];
extern const uint32_t rl_sms_ports_count;
extern const rl_port_decl rl_gg_ports[];
extern const uint32_t rl_gg_ports_count;
extern const rl_port_decl rl_sg1000_ports[];
extern const uint32_t rl_sg1000_ports_count;
extern const rl_port_decl rl_cv_ports[];
extern const uint32_t rl_cv_ports_count;
extern const rl_port_decl rl_msx1_ports[];
extern const uint32_t rl_msx1_ports_count;

static const char *const button_names[8] = {"up", "down", "left", "right", "1", "2", NULL, "reset"};

const char *sms_pad_control(sms_system system, const char *start, unsigned bit)
{
    if (system == SMS_SYSTEM_MSX1) {
        static const char *const stick[6] = {"up", "down", "left", "right", "a", "b"};
        if (bit < 6)
            return stick[bit];
        return bit >= 8 && bit < 14 ? stick[bit - 8u] : NULL;
    }
    if (system != SMS_SYSTEM_CV)
        return bit < 8 ? (bit == 6 ? start : button_names[bit]) : NULL;
    static const char *const names[20] = {"up", "down", "left", "right", "fire", "fire2", NULL, NULL, "k0", "k1",
                                          "k2", "k3", "k4", "k5", "k6", "k7", "k8", "k9", "kstar", "kpound"};
    return bit < 20 ? names[bit] : NULL;
}

const char *sms_pad_port(sms_system system, unsigned bit)
{
    return system == SMS_SYSTEM_MSX1 && bit >= 8 ? "p2" : "p1";
}

typedef struct pad {
    rl_control_ref ref[SMS_PAD_CONTROLS];
    bool resolved;
    const char *start;
    sms_system system;
    rl_control_ref key[SMS_MSX_KEY_COUNT];
    bool keys_resolved;
} pad;

static uint32_t read_pad(void *user)
{
    pad *p = user;
    if (!p->resolved) {
        p->resolved = true;
        for (unsigned i = 0; i < SMS_PAD_CONTROLS; i++) {
            const char *n = sms_pad_control(p->system, p->start, i);
            p->ref[i] = n ? rl_ports_find(sms_pad_port(p->system, i), n) : RL_PORT_NONE;
        }
    }
    uint32_t mask = 0;
    for (unsigned i = 0; i < SMS_PAD_CONTROLS; i++)
        if (p->ref[i] != RL_PORT_NONE && rl_ports_read(p->ref[i]) >= 0.5f)
            mask |= 1u << i;
    return mask;
}

static void read_keys(void *user, uint8_t rows[SMS_PPI_ROWS])
{
    pad *p = user;
    if (!p->keys_resolved) {
        p->keys_resolved = true;
        for (unsigned i = 0; i < SMS_MSX_KEY_COUNT; i++)
            p->key[i] = rl_ports_find("keyboard", sms_msx_key_id(i));
    }
    for (unsigned i = 0; i < SMS_MSX_KEY_COUNT; i++)
        if (p->key[i] != RL_PORT_NONE && rl_ports_read(p->key[i]) >= 0.5f)
            sms_msx_key_press(rows, i);
}

void sms_declare_controls(sms_system system)
{
    bool gg = system == SMS_SYSTEM_GG;
    if (system == SMS_SYSTEM_CV)
        rl_ports_declare(rl_cv_ports, rl_cv_ports_count);
    else if (system == SMS_SYSTEM_MSX1)
        rl_ports_declare(rl_msx1_ports, rl_msx1_ports_count);
    else if (sms_system_tms(system))
        rl_ports_declare(rl_sg1000_ports, rl_sg1000_ports_count);
    else
        rl_ports_declare(gg ? rl_gg_ports : rl_sms_ports, gg ? rl_gg_ports_count : rl_sms_ports_count);
    rl_menu_full_keyboard(system == SMS_SYSTEM_MSX1);
}

static int on_frame(void *user, sms *m, uint64_t frame)
{
    host *H = user;
    H->frames = frame + 1;
    rl_ports_script_frame(H->frames);
    audio_drain(H, m);
    sms_screen(m, &H->w, &H->h);
    sms_picture(m, H->px);
    size_t n = (size_t)H->w * H->h;
    const uint8_t *bytes = (const uint8_t *)H->px;
#if RL_HOST_BE
    for (size_t i = 0; i < n; ++i) {
        H->rgb[2 * i] = (uint8_t)H->px[i];
        H->rgb[2 * i + 1] = H->px[i] >> 8;
    }
    bytes = H->rgb;
#endif
    H->last_crc = rl_crc32(0, bytes, n * 2);
    if (H->frame_log)
        fprintf(H->frame_log, "%llu\t%08x\t%u\t%u\n", (unsigned long long)frame, H->last_crc, H->w, H->h);
    if (H->state_log) {
        uint8_t cram[64];
        for (unsigned i = 0; i < 32; i++) {
            cram[2 * i] = (uint8_t)m->vdp.cram[i];
            cram[2 * i + 1] = (uint8_t)(m->vdp.cram[i] >> 8);
        }
        bool sg = sms_system_tms(m->system);
        size_t ram_n;
        const uint8_t *ram = work_ram(m, &ram_n);
        fprintf(H->state_log, "%llu\t%08x\t%08x\t%08x\t%u\t%u\n", (unsigned long long)frame,
                fnv32(ram, ram_n), fnv32(sg ? m->tms.vram : m->vdp.vram, sizeof m->vdp.vram),
                fnv32(cram, sg ? 0 : sizeof cram), sg ? m->tms.vcounter : m->vdp.vcounter, sg ? 0u : m->vdp.hcounter);
    }
    if (H->raw_dir && frame >= H->raw_from && frame <= H->raw_to) {
        char path[4096];
        snprintf(path, sizeof path, "%s/f%06llu.bin", H->raw_dir, (unsigned long long)frame);
        FILE *f = fopen(path, "wb");
        if (f) {
            rl_write_le16(f, H->px, n);
            fclose(f);
        }
    }
    if (H->png_dir && H->frames % H->png_every == 0) {
        char path[4096];
        snprintf(path, sizeof path, "%s/frame%06llu.png", H->png_dir, (unsigned long long)H->frames);
        to_rgb(H, m);
        if (!write_png(path, H->rgb, H->w, H->h))
            rl_log(RL_LOG_WARN, "sms", "could not write %s", path);
    }
    if (H->win) {
        to_rgb(H, m);
        rl_window_present_rgb(H->win, H->rgb, H->w, H->h);
        if (H->out) {
            uint64_t wait_ns;
            while ((wait_ns = rl_pacing_audio_wait(__atomic_load_n(&H->quit, __ATOMIC_ACQUIRE), H->out,
                                                   SMS_AUDIO_RATE)))
                rl_sleep_ns(wait_ns);
        } else {
            uint64_t wait_ns = sms_frame_wait(&H->frame_clock, rl_clock_ns(), m);
            if (wait_ns)
                rl_sleep_ns(wait_ns);
        }
    }
    if (H->stop_frames && H->frames >= H->stop_frames) {
        to_rgb(H, m);
        size_t ram_n;
        const uint8_t *ram = work_ram(m, &ram_n);
        printf("frames %llu crc %08x ram %08x vram %08x\n", (unsigned long long)H->frames, H->last_crc,
               fnv32(ram, ram_n),
               fnv32(sms_system_tms(m->system) ? m->tms.vram : m->vdp.vram, sizeof m->vdp.vram));
        fflush(stdout);
        if (H->png && !write_png(H->png, H->rgb, H->w, H->h))
            fprintf(stderr, "relift-sms: could not write %s\n", H->png);
        if (H->dump_ram) {
            FILE *f = fopen(H->dump_ram, "wb");
            bool msx = m->system == SMS_SYSTEM_MSX1;
            size_t dump_n = msx ? ram_n : sizeof m->ram;
            if (!f || fwrite(msx ? ram : m->ram, 1, dump_n, f) != dump_n)
                fprintf(stderr, "relift-sms: could not write %s\n", H->dump_ram);
            if (f)
                fclose(f);
        }
        return 1;
    }
    return __atomic_load_n(&H->quit, __ATOMIC_ACQUIRE) ? 1 : 0;
}

static void on_window(void *user, rl_window *w, int event)
{
    (void)w;
    host *H = user;
    if (event == RL_WINDOW_CLOSE)
        __atomic_store_n(&H->quit, true, __ATOMIC_RELEASE);
}

static int run_body(void *arg)
{
    host *H = arg;
    const rl_window_backend *b = rl_window_backend_current();
    if (b && b->present_rgb) {
        uint32_t w = H->p->system == SMS_SYSTEM_GG ? 160 : 256, h = H->p->system == SMS_SYSTEM_GG ? 144 : 192;
        H->win = b->open(H->p->title && *H->p->title ? H->p->title : "relift", w * 3, h * 3);
    }
    if (H->audio && H->win) {
        H->out = rl_audio_open(SMS_AUDIO_RATE, 2);
        if (H->out)
            rl_audio_pause(H->out, false);
    }
    H->code = sms_run_saved(H->p, NULL, 0, on_frame, H, H->save[0] ? H->save : NULL,
                            H->legacy_save[0] ? H->legacy_save : NULL);
    rl_audio_close(H->out);
    H->out = NULL;
    if (H->win)
        b->close(H->win);
    if (H->stats) {
        const rl_sms_stats *s = rl_sms_stats_get();
        fprintf(stderr,
                "relift-sms: frames %llu, instructions %llu, irqs %llu, nmis %llu, calls %llu, redirects %llu, "
                "dispatches %llu, halts %llu\n",
                (unsigned long long)H->frames, (unsigned long long)s->insns, (unsigned long long)s->irqs,
                (unsigned long long)s->nmis, (unsigned long long)s->calls, (unsigned long long)s->redirects,
                (unsigned long long)s->dispatches, (unsigned long long)s->halts);
    }
    return H->code;
}

static const char *arg_value(int argc, char **argv, int *i)
{
    if (*i + 1 >= argc) {
        fprintf(stderr, "relift-sms: %s needs a value\n", argv[*i]);
        rl_finish_exit(2);
    }
    return argv[++*i];
}

static bool frame_arg(const char *option, const char *value, uint64_t *result)
{
    char error[160];
    if (!rl_number_u64(option, value, 10, 0, UINT64_MAX, result, error, sizeof error)) {
        fprintf(stderr, "relift-sms: %s\n", error);
        return false;
    }
    return true;
}

static uint32_t input_at(const host *H, uint64_t frame)
{
    size_t lo = 0, hi = H->input_count;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (H->inputs[mid].frame <= frame)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo ? H->inputs[lo - 1].mask : 0;
}

static bool input_set_keys(host *H, uint64_t frame, uint32_t mask, const uint8_t *keys)
{
    size_t lo = 0, hi = H->input_count;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (H->inputs[mid].frame < frame)
            lo = mid + 1;
        else
            hi = mid;
    }
    if (lo < H->input_count && H->inputs[lo].frame == frame) {
        H->inputs[lo].mask = mask;
        if (keys)
            memcpy(H->inputs[lo].keys, keys, SMS_PPI_ROWS);
        return true;
    }
    if (H->input_count == H->input_cap) {
        size_t cap = H->input_cap ? H->input_cap * 2 : 16;
        if (cap < H->input_cap || cap > SIZE_MAX / sizeof *H->inputs)
            return false;
        input_event *events = realloc(H->inputs, cap * sizeof *events);
        if (!events)
            return false;
        H->inputs = events;
        H->input_cap = cap;
    }
    memmove(H->inputs + lo + 1, H->inputs + lo, (H->input_count - lo) * sizeof *H->inputs);
    H->inputs[lo] = (input_event){.frame = frame, .mask = mask};
    if (keys)
        memcpy(H->inputs[lo].keys, keys, SMS_PPI_ROWS);
    H->input_count++;
    return true;
}

static bool input_set(host *H, uint64_t frame, uint32_t mask)
{
    return input_set_keys(H, frame, mask, NULL);
}

static const uint8_t *input_keys_at(const host *H, uint64_t frame)
{
    static const uint8_t none[SMS_PPI_ROWS];
    size_t lo = 0, hi = H->input_count;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (H->inputs[mid].frame <= frame)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo ? H->inputs[lo - 1].keys : none;
}

static void read_script_keys(void *user, uint8_t rows[SMS_PPI_ROWS])
{
    memcpy(rows, ((host *)user)->cur_keys, SMS_PPI_ROWS);
}

static uint32_t read_script(void *user)
{
    host *H = user;
    uint32_t value = input_at(H, H->input_frame);
    memcpy(H->cur_keys, input_keys_at(H, H->input_frame), SMS_PPI_ROWS);
    if (H->input_frame != UINT64_MAX)
        H->input_frame++;
    return value;
}

static int input_line(FILE *f, char **line, size_t *cap, size_t *length)
{
    size_t len = 0;
    int ch;
    while ((ch = fgetc(f)) != EOF) {
        if (len >= *cap - (*cap != 0)) {
            size_t next = *cap ? *cap * 2 : 256;
            if (next < *cap) {
                errno = ENOMEM;
                return -1;
            }
            char *p = realloc(*line, next);
            if (!p)
                return -1;
            *line = p;
            *cap = next;
        }
        (*line)[len++] = (char)ch;
        if (ch == '\n')
            break;
    }
    if (ferror(f))
        return -1;
    if (!len)
        return 0;
    (*line)[len] = 0;
    *length = len;
    return 1;
}

static const struct {
    const char *name;
    uint32_t bit;
} cv_buttons[] = {
    {"up", SMS_BUTTON_UP},          {"down", SMS_BUTTON_DOWN},        {"left", SMS_BUTTON_LEFT},
    {"right", SMS_BUTTON_RIGHT},    {"fire", SMS_CV_FIRE_LEFT},       {"a", SMS_CV_FIRE_LEFT},
    {"fire2", SMS_CV_FIRE_RIGHT},   {"b", SMS_CV_FIRE_RIGHT},         {"k0", SMS_CV_KEY_0},
    {"k1", SMS_CV_KEY_1},           {"k2", SMS_CV_KEY_2},             {"k3", SMS_CV_KEY_3},
    {"k4", SMS_CV_KEY_4},           {"k5", SMS_CV_KEY_5},             {"k6", SMS_CV_KEY_6},
    {"k7", SMS_CV_KEY_7},           {"k8", SMS_CV_KEY_8},             {"k9", SMS_CV_KEY_9},
    {"kstar", SMS_CV_KEY_STAR},     {"kpound", SMS_CV_KEY_POUND},     {"p2.up", SMS_CV_P2_UP},
    {"p2.down", SMS_CV_P2_DOWN},    {"p2.left", SMS_CV_P2_LEFT},      {"p2.right", SMS_CV_P2_RIGHT},
    {"p2.fire", SMS_CV_P2_FIRE_LEFT}, {"p2.a", SMS_CV_P2_FIRE_LEFT},  {"p2.fire2", SMS_CV_P2_FIRE_RIGHT},
    {"p2.b", SMS_CV_P2_FIRE_RIGHT},
};

static bool press_add(host *H, uint64_t frame, uint64_t hold, uint32_t bit, int key)
{
    if (H->press_count == H->press_cap) {
        size_t cap = H->press_cap ? H->press_cap * 2 : 16;
        if (cap < H->press_cap || cap > SIZE_MAX / sizeof *H->presses)
            return false;
        press *grown = realloc(H->presses, cap * sizeof *grown);
        if (!grown)
            return false;
        H->presses = grown;
        H->press_cap = cap;
    }
    H->presses[H->press_count++] = (press){.frame = frame, .hold = hold, .bit = bit, .key = key};
    return true;
}

/**
 * @brief Reads the rest of a ColecoVision script line after its frame: a button name and an optional hold in frames
 * (the ares oracle's form), when the line has a name that is not a hex mask or a hold. Returns 1 for a named
 * press, 0 for a hex mask line, -1 for an error.
 */
static int input_named(const host *H, const char *path, size_t line_number, const char *rest, uint64_t *hold, uint32_t *bit,
                       int *key)
{
    const char *word = rest, *end = rest;
    while (*end && !isspace((unsigned char)*end) && *end != '#')
        end++;
    size_t length = (size_t)(end - word);
    const char *after = end;
    while (isspace((unsigned char)*after))
        after++;
    bool hexword = length > 0;
    for (size_t i = 0; i < length; i++)
        hexword = hexword && (isxdigit((unsigned char)word[i]) || (i == 0 && (word[i] == '+' || word[i] == '-')));
    if (hexword && (!*after || *after == '#'))
        return 0;
    char name[16];
    *key = -1;
    if (length == 0 || length >= sizeof name) {
        fprintf(stderr, "relift-sms: %s:%zu: unknown button\n", path, line_number);
        return -1;
    }
    for (size_t i = 0; i < length; i++)
        name[i] = (char)tolower((unsigned char)word[i]);
    name[length] = 0;
    *bit = 0;
    if (H->msx) {
        const char *base = name;
        unsigned shift = 0;
        if (!strncmp(base, "p1.", 3))
            base += 3;
        else if (!strncmp(base, "p2.", 3)) {
            base += 3;
            shift = SMS_MSX_PORT2_SHIFT;
        }
        if (!strncmp(name, "k:", 2)) {
            *key = sms_msx_key_find(name + 2);
        } else {
            static const struct {
                const char *name;
                uint32_t bit;
            } stick[] = {{"up", SMS_BUTTON_UP},   {"down", SMS_BUTTON_DOWN}, {"left", SMS_BUTTON_LEFT},
                         {"right", SMS_BUTTON_RIGHT}, {"fire", SMS_BUTTON_1}, {"a", SMS_BUTTON_1},
                         {"fire2", SMS_BUTTON_2}, {"b", SMS_BUTTON_2}};
            for (size_t i = 0; i < sizeof stick / sizeof stick[0]; i++)
                if (!strcmp(base, stick[i].name))
                    *bit = stick[i].bit << shift;
        }
        if (*key < 0 && !*bit) {
            fprintf(stderr, "relift-sms: %s:%zu: unknown button %s\n", path, line_number, name);
            return -1;
        }
    } else {
        for (size_t i = 0; i < sizeof cv_buttons / sizeof cv_buttons[0]; i++)
            if (!strcmp(name, cv_buttons[i].name))
                *bit = cv_buttons[i].bit;
    }
    if (!*bit && *key < 0) {
        fprintf(stderr, "relift-sms: %s:%zu: unknown button %s\n", path, line_number, name);
        return -1;
    }
    *hold = 4;
    if (*after && *after != '#') {
        char *stop;
        errno = 0;
        unsigned long long value = strtoull(after, &stop, 10);
        while (isspace((unsigned char)*stop))
            stop++;
        if (!isdigit((unsigned char)*after) || errno == ERANGE || value == 0 || (*stop && *stop != '#')) {
            fprintf(stderr, "relift-sms: %s:%zu: invalid hold\n", path, line_number);
            return -1;
        }
        *hold = value;
    }
    return 1;
}

/** @brief Turns the named presses into events: from each frame where a press starts or ends, the union of the presses held. */
static bool presses_apply(host *H)
{
    for (size_t i = 0; i < H->press_count; i++) {
        uint64_t edges[2] = {H->presses[i].frame, H->presses[i].frame + H->presses[i].hold};
        for (unsigned e = 0; e < 2; e++) {
            uint32_t mask = 0;
            uint8_t keys[SMS_PPI_ROWS] = {0};
            for (size_t j = 0; j < H->press_count; j++) {
                const press *q = &H->presses[j];
                if (edges[e] >= q->frame && edges[e] - q->frame < q->hold) {
                    mask |= q->bit;
                    if (q->key >= 0)
                        sms_msx_key_press(keys, (unsigned)q->key);
                }
            }
            if (!input_set_keys(H, edges[e], mask, keys))
                return false;
            if (edges[e] > H->input_end)
                H->input_end = edges[e];
        }
    }
    return true;
}

/** @brief Reads an input script: lines of a frame number and a hex mask; frames with no line keep the mask before. A ColecoVision script may instead have lines of a frame, a button name and a hold in frames. */
static int read_inputs(host *H, const char *path)
{
    FILE *f = fopen(path, "r");
    if (!f)
        return -1;
    char *line = NULL;
    size_t cap = 0, line_number = 0, length = 0;
    int result;
    while ((result = input_line(f, &line, &cap, &length)) > 0) {
        line_number++;
        if (memchr(line, 0, length)) {
            fprintf(stderr, "relift-sms: %s:%zu: invalid NUL in input\n", path, line_number);
            free(line);
            fclose(f);
            return -1;
        }
        char *start = line, *end;
        while (isspace((unsigned char)*start))
            start++;
        if (!*start || *start == '#')
            continue;
        if (!isdigit((unsigned char)*start) && !(*start == '+' && isdigit((unsigned char)start[1]))) {
            fprintf(stderr, "relift-sms: %s:%zu: invalid input frame\n", path, line_number);
            free(line);
            fclose(f);
            return -1;
        }
        errno = 0;
        unsigned long long frame = strtoull(start, &end, 10);
        if (errno == ERANGE || frame > UINT64_MAX) {
            fprintf(stderr, "relift-sms: %s:%zu: input frame exceeds limit 18446744073709551615\n", path, line_number);
            free(line);
            fclose(f);
            return -1;
        }
        while (isspace((unsigned char)*end))
            end++;
        if (H->cv || H->msx) {
            uint64_t named_hold = 0;
            uint32_t named_bit = 0;
            int named_key = -1;
            int named = input_named(H, path, line_number, end, &named_hold, &named_bit, &named_key);
            if (named < 0) {
                free(line);
                fclose(f);
                return -1;
            }
            if (named > 0) {
                if (!press_add(H, frame, named_hold, named_bit, named_key)) {
                    free(line);
                    fclose(f);
                    return -1;
                }
                continue;
            }
        }
        bool negative = *end == '-';
        if (*end == '+' || *end == '-')
            end++;
        char *digits = end, *mask_end;
        errno = 0;
        unsigned long long value = strtoull(digits, &mask_end, 16);
        bool invalid = !isxdigit((unsigned char)*digits) || mask_end == digits || errno == ERANGE || value > UINT_MAX ||
                       (digits[0] == '0' && (digits[1] == 'x' || digits[1] == 'X') &&
                        !isxdigit((unsigned char)digits[2]));
        while (isspace((unsigned char)*mask_end))
            mask_end++;
        if (invalid || (*mask_end && *mask_end != '#')) {
            fprintf(stderr, "relift-sms: %s:%zu: invalid input mask\n", path, line_number);
            free(line);
            fclose(f);
            return -1;
        }
        unsigned mask = negative ? 0u - (unsigned)value : (unsigned)value;
        bool restore = H->input_count && frame < H->input_end;
        uint32_t next = restore ? input_at(H, frame + 1) : 0;
        if (!H->cv)
            mask = (uint8_t)mask;
        if (!input_set(H, frame, mask) || (restore && !input_set(H, frame + 1, next))) {
            free(line);
            fclose(f);
            return -1;
        }
        if (frame > H->input_end)
            H->input_end = frame;
    }
    if (result >= 0 && H->press_count) {
        bool mixed = H->input_count != 0;
        if (mixed || !presses_apply(H)) {
            if (mixed)
                fprintf(stderr, "relift-sms: %s: named buttons and hex masks cannot share a script\n", path);
            free(line);
            fclose(f);
            return -1;
        }
    }
    if (result < 0)
        fprintf(stderr, "relift-sms: %s:%zu: input read error: %s\n", path, line_number + 1, strerror(errno));
    free(line);
    fclose(f);
    return result < 0 ? -1 : 0;
}

int rl_sms_main(const rl_sms_program *p, int argc, char **argv)
{
    static host H;
    memset(&H, 0, sizeof H);
    H.p = p;
    H.cv = p->system == SMS_SYSTEM_CV;
    H.msx = p->system == SMS_SYSTEM_MSX1;
    H.audio = true;
    H.audio_hash = 0xcbf29ce484222325ull;
    bool headless = false, no_save = false;
    const char *log = NULL, *state_log = NULL, *ram_log = NULL, *insn_log = NULL, *save = NULL;
#if defined(_WIN32)
    char save_arg[RL_FILE_SAVE_PATH_CAP];
#endif
    char id[64];
    if (rl_sms_game_id(p->system, p->rom, p->rom_len, id, sizeof id)) {
        /* The save namespace changes, but existing per-game settings (including
         * save.dir) still live under the original id. */
        char settings_id[64];
        if (rl_sms_game_id(SMS_SYSTEM_MS, p->rom, p->rom_len, settings_id, sizeof settings_id))
            rl_settings_set_game(settings_id);
    } else {
        uint64_t hash = 0xcbf29ce484222325ull;
        for (size_t i = 0; i < p->rom_len; i++)
            hash = (hash ^ p->rom[i]) * 0x100000001b3ull;
        snprintf(id, sizeof id, "%s-%016llx",
                 p->system == SMS_SYSTEM_GG    ? "gg" :
                 p->system == SMS_SYSTEM_CV    ? "cv" :
                 p->system == SMS_SYSTEM_MSX1 ? "msx" :
                                                 "sms",
                 (unsigned long long)hash);
    }
    rl_settings_args(argc, argv);
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "--headless"))
            headless = true;
        else if (!strcmp(a, "--frames") || !strcmp(a, "--png-every") || !strcmp(a, "--raw-from") ||
                 !strcmp(a, "--raw-to")) {
            uint64_t *target = !strcmp(a, "--frames") ? &H.stop_frames :
                               !strcmp(a, "--png-every") ? &H.png_every :
                               !strcmp(a, "--raw-from") ? &H.raw_from : &H.raw_to;
            const char *value = arg_value(argc, argv, &i);
            if (!frame_arg(a, value, target)) {
                free(H.inputs);
                free(H.presses);
                return 2;
            }
        } else if (!strcmp(a, "--input")) {
            const char *path = arg_value(argc, argv, &i);
            if (read_inputs(&H, path) != 0) {
                fprintf(stderr, "relift-sms: cannot read %s\n", path);
                free(H.inputs);
                free(H.presses);
                return 2;
            }
        } else if (!strcmp(a, "--frame-log"))
            log = arg_value(argc, argv, &i);
        else if (!strcmp(a, "--state-log"))
            state_log = arg_value(argc, argv, &i);
        else if (!strcmp(a, "--ram-log"))
            ram_log = arg_value(argc, argv, &i);
        else if (!strcmp(a, "--insn-log"))
            insn_log = arg_value(argc, argv, &i);
        else if (!strcmp(a, "--insn-count")) {
            const char *value = arg_value(argc, argv, &i);
            if (!frame_arg(a, value, &H.insn_count)) {
                free(H.inputs);
                free(H.presses);
                return 2;
            }
        } else if (!strcmp(a, "--png"))
            H.png = arg_value(argc, argv, &i);
        else if (!strcmp(a, "--dump-ram"))
            H.dump_ram = arg_value(argc, argv, &i);
        else if (!strcmp(a, "--png-dir"))
            H.png_dir = arg_value(argc, argv, &i);
        else if (!strcmp(a, "--raw-dir"))
            H.raw_dir = arg_value(argc, argv, &i);
        else if (!strcmp(a, "--wav"))
            H.wav = arg_value(argc, argv, &i);
        else if (!strcmp(a, "--save")) {
            save = arg_value(argc, argv, &i);
#if defined(_WIN32)
            if (!rl_file_save_cli_path(save_arg, sizeof save_arg, save))
                return 2;
            save = save_arg;
#endif
        } else if (!strcmp(a, "--no-save"))
            no_save = true;
        else if (!strcmp(a, "--no-audio"))
            H.audio = false;
        else if (!strcmp(a, "--stats"))
            H.stats = true;
        else if (!strncmp(a, "--relift-", 9))
            i += strchr(a, '=') ? 0 : 1;
        else {
            fprintf(stderr, "relift-sms: unknown option %s\n", a);
            return 2;
        }
    }
    if (!no_save) {
        if (save) {
            if (strlen(save) >= sizeof H.save) {
                fprintf(stderr, "relift-sms: save path is too long\n");
                return 2;
            }
            strcpy(H.save, save);
        } else if (!rl_file_save_path(H.save, sizeof H.save, id, ".sav")) {
            H.save[0] = 0;
        } else if (p->system == SMS_SYSTEM_GG && sms_legacy_gg_id(p->rom, p->rom_len, id, sizeof id) &&
                   !rl_file_save_path(H.legacy_save, sizeof H.legacy_save, id, ".sav")) {
            H.legacy_save[0] = 0;
        }
    }
    if (H.png_dir && !H.png_every)
        H.png_every = 1;
    const char *paths[] = {log, state_log, ram_log, insn_log};
    FILE **files[] = {&H.frame_log, &H.state_log, &H.ram_log, &H.insn_log};
    for (size_t i = 0; i < sizeof paths / sizeof *paths; i++) {
        if (paths[i] && !(*files[i] = fopen(paths[i], "w"))) {
            fprintf(stderr, "relift-sms: cannot write %s\n", paths[i]);
            for (size_t j = 0; j < i; j++)
                if (*files[j])
                    fclose(*files[j]);
            free(H.inputs);
            free(H.presses);
            return 2;
        }
    }
    static pad P;
    bool gg = p->system == SMS_SYSTEM_GG;
    P.start = gg ? "start" : "pause";
    P.system = p->system;
    sms_declare_controls(p->system);
    if (H.input_count) {
        rl_sms_input(read_script, &H);
        rl_sms_keys(H.msx ? read_script_keys : NULL, &H);
    } else {
        rl_sms_input(read_pad, &P);
        rl_sms_keys(H.msx ? read_keys : NULL, &P);
    }
    if (H.insn_log)
        rl_sms_trace(H.insn_log, H.insn_count ? H.insn_count : UINT64_MAX);
    if (H.ram_log)
        rl_sms_ram_log(H.ram_log);
    if (headless)
        rl_settings_set("video", "headless");
    rl_window_set_events(on_window, &H);
    rl_post_set_pixel_art(true);
    int r = rl_window_main(run_body, &H);
    rl_post_set_pixel_art(false);
    rl_window_set_events(NULL, NULL);
    if (H.audio && (H.wav || H.stop_frames))
        printf("audio frames %llu peak %d hash %016llx\n", (unsigned long long)H.audio_frames, H.audio_peak,
               (unsigned long long)H.audio_hash);
    if (H.wav && !wav_write(&H)) {
        fprintf(stderr, "relift-sms: could not write %s\n", H.wav);
        r = r ? r : 1;
    }
    free(H.wav_pcm);
    if (H.frame_log)
        fclose(H.frame_log);
    if (H.state_log)
        fclose(H.state_log);
    if (H.insn_log)
        fclose(H.insn_log);
    if (H.ram_log)
        fclose(H.ram_log);
    free(H.inputs);
    free(H.presses);
    return r;
}