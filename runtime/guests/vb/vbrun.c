/**
 * @file vbrun.c
 * @brief The program side of a lifted Virtual Boy cartridge: the sync point
 * lifted code calls (a shadow stack of calls, the fatal entry, rl_sync), the
 * dispatch miss that writes the stop report and ends the run (nothing is
 * interpreted), and a headless main that registers the units, runs the
 * machine for a number of frames, hands the sound unit's stereo stream to the
 * runtime's audio output at each frame start (unless --no-audio), keeps the
 * cartridge RAM in a save file (vbsave.h; --save PATH, by default one named by
 * the ROM's hash in the runtime's save folder, --no-save for none: loaded at
 * power on, written every SAVE_FRAMES frames and at the end) and prints what
 * it did.
 */
#include "vbrun.h"
#include "vbsave.h"

#include <relift/audio.h>
#include <relift/filesave.h>
#include <relift/vb/run.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SHADOW_MAX 256u

static uint32_t g_shadow[SHADOW_MAX];
static uint32_t g_depth;
static rl_vb_stats g_stats;

const rl_vb_stats *rl_vb_stats_get(void) { return &g_stats; }

void rl_vb_shadow_reset(void)
{
    g_depth = 0;
    memset(&g_stats, 0, sizeof g_stats);
}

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

int rl_vb_sync(rl_ctx *c, uint8_t *mem, uint64_t next, uint32_t info, uint32_t ret)
{
    uint32_t pc = (uint32_t)next;
    switch (info & 3u) {
    case RL_VB_SYNC_CALL:
        if (g_depth == SHADOW_MAX) {
            memmove(g_shadow, g_shadow + 1, (SHADOW_MAX - 1u) * sizeof g_shadow[0]);
            g_depth--;
        }
        g_shadow[g_depth++] = ret;
        break;
    case RL_VB_SYNC_RETURN:
        if (!g_depth || g_shadow[g_depth - 1u] != pc) {
            g_stats.return_redirects++;
            return redirect(c, pc);
        }
        g_depth--;
        break;
    default: break;
    }
    if (c->time.budget > 0 && !c->fatal && c->halted != RL_V810_STOPPED)
        return RL_OK;
    uint32_t depth = g_depth;
    if (g_depth < SHADOW_MAX)
        g_shadow[g_depth++] = pc;
    int rc = rl_sync(c, mem, next);
    if (rc == RL_OK)
        g_depth = depth;
    return rc;
}

static void where(uint32_t pc, char *buf, size_t n)
{
    uint32_t a = pc & VB_ADDR_MASK;
    if (a >= VB_ROM)
        snprintf(buf, n, "cartridge ROM");
    else if (a >= VB_WRAM && a < VB_SRAM)
        snprintf(buf, n, "work RAM, which no lifted code holds");
    else
        snprintf(buf, n, "no memory that holds code");
}

static uint64_t miss_fn(rl_ctx *c, uint8_t *mem)
{
    uint32_t pc = (uint32_t)c->pc;
    char at[64], what[192];
    where(pc, at, sizeof at);
    uint32_t a = pc & VB_ADDR_MASK;
    snprintf(what, sizeof what, "no lifted code at guest 0x%08x (%s), bytes %02x %02x %02x %02x", pc, at, mem[a],
             mem[a + 1u], mem[a + 2u], mem[a + 3u]);
    g_stats.misses++;
    return (uint64_t)rl_pend_exit_process(c, rl_stop_code(c, "missed code", "%s", what));
}

void rl_vb_miss_install(void) { rl_v810_set_miss(miss_fn); }

static uint64_t fnv(const uint8_t *p, size_t n)
{
    uint64_t h = 1469598103934665603ull;
    for (size_t i = 0; i < n; i++) {
        h ^= p[i];
        h *= 1099511628211ull;
    }
    return h;
}

#define AUDIO_CHUNK 1024u

typedef struct sound {
    rl_audio_out *out;
    FILE *sums, *writes, *irqs;
    uint64_t frames, hash;
    char save[RL_FILE_SAVE_PATH_CAP];
} sound;

#define SAVE_FRAMES 300u

static void write_save(rl_vb *h)
{
    sound *s = h->user;
    if (s->save[0] && rl_vb_save_store(h, s->save) < 0)
        fprintf(stderr, "relift-vb: could not write the save %s\n", s->save);
}

static void drain(rl_vb *h)
{
    sound *s = h->user;
    int16_t pcm[2u * AUDIO_CHUNK];
    uint16_t sums[2u * AUDIO_CHUNK];
    size_t n;
    while ((n = vb_vsu_take(&h->vsu, pcm, s->sums ? sums : NULL, AUDIO_CHUNK)) > 0) {
        if (s->sums) {
            uint8_t le[4u * AUDIO_CHUNK];
            for (size_t i = 0; i < 2u * n; i++) {
                le[2u * i] = (uint8_t)sums[i];
                le[2u * i + 1u] = (uint8_t)(sums[i] >> 8);
            }
            fwrite(le, 1, 4u * n, s->sums);
        }
        for (size_t i = 0; i < 2u * n; i++) {
            s->hash ^= (uint16_t)pcm[i];
            s->hash *= 1099511628211ull;
        }
        s->frames += n;
        if (s->out)
            rl_audio_write(s->out, pcm, (uint32_t)n);
    }
    if (h->frames % SAVE_FRAMES == 0)
        write_save(h);
}

static void log_write(rl_vb *h, uint64_t tick, uint32_t off, uint8_t v)
{
    sound *s = h->user;
    fprintf(s->writes, "%llu %03x %02x\n", (unsigned long long)tick, (unsigned)off, (unsigned)v);
}

static void log_irq(rl_vb *h, unsigned level, uint64_t clock)
{
    sound *s = h->user;
    fprintf(s->irqs, "%llu %u %016llx\n", (unsigned long long)clock, level,
            (unsigned long long)fnv((const uint8_t *)&h->icache, sizeof h->icache));
}

int rl_vb_main(const rl_vb_program *p, int argc, char **argv)
{
    uint64_t frames = 0;
    bool audio = true, no_save = false;
    const char *save = NULL;
#if defined(_WIN32)
    char save_arg[RL_FILE_SAVE_PATH_CAP];
#endif
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--frames") && i + 1 < argc)
            frames = strtoull(argv[++i], NULL, 10);
        else if (!strcmp(argv[i], "--no-audio"))
            audio = false;
        else if (!strcmp(argv[i], "--no-save"))
            no_save = true;
        else if (!strcmp(argv[i], "--save") && i + 1 < argc) {
            save = argv[++i];
#if defined(_WIN32)
            if (!rl_file_save_cli_path(save_arg, sizeof save_arg, save))
                return 2;
            save = save_arg;
#endif
        } else if (strcmp(argv[i], "--headless")) {
            fprintf(stderr, "relift-vb: unknown option %s (the Virtual Boy guest runs headless only)\n", argv[i]);
            return 2;
        }
    }
    if (!frames) {
        fprintf(stderr, "relift-vb: no window yet; run with --headless --frames N\n");
        return 2;
    }
    if (rl_core_init(rl_vb_guest(), rl_v810_cpu()) != 0)
        return 10;
    rl_units_reset();
    if (rl_vb_register(p->units, p->unit_count) != 0)
        return 11;
    static rl_vb h;
    if (rl_vb_init(&h, p->rom, p->rom_len) != 0)
        return 12;
    rl_vb_miss_install();
    rl_vb_shadow_reset();
    static sound snd;
    snd = (sound){.out = audio ? rl_audio_open(VB_VSU_RATE, 2) : NULL, .hash = 1469598103934665603ull};
    if (save && strlen(save) >= sizeof snd.save) {
        fprintf(stderr, "relift-vb: save path is too long\n");
        return 2;
    }
    if (!no_save && save)
        strcpy(snd.save, save);
    else if (!no_save) {
        char id[40];
        snprintf(id, sizeof id, "vb-%016llx", (unsigned long long)fnv(p->rom, p->rom_len));
        if (!rl_file_save_path(snd.save, sizeof snd.save, id, ".sav"))
            snd.save[0] = 0;
    }
    if (snd.save[0] && rl_vb_save_load(&h, snd.save) < 0)
        fprintf(stderr, "relift-vb: could not load the save %s; leaving it untouched\n", snd.save);
    const char *sums_path = getenv("RELIFT_VB_VSU_RAW");
    if (sums_path && *sums_path && !(snd.sums = fopen(sums_path, "wb"))) {
        fprintf(stderr, "relift-vb: cannot write %s\n", sums_path);
        return 2;
    }
    const char *writes_path = getenv("RELIFT_VB_VSU_WRITES");
    if (writes_path && *writes_path && !(snd.writes = fopen(writes_path, "w"))) {
        fprintf(stderr, "relift-vb: cannot write %s\n", writes_path);
        return 2;
    }
    if (snd.writes)
        h.on_vsu_write = log_write;
    const char *irqs_path = getenv("RELIFT_VB_IRQ_LOG");
    if (irqs_path && *irqs_path && !(snd.irqs = fopen(irqs_path, "w"))) {
        fprintf(stderr, "relift-vb: cannot write %s\n", irqs_path);
        return 2;
    }
    if (snd.irqs)
        h.on_irq = log_irq;
    if (snd.out)
        rl_audio_pause(snd.out, false);
    h.user = &snd;
    h.on_frame = drain;
    h.stop_frames = frames + 1u;
    int rc = rl_vb_run(&h);
    write_save(&h);
    rl_pending *pend = &rl_common(h.ctx)->pend;
    int code = rc == RL_PENDING && pend->kind == RL_PEND_EXIT_PROCESS ? (int)pend->code : rc;
    if (h.stop)
        code = 0;
    const uint8_t *w = h.mem + VB_WRAM;
    printf("frames %llu timer %llu vip %llu misses %llu wram %08x %08x %08x %08x %08x hash %016llx audio %llu %016llx\n",
           (unsigned long long)(h.frames ? h.frames - 1u : 0), (unsigned long long)h.irqs[VB_LEVEL_TIMER],
           (unsigned long long)h.irqs[VB_LEVEL_VIP], (unsigned long long)g_stats.misses, rl_ld32(w, 0), rl_ld32(w, 4),
           rl_ld32(w, 8), rl_ld32(w, 12), rl_ld32(w, 16), (unsigned long long)fnv(w, VB_WRAM_SIZE),
           (unsigned long long)snd.frames, (unsigned long long)snd.hash);
    if (snd.out)
        rl_audio_close(snd.out);
    if (snd.sums)
        fclose(snd.sums);
    if (snd.writes)
        fclose(snd.writes);
    if (snd.irqs)
        fclose(snd.irqs);
    rl_vb_free(&h);
    return code;
}
