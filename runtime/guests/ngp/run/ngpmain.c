/**
 * @file ngpmain.c
 * @brief The program of a lifted Neo Geo Pocket cartridge: registers the
 * cartridge and interrupt entry units for dispatch, finds code lifted from
 * work RAM by the bytes it was lifted from (a miss there or anywhere else
 * writes the stop report and ends the run; nothing is interpreted), and
 * runs the machine with the BIOS in C in a window or headless.
 */
#include "ngpmain.h"

#include <relift/filesave.h>
#include <relift/finish.h>
#include <relift/post.h>
#include <relift/settings.h>
#include <relift/window.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core.h"
#include "ngprun.h"
#include "ngpsave.h"
#include "tlcs900h.h"

static const rl_ngp_program *g_prog;
static rl_ngp_stats g_stats;
static FILE *g_trace;
static uint64_t g_trace_left;

const rl_ngp_stats *rl_ngp_stats_get(void) { return &g_stats; }

static bool in_ram(uint32_t pc) { return pc >= NGP_RAM_BASE && pc < NGP_KGE_BASE; }

static const rl_ngp_ram_insn *group_insn(const rl_ngp_ram_group *g, uint32_t pc)
{
    uint32_t lo = 0, hi = g->count;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        if (g->insns[mid].addr < pc)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo < g->count && g->insns[lo].addr == pc ? &g->insns[lo] : NULL;
}

static bool insn_matches(const uint8_t *mem, const rl_ngp_ram_insn *i)
{
    for (uint32_t k = 0; k < i->len; k++)
        if (mem[(i->addr + k) & 0xFFFFFFu] != i->bytes[k])
            return false;
    return true;
}

static rl_fn unit_fn(const rl_unit *u, uint32_t pc)
{
    uint32_t lo = 0, hi = u->fn_count;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        if (u->fns[mid].guest_addr < pc)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo < u->fn_count && u->fns[lo].guest_addr == pc ? u->fns[lo].fn : NULL;
}

rl_fn rl_ngp_ram_find(const uint8_t *mem, uint32_t pc)
{
    if (!g_prog || !in_ram(pc))
        return NULL;
    for (uint32_t k = 0; k < g_prog->ram_count; k++) {
        const rl_ngp_ram_group *g = &g_prog->rams[k];
        const rl_ngp_ram_insn *i = group_insn(g, pc);
        if (i && insn_matches(mem, i)) {
            rl_fn f = unit_fn(g->unit, pc);
            if (f)
                return f;
        }
    }
    return NULL;
}

static void where(uint32_t pc, char *buf, size_t n)
{
    if (pc >= NGP_BIOS_BASE)
        snprintf(buf, n, "the BIOS area, which has no C function there");
    else if (pc >= NGP_CART1_BASE && pc < NGP_CART1_BASE + 0x200000u)
        snprintf(buf, n, "cartridge chip 1, file offset 0x%x", pc - NGP_CART1_BASE + 0x200000u);
    else if (pc >= NGP_CART0_BASE && pc < NGP_CART0_BASE + 0x200000u)
        snprintf(buf, n, "cartridge chip 0, file offset 0x%x", pc - NGP_CART0_BASE);
    else if (in_ram(pc))
        snprintf(buf, n, "work RAM, bytes that no lifted group holds");
    else
        snprintf(buf, n, "no memory that holds code");
}

static int missed(rl_ctx *c, uint8_t *mem, uint32_t pc)
{
    rl_miss_info mi = {pc, c->pend.pc ? c->pend.pc : RL_SITE_NONE, RL_MISS_JUMP, 0};
    char at[96], what[256];
    where(pc, at, sizeof at);
    const uint8_t *b = mem + (pc & 0xFFFFFFu);
    snprintf(what, sizeof what, "no lifted code at guest 0x%06x (%s), bytes %02x %02x %02x %02x", pc, at, b[0], b[1],
             b[2], b[3]);
    rl_report_stop(c, "missed code", what, &mi, NULL, 0);
    return rl_pend_exit_process(c, RL_EXIT_SOFTWARE);
}

static uint64_t miss_fn(rl_ctx *c, uint8_t *mem)
{
    uint32_t pc = (uint32_t)c->pc & 0xFFFFFFu;
    rl_fn f = rl_ngp_ram_find(mem, pc);
    if (f) {
        g_stats.ram_dispatches++;
        RL_MUSTTAIL return f(c, mem);
    }
    return (uint64_t)missed(c, mem, pc);
}

#define SHADOW_MAX 256u

static uint32_t g_shadow[SHADOW_MAX];
static uint32_t g_depth;

static int redirect(rl_ctx *c, uint32_t pc)
{
    g_depth = 0;
    rl_pending *p = &rl_common(c)->pend;
    p->kind = RL_PEND_REDIRECT;
    p->pc = pc;
    p->sp = RL_SP_NONE;
    p->code = 0;
    return RL_PENDING;
}

static void trace_sync(rl_ctx *c, uint64_t next)
{
    uint32_t pc = (uint32_t)next & 0x3FFFFFFu;
    rl_ngp *h = rl_ngp_of(c);
    g_trace_left--;
    fprintf(g_trace, "%llu\t%llu\t%07x\t%08x\t%08x\t%08x\t%08x\t%08x\n", (unsigned long long)(h ? h->m.frames : 0),
            (unsigned long long)(h ? rl_sched_now(h->cpu) : 0), pc, rl_tlcs900h_bank(c, c->rfp, 0),
            rl_tlcs900h_bank(c, c->rfp, 1), rl_tlcs900h_bank(c, c->rfp, 2), rl_tlcs900h_bank(c, c->rfp, 3), c->xsp);
}

int rl_ngp_sync(rl_ctx *c, uint8_t *mem, uint64_t next, uint32_t info, uint32_t ret)
{
    uint32_t pc = (uint32_t)next & 0xFFFFFFu;
    if (g_trace_left)
        trace_sync(c, next);
    if ((info & RL_NGP_SYNC_RAM) && in_ram(pc) && g_prog) {
        uint32_t group = info >> RL_NGP_SYNC_GROUP_SHIFT;
        const rl_ngp_ram_insn *i = group < g_prog->ram_count ? group_insn(&g_prog->rams[group], pc) : NULL;
        if (!i || !insn_matches(mem, i)) {
            g_stats.ram_redirects++;
            return redirect(c, pc);
        }
    }
    switch (info & 3u) {
    case RL_NGP_SYNC_CALL:
        if (pc < NGP_BIOS_BASE) {
            if (g_depth == SHADOW_MAX) {
                memmove(g_shadow, g_shadow + 1, (SHADOW_MAX - 1u) * sizeof g_shadow[0]);
                g_depth--;
            }
            g_shadow[g_depth++] = ret & 0xFFFFFFu;
        }
        break;
    case RL_NGP_SYNC_RETURN:
        if (!g_depth || g_shadow[g_depth - 1u] != pc) {
            g_stats.return_redirects++;
            return redirect(c, pc);
        }
        g_depth--;
        break;
    default:
        break;
    }
    if (c->time.budget > 0)
        return RL_OK;
    uint32_t depth = g_depth;
    if (g_depth < SHADOW_MAX)
        g_shadow[g_depth++] = pc;
    int rc = rl_sync(c, mem, next);
    if (rc == RL_OK)
        g_depth = depth;
    return rc;
}

void rl_ngp_ram_install(const rl_ngp_program *p)
{
    g_prog = p;
    rl_tlcs900h_set_miss(miss_fn);
}

typedef struct host {
    const rl_ngp_program *p;
    uint64_t stop_frames;
    bool headless, audio, stats;
    char save[RL_FILE_SAVE_PATH_CAP];
    rl_window *win;
    uint8_t rgb[NGP_KGE_WIDTH * NGP_KGE_HEIGHT * 3];
    uint64_t hash;
    bool quit;
    int code;
    FILE *frame_log, *audio_log, *picture_log, *ram_log;
    uint64_t audio_hash, audio_count;
} host;

static uint64_t picture_hash(const rl_ngp *h)
{
    uint64_t hash = 1469598103934665603ull;
    for (size_t i = 0; i < NGP_KGE_WIDTH * NGP_KGE_HEIGHT; i++) {
        hash ^= h->picture[i];
        hash *= 1099511628211ull;
    }
    return hash;
}

static void fnv(uint64_t *h, uint64_t v)
{
    *h ^= v;
    *h *= 1099511628211ull;
}

static void on_audio(rl_ngp *h, const ngp_t6w28_sample *s, size_t n)
{
    host *H = h->user;
    for (size_t i = 0; i < n; i++) {
        int16_t pcm[2] = {(int16_t)(s[i].left * 32767.0), (int16_t)(s[i].right * 32767.0)};
        fnv(&H->audio_hash, (uint16_t)pcm[0]);
        fnv(&H->audio_hash, (uint16_t)pcm[1]);
        if (H->audio_log)
            fwrite(pcm, sizeof pcm, 1, H->audio_log);
    }
    H->audio_count += n;
}

static void log_frame(host *H, const rl_ngp *h, uint64_t frame)
{
    uint64_t ram = 1469598103934665603ull;
    for (uint32_t a = NGP_RAM_BASE; a < NGP_KGE_BASE; a++)
        fnv(&ram, h->mem[a]);
    fprintf(H->frame_log, "%llu\t%016llx\t%016llx\t%llu\t%016llx\n", (unsigned long long)frame,
            (unsigned long long)picture_hash(h), (unsigned long long)ram, (unsigned long long)H->audio_count,
            (unsigned long long)H->audio_hash);
    H->audio_hash = 1469598103934665603ull;
    H->audio_count = 0;
}

static void write_save(rl_ngp *h, host *H)
{
    if (H->save[0] && rl_ngp_save_store(h, H->save) < 0)
        fprintf(stderr, "relift-ngp: could not write the save %s\n", H->save);
}

#define SAVE_FRAMES 300u

static bool on_frame(rl_ngp *h, uint64_t frame)
{
    host *H = h->user;
    g_stats.frames = frame + 1;
    if ((frame + 1u) % SAVE_FRAMES == 0)
        write_save(h, H);
    if (H->frame_log)
        log_frame(H, h, frame);
    if (H->ram_log)
        fwrite(h->mem + NGP_RAM_BASE, NGP_KGE_BASE - NGP_RAM_BASE, 1, H->ram_log);
    if (H->picture_log) {
        uint8_t rgb[NGP_KGE_WIDTH * 3];
        for (size_t y = 0; y < NGP_KGE_HEIGHT; y++) {
            for (size_t x = 0; x < NGP_KGE_WIDTH; x++) {
                uint32_t p = h->picture[y * NGP_KGE_WIDTH + x];
                rgb[3 * x] = (uint8_t)(p >> 16);
                rgb[3 * x + 1] = (uint8_t)(p >> 8);
                rgb[3 * x + 2] = (uint8_t)p;
            }
            fwrite(rgb, sizeof rgb, 1, H->picture_log);
        }
    }
    if (H->win) {
        for (size_t i = 0; i < NGP_KGE_WIDTH * NGP_KGE_HEIGHT; i++) {
            H->rgb[3 * i] = (uint8_t)(h->picture[i] >> 16);
            H->rgb[3 * i + 1] = (uint8_t)(h->picture[i] >> 8);
            H->rgb[3 * i + 2] = (uint8_t)h->picture[i];
        }
        rl_window_present_rgb(H->win, H->rgb, NGP_KGE_WIDTH, NGP_KGE_HEIGHT);
    }
    if (H->stop_frames && g_stats.frames >= H->stop_frames) {
        H->hash = picture_hash(h);
        return true;
    }
    return __atomic_load_n(&H->quit, __ATOMIC_ACQUIRE);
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
    const rl_ngp_program *p = H->p;
    const rl_window_backend *b = rl_window_backend_current();
    if (b && b->present_rgb)
        H->win = rl_window_open_rgb(b, p->title && *p->title ? p->title : "relift", NGP_KGE_WIDTH * 4, NGP_KGE_HEIGHT * 4);
    if (rl_core_init(rl_ngp_guest(), rl_tlcs900h_cpu()) != 0) {
        fprintf(stderr, "relift-ngp: the runtime did not start\n");
        return 1;
    }
    rl_units_reset();
    if (rl_units_register(p->units, p->unit_count) != 0) {
        fprintf(stderr, "relift-ngp: the lifted units did not register\n");
        return 1;
    }
    rl_ngp_ram_install(p);
    static rl_ngp h;
    ngp_config cfg = {.color = p->color, .rom = p->rom, .rom_len = p->rom_len,
                      .clock = {0x26, 0x01, 0x01, 0x00, 0x00, 0x00, 4}};
    rl_ngp_options opt = {.language = 1, .audio = H->audio && H->win, .ports = true};
    if (rl_ngp_init(&h, &cfg, &opt) != 0) {
        fprintf(stderr, "relift-ngp: the machine did not start\n");
        return 1;
    }
    if (H->save[0] && rl_ngp_save_load(&h, H->save) < 0)
        fprintf(stderr, "relift-ngp: could not load the save %s; leaving it untouched\n", H->save);
    h.user = H;
    h.on_frame = on_frame;
    H->audio_hash = 1469598103934665603ull;
    if (H->frame_log || H->audio_log)
        h.on_audio = on_audio;
    if (H->frame_log)
        fputs("frame\tpicture\tram\tsamples\taudio_cpu\n", H->frame_log);
    if (h.audio)
        rl_audio_pause(h.audio, false);
    (void)rl_ngp_run(&h);
    write_save(&h, H);
    rl_pending *pend = &rl_common(h.ctx)->pend;
    H->code = pend->kind == RL_PEND_EXIT_PROCESS ? (int)pend->code : 0;
    if (H->stop_frames && g_stats.frames >= H->stop_frames) {
        printf("frames %llu hash %016llx\n", (unsigned long long)g_stats.frames, (unsigned long long)H->hash);
        fflush(stdout);
    }
    if (H->stats)
        fprintf(stderr,
                "relift-ngp: frames %llu, RAM dispatches %llu, RAM redirects %llu, return redirects %llu, repeat "
                "interrupts %llu\n",
                (unsigned long long)g_stats.frames, (unsigned long long)g_stats.ram_dispatches,
                (unsigned long long)g_stats.ram_redirects, (unsigned long long)g_stats.return_redirects,
                (unsigned long long)h.repeat_irqs);
    rl_ngp_free(&h);
    if (H->frame_log)
        fclose(H->frame_log);
    if (H->audio_log)
        fclose(H->audio_log);
    if (H->picture_log)
        fclose(H->picture_log);
    if (H->ram_log)
        fclose(H->ram_log);
    if (g_trace) {
        fclose(g_trace);
        g_trace = NULL;
        g_trace_left = 0;
    }
    if (H->win)
        b->close(H->win);
    return H->code;
}

int rl_ngp_main(const rl_ngp_program *p, int argc, char **argv)
{
    static host H;
    memset(&H, 0, sizeof H);
    H.p = p;
    H.audio = true;
    bool no_save = false;
    const char *save = NULL;
#if defined(_WIN32)
    char save_arg[RL_FILE_SAVE_PATH_CAP];
#endif
    rl_settings_args(argc, argv);
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "--headless"))
            H.headless = true;
        else if (!strcmp(a, "--frames") && i + 1 < argc) {
            char *end = NULL;
            H.stop_frames = strtoull(argv[++i], &end, 10);
            if (!end || *end || !H.stop_frames) {
                fprintf(stderr, "relift-ngp: --frames needs a positive number\n");
                return 2;
            }
        } else if (!strcmp(a, "--no-audio"))
            H.audio = false;
        else if (!strcmp(a, "--stats"))
            H.stats = true;
        else if (!strcmp(a, "--no-save"))
            no_save = true;
        else if (!strcmp(a, "--save") && i + 1 < argc) {
            save = argv[++i];
#if defined(_WIN32)
            if (!rl_file_save_cli_path(save_arg, sizeof save_arg, save))
                return 2;
            save = save_arg;
#endif
        }
        else if (!strcmp(a, "--sync-trace") && i + 2 < argc) {
            g_trace = fopen(argv[++i], "w");
            g_trace_left = strtoull(argv[++i], NULL, 10);
            if (!g_trace) {
                fprintf(stderr, "relift-ngp: cannot write %s\n", argv[i - 1]);
                return 2;
            }
        }
        else if ((!strcmp(a, "--frame-log") || !strcmp(a, "--audio-log") || !strcmp(a, "--picture-log") ||
                  !strcmp(a, "--ram-log")) &&
                 i + 1 < argc) {
            FILE **f = a[2] == 'f'   ? &H.frame_log
                       : a[2] == 'a' ? &H.audio_log
                       : a[2] == 'r' ? &H.ram_log
                                     : &H.picture_log;
            if (*f)
                fclose(*f);
            *f = fopen(argv[++i], a[2] == 'f' ? "w" : "wb");
            if (!*f) {
                fprintf(stderr, "relift-ngp: cannot write %s\n", argv[i]);
                return 2;
            }
        }
        else if (!strncmp(a, "--relift-", 9))
            i += strchr(a, '=') ? 0 : 1;
        else {
            fprintf(stderr, "relift-ngp: unknown option %s\n", a);
            return 2;
        }
    }
    if (!no_save) {
        char id[40];
        uint64_t hash = 0xcbf29ce484222325ull;
        for (size_t i = 0; i < p->rom_len; i++)
            hash = (hash ^ p->rom[i]) * 0x100000001b3ull;
        snprintf(id, sizeof id, "ngp-%016llx", (unsigned long long)hash);
        if (save) {
            if (strlen(save) >= sizeof H.save) {
                fprintf(stderr, "relift-ngp: save path is too long\n");
                return 2;
            }
            strcpy(H.save, save);
        } else if (!rl_file_save_path(H.save, sizeof H.save, id, ".sav"))
            H.save[0] = 0;
    }
    if (H.headless)
        rl_settings_set("video", "headless");
    rl_window_set_events(on_window, &H);
    rl_post_set_pixel_art(true);
    int r = rl_window_main(run_body, &H);
    rl_post_set_pixel_art(false);
    rl_window_set_events(NULL, NULL);
    return r;
}
