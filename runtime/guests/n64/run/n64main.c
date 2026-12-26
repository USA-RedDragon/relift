/**
 * @file n64main.c
 * @brief The program of a lifted Nintendo 64 ROM: the machine, the CPU, the
 * window or headless run, framebuffer hashes and PNG dumps.
 */
#define _POSIX_C_SOURCE 200809L
#include <relift/finish.h>
#include "n64.h"
#include "png.h"
#include "wav.h"
#include "n64main.h"

#include "cpu.h"

#include "hostlib.h"

#include <relift/audio.h>
#include "frame_pacing.h"
#include <relift/frame.h>
#include <relift/menu.h>
#include <relift/ports.h>
#include <relift/post.h>
#include <relift/settings.h>
#include <relift/window.h>

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define AUDIO_CHUNK 2048u
#define MAX_W 640u
#define MAX_H 576u
#define SWAP_MAX 32u
#define SWAP_DELAY (RL_N64_HZ / 2u)

typedef struct host {
    const rl_n64_program *p;
    rl_n64 *machine;
    rl_n64_run run;
    uint32_t frames;
    uint32_t stop_frames;
    bool stop;
    bool stats;
    bool quit;
    rl_window *win;
    const char *png;
    const char *raw_png;
    const char *shown_png;
    const char *png_dir;
    uint32_t png_every;
    const char *dump;
    rl_pacing_frame_clock frame_clock;
    uint64_t last_cycles;
    bool audio;
    rl_audio_out *out;
    const char *wav;
    int16_t *wav_pcm;
    size_t wav_frames;
    size_t wav_cap;
    uint64_t audio_hash;
    uint64_t audio_frames;
    int audio_peak;
    uint8_t *rgb;
    size_t cap;
    uint32_t w, h;
    bool have;
    bool framed;
    char save[RL_FILE_SAVE_PATH_CAP];
    char disk_save[RL_FILE_SAVE_PATH_CAP];
    uint8_t *disk;
    _Atomic uint32_t disk_index;
    uint32_t swap_count;
    uint32_t swap_next;
    struct {
        uint32_t frame;
        uint32_t to;
    } swaps[SWAP_MAX];
    void *rdp;
} host;

static uint64_t now_ns(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}

static uint64_t fnv(uint64_t h, const uint8_t *b, size_t n)
{
    for (size_t i = 0; i < n; i++)
        h = (h ^ b[i]) * 0x100000001B3ull;
    return h;
}

/** @brief Writes w by h RGB pixels as an RGB PNG. */
static bool write_png(const char *path, const uint8_t *rgb, uint32_t w, uint32_t h)
{
    return rl_png_write_rgb24(path, w, h, rgb, (size_t)w * 3);
}

static void audio_keep(host *H, const int16_t *pcm, size_t frames)
{
    for (size_t i = 0; i < frames * 2u; i++) {
        uint16_t v = (uint16_t)pcm[i];
        H->audio_hash = (H->audio_hash ^ (v & 0xFFu)) * 0x100000001B3ull;
        H->audio_hash = (H->audio_hash ^ (v >> 8)) * 0x100000001B3ull;
        int a = pcm[i] < 0 ? -pcm[i] : pcm[i];
        if (a > H->audio_peak)
            H->audio_peak = a;
    }
    H->audio_frames += frames;
    if (!H->wav)
        return;
    if (H->wav_frames + frames > H->wav_cap) {
        size_t cap = H->wav_cap ? H->wav_cap * 2u : 65536u;
        while (cap < H->wav_frames + frames)
            cap *= 2u;
        int16_t *n = realloc(H->wav_pcm, cap * 4u);
        if (!n) {
            H->wav = NULL;
            return;
        }
        H->wav_pcm = n;
        H->wav_cap = cap;
    }
    memcpy(H->wav_pcm + H->wav_frames * 2u, pcm, frames * 4u);
    H->wav_frames += frames;
}

/** @brief Hands the audio the machine made since the last call to the output, the hash and the capture. */
static void audio_drain(host *H)
{
    int16_t pcm[AUDIO_CHUNK * 2u];
    size_t n;
    while ((n = rl_n64_audio_take(H->run.m, pcm, AUDIO_CHUNK)) > 0) {
        audio_keep(H, pcm, n);
        if (H->out)
            rl_audio_write(H->out, pcm, (uint32_t)n);
    }
}

static bool wav_write(const host *H)
{
    return rl_wav_write(H->wav, RL_N64_AUDIO_RATE, 2, H->wav_pcm, H->wav_frames);
}

/** @brief Takes the picture VI outputs now, growing the picture buffer to its size. */
static void scan(host *H)
{
    H->have = rl_n64_scanout(H->run.m, H->rgb, H->cap, &H->w, &H->h);
    size_t need = (size_t)H->w * H->h;
    if (H->have || need <= H->cap)
        return;
    uint8_t *grown = realloc(H->rgb, need * 3u);
    if (!grown)
        return;
    H->rgb = grown;
    H->cap = need;
    H->have = rl_n64_scanout(H->run.m, H->rgb, H->cap, &H->w, &H->h);
}

/** @brief The picture of the last frame: the one the frame hook took, else the picture now. */
static void last_picture(host *H)
{
    if (!H->framed)
        scan(H);
}

static uint64_t host_seconds(void) { return (uint64_t)time(NULL); }

static void save_now(host *H)
{
    if (H->save[0] && rl_n64_save_write(H->run.m, H->save) < 0)
        rl_log(RL_LOG_WARN, "n64", "could not write the save %s", H->save);
    if (H->disk && H->disk_save[0] && !rl_n64_dd_swapping(H->run.m) && rl_n64_dd_dirty(H->run.m) &&
        rl_n64_dd_save_write(H->run.m, H->disk_save, host_seconds()) < 0)
        rl_log(RL_LOG_WARN, "n64", "could not write the disk save %s", H->disk_save);
}

/** @brief Reads the disk the program names into a physical image the drive keeps; NULL with a warning when it cannot. */
static uint8_t *disk_load(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) {
        rl_log(RL_LOG_ERROR, "n64", "cannot open the disk %s", path);
        return NULL;
    }
    uint8_t *d = malloc(RL_N64_DD_DISK_SIZE + 1u);
    size_t n = d ? fread(d, 1, RL_N64_DD_DISK_SIZE + 1u, f) : 0;
    fclose(f);
    if (n != RL_N64_DD_DISK_SIZE) {
        rl_log(RL_LOG_ERROR, "n64", "the disk %s is not a physical 64DD image (relift import writes one)", path);
        free(d);
        return NULL;
    }
    return d;
}

static void disk_name(host *H, uint32_t index)
{
    H->disk_save[0] = 0;
    if (!H->save[0])
        return;
    char first[RL_FILE_SAVE_PATH_CAP];
    snprintf(first, sizeof first, "%s.ndr", H->save);
    const char *sha = index > 0 && index <= H->p->more_disk_count ? H->p->more_disks[index - 1].sha256 : NULL;
    if (!rl_n64_dd_save_name(H->disk_save, sizeof H->disk_save, first, sha))
        H->disk_save[0] = 0;
}

static void disk_inserted(void *user, rl_n64 *m)
{
    host *H = user;
    if (H->disk_save[0] && rl_n64_dd_save_load(m, H->disk_save, host_seconds()) < 0)
        rl_log(RL_LOG_WARN, "n64", "the disk save %s is not one; it is ignored", H->disk_save);
}

/** @brief Takes the disk out (its save written first) and has the drive insert disk `to` (0-based) after SWAP_DELAY. */
static void disk_swap(host *H, uint32_t to)
{
    rl_n64 *m = H->run.m;
    const uint32_t count = 1u + H->p->more_disk_count;
    if (!H->disk || rl_n64_dd_swapping(m) || to >= count)
        return;
    const char *path = to == 0 ? H->p->disk_path : H->p->more_disks[to - 1].path;
    uint8_t *next = disk_load(path);
    if (!next)
        return;
    if (H->disk_save[0] && rl_n64_dd_dirty(m) && rl_n64_dd_save_write(m, H->disk_save, host_seconds()) < 0)
        rl_log(RL_LOG_WARN, "n64", "could not write the disk save %s", H->disk_save);
    if (rl_n64_dd_swap(m, next, NULL, SWAP_DELAY) != 0) {
        free(next);
        return;
    }
    free(H->disk);
    H->disk = next;
    H->disk_index = to;
    H->run.disk_selected = to + 1u;
    disk_name(H, to);
}

/** @brief Parses --disk-swap: frames, each optionally followed by :N, the disk to insert. */
static bool swap_arg(const char *text, host *H)
{
    const char *c = text;
    while (*c) {
        char *end;
        unsigned long f = strtoul(c, &end, 10);
        unsigned long n = 0;
        if (end == c || f > UINT32_MAX || H->swap_count == SWAP_MAX)
            return false;
        if (*end == ':') {
            c = end + 1;
            n = strtoul(c, &end, 10);
            if (end == c || n == 0 || n > UINT32_MAX)
                return false;
        }
        H->swaps[H->swap_count].frame = (uint32_t)f;
        H->swaps[H->swap_count++].to = (uint32_t)n;
        if (*end == ',')
            end++;
        else if (*end)
            return false;
        c = end;
    }
    return H->swap_count > 0;
}

static void print_stats(host *H)
{
    const rl_n64_stats *s = rl_n64_get_stats(H->run.m);
    const rl_mips_stats *a = rl_mips_get_stats();
    static const rl_rsp_stats none;
    const rl_rsp_stats *q = H->run.rsp ? rl_rsp_get_stats(H->run.rsp) : &none;
    fprintf(stderr,
            "relift-n64: frames %u, cycles %llu, interpreted 0, pi dmas %llu, sp dmas %llu, binds %llu, checks %llu, "
            "mismatches %llu, invalidations %llu, rsp starts %llu, exceptions %llu, slow paths %llu, returns %llu, "
            "redirects %llu, misses %llu\n",
            H->frames, (unsigned long long)rl_sched_cycles(H->run.k), (unsigned long long)s->pi_dmas,
            (unsigned long long)s->sp_dmas, (unsigned long long)s->binds, (unsigned long long)s->checks,
            (unsigned long long)s->mismatches, (unsigned long long)s->invalidations,
            (unsigned long long)s->rsp_starts, (unsigned long long)a->exceptions, (unsigned long long)a->slow,
            (unsigned long long)a->returns, (unsigned long long)a->redirects, (unsigned long long)a->misses);
    fprintf(stderr,
            "relift-n64: rsp interpreted 0, cycles %llu, slices %llu, breaks %llu, binds %llu, invalidations %llu, "
            "misses %llu, dp submits %llu, pipelines unmet %llu\n",
            (unsigned long long)q->cycles, (unsigned long long)q->slices, (unsigned long long)s->rsp_breaks,
            (unsigned long long)q->binds, (unsigned long long)q->invalidations, (unsigned long long)q->misses,
            (unsigned long long)s->dp_submits, (unsigned long long)q->pipe_unmet);
    fprintf(stderr, "relift-n64: icache fills %llu, dcache fills %llu, dcache write backs %llu\n",
            (unsigned long long)a->icache_misses, (unsigned long long)a->dcache_misses,
            (unsigned long long)a->dcache_writebacks);
}

static void report(host *H, rl_ctx *c)
{
    char buf[1024];
    rl_mips_cpu()->describe(c, buf, sizeof buf);
    last_picture(H);
    uint64_t fb = H->have ? fnv(0xCBF29CE484222325ull, H->rgb, (size_t)H->w * H->h * 3) : 0;
    printf("frames %u fb %ux%u hash %016llx\n", H->frames, H->have ? H->w : 0, H->have ? H->h : 0,
           (unsigned long long)fb);
    printf("regs %s\n", buf);
    printf("vi origin=%06x width=%u control=%04x\n", rl_n64_vi_reg(H->run.m, 1), rl_n64_vi_reg(H->run.m, 2),
           rl_n64_vi_reg(H->run.m, 0));
    const uint8_t *sp = rl_n64_spmem(H->run.m);
    uint8_t *rdram = malloc(RL_N64_RDRAM_SIZE);
    if (!rdram)
        return;
    rl_n64_rdram_get_cpu(H->run.m, 0, rdram, RL_N64_RDRAM_SIZE);
    printf("mem rdram=%016llx dmem=%016llx imem=%016llx\n",
           (unsigned long long)fnv(0xCBF29CE484222325ull, rdram, RL_N64_RDRAM_SIZE),
           (unsigned long long)fnv(0xCBF29CE484222325ull, sp, 0x1000),
           (unsigned long long)fnv(0xCBF29CE484222325ull, sp + 0x1000, 0x1000));
    fflush(stdout);
    if (H->dump) {
        const struct {
            const char *ext;
            const uint8_t *p;
            size_t n;
        } parts[3] = {{"rdram", rdram, RL_N64_RDRAM_SIZE}, {"dmem", sp, 0x1000}, {"imem", sp + 0x1000, 0x1000}};
        for (int i = 0; i < 3; i++) {
            char path[4096];
            snprintf(path, sizeof path, "%s.%s", H->dump, parts[i].ext);
            FILE *f = fopen(path, "wb");
            if (!f || fwrite(parts[i].p, 1, parts[i].n, f) != parts[i].n)
                fprintf(stderr, "relift-n64: could not write %s\n", path);
            if (f)
                fclose(f);
        }
    }
    free(rdram);
}

static host *g_menu_disks;
static _Atomic uint32_t g_menu_swap;

static uint32_t menu_disks(uint32_t *inserted)
{
    if (!g_menu_disks)
        return 0;
    *inserted = g_menu_disks->disk_index + 1u;
    return 1u + g_menu_disks->p->more_disk_count;
}

static void menu_insert(uint32_t index) { g_menu_swap = index; }

static void on_frame(void *user, rl_n64 *m)
{
    host *H = user;
    H->frames++;
    const uint32_t asked = atomic_exchange(&g_menu_swap, 0);
    if (asked)
        (void)rl_dd_insert(asked);
    if (H->run.disk_request) {
        disk_swap(H, H->run.disk_request - 1u);
        H->run.disk_request = 0;
    }
    rl_ports_script_frame(H->frames);
    while (H->swap_next < H->swap_count && H->swaps[H->swap_next].frame <= H->frames) {
        const uint32_t want = H->swaps[H->swap_next].to;
        disk_swap(H, want ? want - 1u : (H->disk_index + 1u) % (1u + H->p->more_disk_count));
        H->swap_next++;
    }
    if (H->save[0] && rl_n64_save_poll(m, H->save, RL_N64_HZ) < 0)
        rl_log(RL_LOG_WARN, "n64", "could not write the save %s", H->save);
    if (H->disk && H->disk_save[0] && !rl_n64_dd_swapping(m) && rl_n64_dd_save_poll(m, H->disk_save, RL_N64_HZ, host_seconds()) < 0)
        rl_log(RL_LOG_WARN, "n64", "could not write the disk save %s", H->disk_save);
    if (H->png_dir || H->png || H->win) {
        scan(H);
        H->framed = H->have;
    }
    if (H->png_dir && H->frames % H->png_every == 0) {
        char path[4096];
        snprintf(path, sizeof path, "%s/frame%06u.png", H->png_dir, H->frames);
        if (H->have && !write_png(path, H->rgb, H->w, H->h))
            rl_log(RL_LOG_WARN, "n64", "could not write %s", path);
    }
    audio_drain(H);
    uint64_t cycles = rl_sched_cycles(H->run.k);
    uint64_t span_cycles = cycles - H->last_cycles;
    H->last_cycles = cycles;
    if (H->win) {
        if (H->have) {
            uint32_t sw, sh;
            rl_n64_scanout_shown(H->run.m, H->w, H->h, &sw, &sh);
            rl_window_present_rgb_shown(H->win, H->rgb, H->w, H->h, sw, sh);
        }
        uint64_t wait_ns = n64_frame_wait(&H->frame_clock, now_ns(), span_cycles);
        if (wait_ns)
            rl_sleep_ns(wait_ns);
    }
    if ((H->stop_frames && H->frames >= H->stop_frames) || __atomic_load_n(&H->quit, __ATOMIC_ACQUIRE)) {
        H->stop = true;
        rl_sched_break(H->run.k);
    }
}

static void finish(host *H)
{
    if (H->png) {
        last_picture(H);
        if (H->have && !write_png(H->png, H->rgb, H->w, H->h))
            fprintf(stderr, "relift-n64: could not write %s\n", H->png);
    }
    if (H->shown_png) {
        last_picture(H);
        uint32_t w = 0, h = 0;
        const uint8_t *shown = H->have ? rl_post_apply(H->rgb, H->w, H->h, &w, &h) : NULL;
        if (shown && !write_png(H->shown_png, shown, w, h))
            fprintf(stderr, "relift-n64: could not write %s\n", H->shown_png);
    }
    if (H->raw_png) {
        static uint8_t raw[MAX_W * MAX_H * 3];
        uint32_t w = 0, h = 0;
        if (rl_n64_framebuffer(H->run.m, raw, &w, &h) && !write_png(H->raw_png, raw, w, h))
            fprintf(stderr, "relift-n64: could not write %s\n", H->raw_png);
    }
    audio_drain(H);
    if (H->wav && !wav_write(H))
        fprintf(stderr, "relift-n64: could not write %s\n", H->wav);
    if (H->audio && (H->wav || H->stop_frames))
        fprintf(stderr, "relift-n64: audio: %llu frames at %u Hz, peak %d, hash %016llx\n",
                (unsigned long long)H->audio_frames, RL_N64_AUDIO_RATE, H->audio_peak,
                (unsigned long long)H->audio_hash);
    free(H->wav_pcm);
    H->wav_pcm = NULL;
    save_now(H);
    if (H->stats)
        print_stats(H);
#ifdef RL_N64_TRACE
    rl_n64_trace_write();
#endif
}

static void on_check(void *user, rl_ctx *c)
{
    host *H = user;
    if (!H->stop)
        return;
    if (H->stop_frames)
        report(H, c);
    finish(H);
    rl_process_exit(0);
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
    const rl_n64_program *p = H->p;
    rl_startup *tx = rl_startup_begin();
    if (!tx)
        return 1;
    rl_n64 *m = H->machine = rl_n64_create(p->rom, p->rom_len);
    if (!m || rl_n64_code_init(m, p->units, p->unit_count, p->code, p->code_count) != 0) {
        rl_startup_abort(tx);
        fprintf(stderr, "relift-n64: the lifted units do not match this runtime\n");
        return 1;
    }
    bool disk = p->disk_path && *p->disk_path;
    if (disk) {
        H->disk = disk_load(p->disk_path);
        if (!H->disk || rl_n64_dd_attach(m, p->ipl, p->ipl ? p->ipl_len : 0) != 0 || rl_n64_dd_insert(m, H->disk, NULL) != 0) {
            rl_startup_abort(tx);
            fprintf(stderr, "relift-n64: cannot insert the disk %s\n", p->disk_path);
            return 1;
        }
        disk_name(H, 0);
        rl_n64_dd_swap_hook(m, disk_inserted, H);
        if (H->disk_save[0] && rl_n64_dd_save_load(m, H->disk_save, host_seconds()) < 0)
            rl_log(RL_LOG_WARN, "n64", "the disk save %s is not one; it is ignored", H->disk_save);
    }
    int booted = disk && p->dd_boot && !(p->ipl && p->ipl_len) && (!p->rom || !p->rom_len)
                     ? rl_n64_run_init_disk(&H->run, m, p->dd_boot, p->dd_boot_count, p->dd_entry)
                     : rl_n64_run_init(&H->run, m, p->cic, p->entry);
    if (booted != 0) {
        rl_startup_abort(tx);
        fprintf(stderr, "relift-n64: cannot create the machine\n");
        return 1;
    }
    H->run.disk_count = disk ? 1u + p->more_disk_count : 0;
    H->run.disk_selected = disk ? 1u : 0;
    H->run.dump = H->dump;
#ifdef RL_N64_TRACE
    const char *trace = getenv("RELIFT_N64_TRACE");
    if (trace && *trace)
        rl_n64_trace_calls(trace);
#endif
    char rsp_error[256];
    if (rl_n64_run_rsp(&H->run, p->rsp, p->rsp_count, rsp_error, sizeof rsp_error) != 0) {
        rl_startup_abort(tx);
        fprintf(stderr, "relift-n64: %s\n", rsp_error);
        return 1;
    }
    rl_n64_pad_use_ports(m, true);
    if (p->renderer)
        rl_n64_cache_init(p->rom, p->rom_len, H->save, p->rom_identity);
    if (H->save[0] && rl_n64_save_load(m, H->save) < 0)
        rl_log(RL_LOG_WARN, "n64", "a save of %s does not fit this cartridge; it is ignored", H->save);
    rl_n64_set_frame_hook(m, on_frame, H);
    H->run.check = on_check;
    H->run.check_user = H;
    if (rl_startup_commit(tx) != 0)
        return 1;
    rl_thread_bind(H->run.t);
    const rl_window_backend *b = rl_window_backend_current();
    if (b && b->present_rgb)
        H->win = b->open(H->p->title && *H->p->title ? H->p->title : "relift", 640, 480);
    if (H->win && b->screen) {
        uint32_t sw = 0, sh = 0;
        b->screen(H->win, &sw, &sh);
        rl_n64_picture_set_screen(sh);
    }
    if (H->p->renderer) {
        char why[160];
        H->rdp = H->p->renderer->create(H->run.m, rl_hostlib_vulkan_gipa(), why, sizeof why);
        if (H->rdp)
            rl_n64_set_rdp(H->run.m, H->p->renderer->ops, H->rdp);
        else
            rl_log(RL_LOG_WARN, "n64", "the RDP draws nothing: %s", why);
    }
    if (H->audio && H->win) {
        H->out = rl_audio_open(RL_N64_AUDIO_RATE, 2);
        if (H->out)
            rl_audio_pause(H->out, false);
    }
    int r = rl_n64_run_start(&H->run);
    finish(H);
    rl_n64_dd_free(H->run.m);
    free(H->disk);
    H->disk = NULL;
    rl_audio_close(H->out);
    H->out = NULL;
    if (H->win)
        b->close(H->win);
    return r == RL_OK ? 0 : 1;
}

static const char *arg_value(int argc, char **argv, int *i)
{
    if (*i + 1 >= argc) {
        fprintf(stderr, "relift-n64: %s needs a value\n", argv[*i]);
        rl_finish_exit(2);
    }
    return argv[++*i];
}

static bool frame_arg(int argc, char **argv, int *i, uint32_t *out)
{
    const char *option = argv[*i];
    const char *s = arg_value(argc, argv, i);
    uint32_t n = 0;
    if (!*s)
        goto invalid;
    for (; *s; s++) {
        if (*s < '0' || *s > '9')
            goto invalid;
        uint32_t digit = (uint32_t)(*s - '0');
        if (n > (UINT32_MAX - digit) / 10)
            goto invalid;
        n = n * 10 + digit;
    }
    *out = n;
    return true;
invalid:
    fprintf(stderr, "relift-n64: %s requires an integer from 0 to 4294967295\n", option);
    return false;
}

int rl_n64_main(const rl_n64_program *p, int argc, char **argv)
{
    static host H;
    memset(&H, 0, sizeof H);
    H.p = p;
    const char *save = NULL;
#if defined(_WIN32)
    char save_arg[RL_FILE_SAVE_PATH_CAP];
#endif
    bool no_save = false, headless = false, no_audio = false;
    rl_n64_declare_settings(p->picture);
    {
        char id[64];
        if (rl_n64_game_id(p->rom, p->rom_len, id, sizeof id))
            rl_settings_set_game(id);
    }
    rl_settings_args(argc, argv);
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "--headless"))
            headless = true;
        else if (!strcmp(a, "--frames")) {
            if (!frame_arg(argc, argv, &i, &H.stop_frames))
                return 2;
        }
        else if (!strcmp(a, "--png"))
            H.png = arg_value(argc, argv, &i);
        else if (!strcmp(a, "--raw-png"))
            H.raw_png = arg_value(argc, argv, &i);
        else if (!strcmp(a, "--shown-png"))
            H.shown_png = arg_value(argc, argv, &i);
        else if (!strcmp(a, "--wav"))
            H.wav = arg_value(argc, argv, &i);
        else if (!strcmp(a, "--no-audio"))
            no_audio = true;
        else if (!strcmp(a, "--png-dir"))
            H.png_dir = arg_value(argc, argv, &i);
        else if (!strcmp(a, "--png-every")) {
            if (!frame_arg(argc, argv, &i, &H.png_every))
                return 2;
        }
        else if (!strcmp(a, "--disk-swap")) {
            const char *v = arg_value(argc, argv, &i);
            if (!v || !swap_arg(v, &H)) {
                fprintf(stderr, "relift-n64: --disk-swap takes frames, each as F or F:N, separated by commas\n");
                return 2;
            }
        } else if (!strcmp(a, "--dump"))
            H.dump = arg_value(argc, argv, &i);
        else if (!strcmp(a, "--save")) {
            save = arg_value(argc, argv, &i);
#if defined(_WIN32)
            if (!rl_file_save_cli_path(save_arg, sizeof save_arg, save))
                return 2;
            save = save_arg;
#endif
        } else if (!strcmp(a, "--no-save"))
            no_save = true;
        else if (!strcmp(a, "--stats"))
            H.stats = true;
        else if (!strncmp(a, "--relift-", 9))
            i += strchr(a, '=') ? 0 : 1;
        else {
            fprintf(stderr, "relift-n64: unknown option %s\n", a);
            return 2;
        }
    }
    H.audio = !no_audio;
    if (H.png_dir && !H.png_every)
        H.png_every = 1;
    static const rl_guest_desc guest = {.name = "n64", .page_size = 0x1000, .address_bits = 32, .tick_hz = RL_N64_HZ};
    if (rl_core_init(&guest, rl_mips_cpu()) != 0)
        return 1;
    rl_frame_reset();
    rl_mods_reset();
    if (rl_mods_attach(p->mods, NULL, NULL, NULL) != 0)
        return 1;
    rl_ports_declare(rl_n64_ports, rl_n64_ports_count);
    rl_ports_bind_defaults();
    if (!no_save) {
        if (save)
            snprintf(H.save, sizeof H.save, "%s", save);
        else if (p->rom_path && *p->rom_path && !rl_n64_save_path(H.save, sizeof H.save, p->rom_path))
            H.save[0] = 0;
    }
    if (headless)
        rl_settings_set("video", "headless");
    if (p->disk_menu && p->more_disk_count) {
        g_menu_swap = 0;
        g_menu_disks = &H;
        rl_menu_set_disks(menu_disks, menu_insert);
    }
    rl_window_set_events(on_window, &H);
    int r = rl_window_main(run_body, &H);
    rl_menu_set_disks(NULL, NULL);
    g_menu_disks = NULL;
    rl_window_set_events(NULL, NULL);
    rl_n64_run_free(&H.run);
    if (H.machine)
        rl_n64_destroy(H.machine);
    free(H.rgb);
    if (H.rdp)
        p->renderer->destroy(H.rdp);
    return r;
}
