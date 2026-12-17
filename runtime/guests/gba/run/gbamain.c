/**
 * @file gbamain.c
 * @brief The program of a lifted Game Boy Advance ROM: the machine, the CPU,
 * the window or headless run, frame hashes and PNG dumps, and the backup
 * file.
 */
#define _POSIX_C_SOURCE 200809L
#include <relift/finish.h>
#include "gba.h"
#include "gbamain.h"
#include "cpu.h"

#include <relift/audio.h>
#include <relift/ports.h>
#include <relift/settings.h>
#include <relift/touchpad.h>
#include <relift/window.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

extern const rl_port_decl rl_gba_ports[];
extern const uint32_t rl_gba_ports_count;
extern const rl_port_decl rl_gba_ports_touchpad[];
extern const uint32_t rl_gba_ports_touchpad_count;

#define FRAME_NS 16742706ull
#define W 240u
#define H_PX 160u

typedef struct host {
    const rl_gba_program *p;
    rl_gba_run run;
    uint32_t frames;
    uint32_t stop_frames;
    bool stop;
    bool stats;
    bool live;
    bool no_audio;
    bool quit;
    rl_window *win;
    const char *png;
    const char *png_dir;
    uint32_t png_every;
    const char *dump;
    uint64_t next_ns;
    char save[RL_FILE_SAVE_PATH_CAP];
    rl_audio_out *out;
    const char *wav;
    int16_t *wav_pcm;
    size_t wav_frames;
    size_t wav_cap;
    uint64_t audio_frames;
    int audio_peak;
} host;

#define AUDIO_CHUNK 1024u
#define AUDIO_AHEAD (3u * RL_GBA_AUDIO_RATE / 60u)

static uint64_t now_ns(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}

static void save_now(host *H)
{
    if (H->save[0] && rl_gba_save_dirty(H->run.g) && rl_gba_save_write(H->run.g, H->save) < 0)
        rl_log(RL_LOG_WARN, "gba", "could not write the save %s", H->save);
}

static uint64_t fnv(uint64_t h, const uint8_t *b, size_t n)
{
    for (size_t i = 0; i < n; i++)
        h = (h ^ b[i]) * 0x100000001B3ull;
    return h;
}

static uint32_t crc32(uint32_t c, const uint8_t *b, size_t n)
{
    c = ~c;
    for (size_t i = 0; i < n; i++) {
        c ^= b[i];
        for (int k = 0; k < 8; k++)
            c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1u)));
    }
    return ~c;
}

static void be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static bool chunk(FILE *f, const char *type, const uint8_t *data, uint32_t n)
{
    uint8_t h[8];
    be32(h, n);
    memcpy(h + 4, type, 4);
    uint32_t c = crc32(crc32(0, h + 4, 4), data, n);
    uint8_t t[4];
    be32(t, c);
    return fwrite(h, 1, 8, f) == 8 && (n == 0 || fwrite(data, 1, n, f) == n) && fwrite(t, 1, 4, f) == 4;
}

/** @brief Writes a frame as an RGB PNG with stored (uncompressed) deflate blocks. */
static bool write_png(const char *path, const uint16_t *pixels)
{
    enum { ROW = 1 + W * 3, RAW = ROW * H_PX };
    static uint8_t raw[RAW];
    static uint8_t rgb[W * H_PX * 3];
    rl_gba_frame_rgb(pixels, rgb);
    for (uint32_t y = 0; y < H_PX; y++) {
        raw[y * ROW] = 0;
        memcpy(raw + y * ROW + 1, rgb + y * W * 3, W * 3);
    }
    size_t blocks = (RAW + 65534) / 65535;
    size_t zn = 2 + blocks * 5 + RAW + 4;
    uint8_t *z = malloc(zn);
    if (!z)
        return false;
    size_t o = 0;
    z[o++] = 0x78;
    z[o++] = 0x01;
    uint32_t a = 1, b = 0;
    for (size_t i = 0; i < RAW; i++) {
        a = (a + raw[i]) % 65521u;
        b = (b + a) % 65521u;
    }
    for (size_t off = 0; off < RAW; off += 65535) {
        uint16_t n = (uint16_t)(RAW - off < 65535 ? RAW - off : 65535);
        z[o++] = off + n == RAW;
        z[o++] = (uint8_t)n;
        z[o++] = (uint8_t)(n >> 8);
        z[o++] = (uint8_t)~n;
        z[o++] = (uint8_t)(~n >> 8);
        memcpy(z + o, raw + off, n);
        o += n;
    }
    be32(z + o, (b << 16) | a);
    o += 4;
    uint8_t ihdr[13] = {0};
    be32(ihdr, W);
    be32(ihdr + 4, H_PX);
    ihdr[8] = 8;
    ihdr[9] = 2;
    FILE *f = fopen(path, "wb");
    bool ok = f && fwrite("\x89PNG\r\n\x1a\n", 1, 8, f) == 8 && chunk(f, "IHDR", ihdr, 13) &&
              chunk(f, "IDAT", z, (uint32_t)o) && chunk(f, "IEND", NULL, 0);
    if (f && fclose(f) != 0)
        ok = false;
    free(z);
    return ok;
}

static void print_stats(host *H)
{
    const rl_gba_run_stats *s = &H->run.stats;
    const rl_arm32_stats *a = rl_arm32_get_stats();
    fprintf(stderr,
            "relift-gba: frames %u, cycles %llu, swis %llu (%llu unknown), irqs %llu (%llu in the BIOS), returns %llu, "
            "redirects %llu, misses %llu, code changes %llu\n",
            H->frames, (unsigned long long)rl_sched_cycles(H->run.k), (unsigned long long)s->swis,
            (unsigned long long)s->unknown_swis, (unsigned long long)s->irqs, (unsigned long long)s->bios_irqs,
            (unsigned long long)a->returns, (unsigned long long)a->redirects, (unsigned long long)a->misses,
            (unsigned long long)s->code_changes);
}

static void report(host *H, rl_ctx *c)
{
    char buf[512];
    rl_arm32_cpu()->describe(c, buf, sizeof buf);
    printf("frames %u hash %016llx\n", H->frames, (unsigned long long)rl_gba_frame_hash(H->run.g));
    printf("regs %s\n", buf);
    rl_gba *g = H->run.g;
    printf("io dispcnt=%04x dispstat=%04x ie=%04x if=%04x ime=%u waitcnt=%04x\n", rl_gba_read(g, 0x04000000u, 2),
           rl_gba_read(g, 0x04000004u, 2), rl_gba_read(g, 0x04000200u, 2), rl_gba_read(g, 0x04000202u, 2),
           rl_gba_read(g, 0x04000208u, 2), rl_gba_read(g, 0x04000204u, 2));
    static const struct {
        const char *name;
        rl_gba_region r;
    } rs[] = {{"ewram", RL_GBA_EWRAM}, {"iwram", RL_GBA_IWRAM}, {"palette", RL_GBA_PALETTE}, {"vram", RL_GBA_VRAM}, {"oam", RL_GBA_OAM}};
    printf("mem");
    for (size_t i = 0; i < sizeof rs / sizeof rs[0]; i++) {
        size_t n = 0;
        const uint8_t *m = rl_gba_mem(H->run.g, rs[i].r, &n);
        printf(" %s=%016llx", rs[i].name, (unsigned long long)fnv(0xCBF29CE484222325ull, m, n));
    }
    printf("\n");
    fflush(stdout);
    for (size_t i = 0; H->dump && i < sizeof rs / sizeof rs[0]; i++) {
        size_t n = 0;
        const uint8_t *m = rl_gba_mem(H->run.g, rs[i].r, &n);
        char path[4096];
        snprintf(path, sizeof path, "%s.%s", H->dump, rs[i].name);
        FILE *f = fopen(path, "wb");
        if (!f || fwrite(m, 1, n, f) != n)
            fprintf(stderr, "relift-gba: could not write %s\n", path);
        if (f)
            fclose(f);
    }
}

static void le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static void audio_keep(host *H, const int16_t *pcm, uint32_t frames)
{
    for (uint32_t i = 0; i < frames * 2; i++) {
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
    memcpy(H->wav_pcm + H->wav_frames * 2, pcm, (size_t)frames * 4);
    H->wav_frames += frames;
}

static void audio_drain(host *H, uint64_t when)
{
    rl_gba_audio_sync(H->run.g, when);
    int16_t pcm[AUDIO_CHUNK * 2];
    uint32_t n;
    while ((n = rl_gba_audio_take(H->run.g, pcm, AUDIO_CHUNK)) > 0) {
        audio_keep(H, pcm, n);
        if (H->out)
            rl_audio_write(H->out, pcm, n);
    }
}

static bool wav_write(const host *H)
{
    uint32_t bytes = (uint32_t)(H->wav_frames * 4);
    uint8_t h[44] = "RIFFxxxxWAVEfmt \x10\0\0\0\1\0\2\0xxxxxxxx\4\0\x10\0data";
    le32(h + 4, 36 + bytes);
    le32(h + 24, RL_GBA_AUDIO_RATE);
    le32(h + 28, RL_GBA_AUDIO_RATE * 4);
    le32(h + 40, bytes);
    FILE *f = fopen(H->wav, "wb");
    bool ok = f && fwrite(h, 1, 44, f) == 44 && (!bytes || fwrite(H->wav_pcm, 1, bytes, f) == bytes);
    if (f && fclose(f) != 0)
        ok = false;
    return ok;
}

static void on_frame(void *user, const uint16_t *pixels, uint64_t when)
{
    host *H = user;
    audio_drain(H, when);
    H->frames++;
    rl_ports_script_frame(H->frames);
    if (H->png_dir && H->frames % H->png_every == 0) {
        char path[4096];
        snprintf(path, sizeof path, "%s/frame%06u.png", H->png_dir, H->frames);
        if (!write_png(path, pixels))
            rl_log(RL_LOG_WARN, "gba", "could not write %s", path);
    }
    if (H->save[0] && rl_gba_save_poll(H->run.g, H->save, RL_GBA_HZ) < 0)
        rl_log(RL_LOG_WARN, "gba", "could not write the save %s", H->save);
    if (H->win) {
        rl_gba_present(H->win, pixels);
        if (H->out) {
            while (!__atomic_load_n(&H->quit, __ATOMIC_ACQUIRE) && rl_audio_queued(H->out) > AUDIO_AHEAD)
                rl_sleep_ns(1000000ull);
        } else {
            uint64_t t = now_ns();
            if (!H->next_ns || t > H->next_ns + 4 * FRAME_NS)
                H->next_ns = t;
            H->next_ns += FRAME_NS;
            if (H->next_ns > t)
                rl_sleep_ns(H->next_ns - t);
        }
    }
    if ((H->stop_frames && H->frames >= H->stop_frames) || __atomic_load_n(&H->quit, __ATOMIC_ACQUIRE)) {
        H->stop = true;
        rl_sched_break(H->run.k);
    }
}

static void finish(host *H)
{
    const uint16_t *px = rl_gba_frame(H->run.g);
    if (H->png && px && !write_png(H->png, px))
        fprintf(stderr, "relift-gba: could not write %s\n", H->png);
    save_now(H);
    audio_drain(H, rl_sched_now(H->run.k));
    uint64_t n = 0, h = rl_gba_audio_hash(H->run.g, &n);
    if (H->wav && !wav_write(H))
        fprintf(stderr, "relift-gba: could not write %s\n", H->wav);
    if (H->stats || H->wav)
        fprintf(stderr, "relift-gba: audio: %llu frames at %u Hz, peak %d, mixer hash %016llx\n", (unsigned long long)H->audio_frames,
                RL_GBA_AUDIO_RATE, H->audio_peak, (unsigned long long)h);
    (void)n;
    free(H->wav_pcm);
    if (H->stats)
        print_stats(H);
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
    rl_thread_bind(H->run.t);
    const rl_window_backend *b = rl_window_backend_current();
    if (b && b->present_rgb) {
        H->win = b->open(H->p->title && *H->p->title ? H->p->title : "relift", W * 3, H_PX * 3);
        H->live = H->win != NULL;
    }
    if (H->win && !H->no_audio) {
        H->out = rl_audio_open(RL_GBA_AUDIO_RATE, 2);
        if (H->out)
            rl_audio_pause(H->out, false);
    }
    int r = rl_gba_run_start(&H->run);
    finish(H);
    rl_audio_close(H->out);
    H->out = NULL;
    if (H->win)
        b->close(H->win);
    if (r == RL_OK)
        return 0;
    const rl_pending *pend = &rl_common(H->run.t->ctx)->pend;
    return pend->kind == RL_PEND_EXIT_PROCESS && pend->code ? (int)pend->code : 1;
}

static const char *arg_value(int argc, char **argv, int *i)
{
    if (*i + 1 >= argc) {
        fprintf(stderr, "relift-gba: %s needs a value\n", argv[*i]);
        rl_finish_exit(2);
    }
    return argv[++*i];
}

static rl_gba *g_report_gba;

/** @brief Report peek: memory regions only (no I/O), through rl_gba_peek. */
static bool report_peek(uint64_t a, void *out, size_t n)
{
    if (!g_report_gba || a > 0xFFFFFFFFull || n > 0x100000000ull - a)
        return false;
    uint8_t *o = out;
    for (size_t i = 0; i < n; i++) {
        uint32_t x = (uint32_t)(a + i);
        unsigned r = x >> 24;
        if (r != 0x02 && r != 0x03 && r != 0x05 && r != 0x06 && r != 0x07 && (r < 0x08 || r > 0x0D))
            return false;
        o[i] = (uint8_t)rl_gba_peek(g_report_gba, x, 1);
    }
    return true;
}

/** @brief Report place: the GBA memory region of a. */
static void report_where(uint64_t a, char *buf, size_t n)
{
    static const char *const names[16] = { "BIOS", "unmapped", "EWRAM", "IWRAM", "I/O", "palette", "VRAM", "OAM",
                                            "cartridge ROM (wait state 0)", "cartridge ROM (wait state 0)",
                                            "cartridge ROM (wait state 1)", "cartridge ROM (wait state 1)",
                                            "cartridge ROM (wait state 2)", "cartridge ROM (wait state 2)",
                                            "cartridge save", "cartridge save" };
    if (a > 0xFFFFFFFFull || (a >> 24) > 0x0F)
        snprintf(buf, n, "unmapped");
    else
        snprintf(buf, n, "%s", names[a >> 24]);
}

static const rl_report_guest g_report_guest = { report_peek, report_where, 0, NULL };

/** @brief Tells stop reports the machine: the ROM and its two mirrors (wait states 1 and 2) as module rom, the RAMs as modules of their own. */
static void report_machine(rl_gba *g, const rl_gba_program *p)
{
    g_report_gba = g;
    rl_report_set_guest(&g_report_guest);
    rl_report_info("guest", "gba");
    rl_report_module("rom", 0x08000000u, p->rom_len, NULL);
    rl_report_module("rom", 0x0A000000u, p->rom_len, NULL);
    rl_report_module("rom", 0x0C000000u, p->rom_len, NULL);
    rl_report_module("ewram", 0x02000000u, 0x40000u, NULL);
    rl_report_module("iwram", 0x03000000u, 0x8000u, NULL);
}

int rl_gba_main(const rl_gba_program *p, int argc, char **argv)
{
    static host H;
    memset(&H, 0, sizeof H);
    H.p = p;
    const char *save = NULL;
#if defined(_WIN32)
    char save_arg[RL_FILE_SAVE_PATH_CAP];
#endif
    bool no_save = false, headless = false;
    rl_gba_declare_settings();
    rl_touchpad_declare(rl_gba_touchpad());
    {
        char id[64];
        if (rl_gba_game_id(p->rom, p->rom_len, id, sizeof id))
            rl_settings_set_game(id);
    }
    rl_settings_args(argc, argv);
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "--headless"))
            headless = true;
        else if (!strcmp(a, "--frames"))
            H.stop_frames = (uint32_t)strtoul(arg_value(argc, argv, &i), NULL, 10);
        else if (!strcmp(a, "--png"))
            H.png = arg_value(argc, argv, &i);
        else if (!strcmp(a, "--png-dir"))
            H.png_dir = arg_value(argc, argv, &i);
        else if (!strcmp(a, "--png-every"))
            H.png_every = (uint32_t)strtoul(arg_value(argc, argv, &i), NULL, 10);
        else if (!strcmp(a, "--dump"))
            H.dump = arg_value(argc, argv, &i);
        else if (!strcmp(a, "--save")) {
            save = arg_value(argc, argv, &i);
#if defined(_WIN32)
            if (!rl_file_save_cli_path(save_arg, sizeof save_arg, save))
                return 2;
            save = save_arg;
#endif
        } else if (!strcmp(a, "--wav"))
            H.wav = arg_value(argc, argv, &i);
        else if (!strcmp(a, "--no-audio"))
            H.no_audio = true;
        else if (!strcmp(a, "--no-save"))
            no_save = true;
        else if (!strcmp(a, "--stats"))
            H.stats = true;
        else if (!strncmp(a, "--relift-", 9))
            i += strchr(a, '=') ? 0 : 1;
        else {
            fprintf(stderr, "relift-gba: unknown option %s\n", a);
            return 2;
        }
    }
    if (H.png_dir && !H.png_every)
        H.png_every = 1;
    static const rl_guest_desc guest = {.name = "gba", .page_size = 0x1000, .address_bits = 32, .tick_hz = RL_GBA_HZ};
    if (rl_core_init(&guest, rl_arm32_cpu()) != 0)
        return 1;
    if (rl_units_register(p->units, p->unit_count) != 0) {
        fprintf(stderr, "relift-gba: the lifted units do not match this runtime\n");
        return 1;
    }
    rl_ports_declare(rl_gba_ports, rl_gba_ports_count);
    if (rl_touchpad_wanted())
        rl_ports_declare(rl_gba_ports_touchpad, rl_gba_ports_touchpad_count);
    rl_ports_bind_defaults();
    rl_gba_save_info si = rl_gba_save_detect(p->rom, p->rom_len);
    rl_gba_cart cart = {.rom = p->rom, .rom_len = p->rom_len, .save = si.kind, .flash_id = si.flash_id};
    rl_gba *g = rl_gba_create(&cart);
    if (!g || rl_gba_run_init(&H.run, g) != 0) {
        fprintf(stderr, "relift-gba: cannot create the machine\n");
        return 1;
    }
    report_machine(g, p);
    H.run.variants = p->variants;
    H.run.variant_count = p->variant_count;
    if (!no_save && si.kind != RL_GBA_SAVE_NONE) {
        if (save)
            snprintf(H.save, sizeof H.save, "%s", save);
        else if (p->save && *p->save)
            snprintf(H.save, sizeof H.save, "%s", p->save);
        else if (p->rom_path && *p->rom_path && !rl_gba_save_path(H.save, sizeof H.save, p->rom_path))
            H.save[0] = 0;
    }
    if (H.save[0] && rl_gba_save_read(g, H.save) < 0) {
        rl_log(RL_LOG_WARN, "gba", "could not load the save %s; leaving it untouched", H.save);
        H.save[0] = 0;
    }
    rl_gba_set_frame_hook(g, on_frame, &H);
    H.run.check = on_check;
    H.run.check_user = &H;
    if (headless)
        rl_settings_set("video", "headless");
    rl_window_set_events(on_window, &H);
    int r = rl_window_main(run_body, &H);
    rl_window_set_events(NULL, NULL);
    rl_gba_run_free(&H.run);
    rl_gba_destroy(g);
    return r;
}
