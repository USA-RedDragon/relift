/**
 * @file harness.c
 * @brief The end-to-end harness of the PS1 tests: loads the PS-EXE named by
 * argv[1] into the machine, inserts the disc whose cue sheet argv[2] names
 * if given, registers the lifted unit, runs it until it stores the
 * marker 0xC0FFEE to 0x1F801008, then prints the three words it stored at
 * 0x1F801000, 0x1F801004 and 0x1F801008 (the memory control registers hold
 * what the program writes there). With a third argument, writes the
 * displayed picture there as a PNG and as raw RGB (the path plus ".rgb").
 * With RELIFT_PS1_SPU_OUT set, the SPU's 44100 Hz frames go to that file as
 * 16-bit little-endian stereo pairs. A digital pad with no button held is
 * on port 1 and a freshly formatted memory card in slot 1; ports 2 are
 * empty. Optional argv[4] and argv[5] instead specify persistent card paths
 * ('-' for no card; an empty argv[4] keeps the default in-memory card).
 * argv[6] initializes guest $a0 for multi-phase fixtures, and argv[7] can
 * detach and reinsert the default in-memory card at the specified vblank.
 * With RELIFT_PS1_SIO_TRACE set, each SIO0 byte goes to that file as
 * a line "out in ack" (hex, hex, decimal cycles from the byte's start to
 * the /ACK, 0 for none). With RELIFT_PS1_MDEC_TRACE set, each MDEC word
 * goes to that file as a line "kind word offset" (kind 0 a command taken,
 * 1 a word the CPU read, 2 a word DMA1 read with its RAM offset in words).
 * With RELIFT_PS1_TIME_LIMIT=n, the run reports and ends after n seconds.
 * With RELIFT_PS1_FRAME_LIMIT=n, it ends at the nth vertical blank (the
 * deterministic bound the ps1-tests suite runs use), and with
 * RELIFT_PS1_VRAM_OUT=<file> the report writes all of VRAM there (1024 x 512
 * little-endian 16-bit words).
 */
#include "ps1run.h"
#include "cards.h"

#include "png.h"

#include <stdio.h>
#include <stdlib.h>
#include <pthread.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>

extern const rl_unit rl_unit_ps1;

static rl_ps1 *g_m;
static rl_ps1_cards *g_cards;
static FILE *g_audio;
static unsigned long g_samples;
static FILE *g_sio;
static FILE *g_mdec;

/** @brief Writes an MDEC word to the RELIFT_PS1_MDEC_TRACE file. */
static void mdec_trace(void *user, uint32_t kind, uint32_t word, int32_t offset)
{
    (void)user;
    fprintf(g_mdec, "%u %08x %d\n", kind, word, offset);
    fflush(g_mdec);
}
static uint8_t g_card[RL_PS1_CARD_SIZE];

/** @brief Writes an SIO0 byte to the RELIFT_PS1_SIO_TRACE file. */
static void sio_trace(void *user, uint8_t out, uint8_t in, uint32_t ack)
{
    (void)user;
    fprintf(g_sio, "%02x %02x %u\n", out, in, ack);
    fflush(g_sio);
}

/** @brief Writes an SPU frame to the RELIFT_PS1_SPU_OUT file as two little-endian 16-bit samples. */
static void audio(void *user, int16_t l, int16_t r)
{
    (void)user;
    int16_t f[2] = {l, r};
    fwrite(f, sizeof f, 1, g_audio);
    g_samples++;
}
static uint64_t g_frame_limit, g_reinsert_frame;
static FILE *g_frame_log;

static void log_frame(uint64_t frame)
{
    static uint8_t rgb[640 * 480 * 3];
    uint32_t width, height;
    rl_ps1_display(g_m, rgb, &width, &height);
    size_t pixels = (size_t)width * height;
    uint64_t luma = 0;
    uint32_t hash = 2166136261u;
    for (size_t i = 0; i < pixels * 3; i += 3) {
        luma += (299u * rgb[i] + 587u * rgb[i + 1] + 114u * rgb[i + 2]) / 1000u;
        for (size_t j = 0; j < 3; ++j)
            hash = (hash ^ rgb[i + j]) * 16777619u;
    }
    fprintf(g_frame_log, "%llu %llu %ux%u %.3f %08x\n", (unsigned long long)frame,
            (unsigned long long)rl_ps1_vblank_cycle(g_m), width, height,
            pixels ? (double)luma / (double)pixels : 0.0, hash);
    fflush(g_frame_log);
}

static const char *g_shot;
static const char *g_shot_frames;
static const char *g_shot_prefix;

/** @brief Writes the displayed picture as a PNG at g_shot and as raw RGB next to it. */
static void screenshot_to(const char *path)
{
    static uint8_t rgb[640 * 480 * 3];
    uint32_t w = 0, h = 0;
    rl_ps1_display(g_m, rgb, &w, &h);
    static uint8_t rgba[640 * 480 * 4];
    for (uint32_t i = 0; i < w * h; i++) {
        rgba[i * 4] = rgb[i * 3];
        rgba[i * 4 + 1] = rgb[i * 3 + 1];
        rgba[i * 4 + 2] = rgb[i * 3 + 2];
        rgba[i * 4 + 3] = 0xFF;
    }
    if (!rl_png_write_rgb(path, w, h, rgba, (size_t)w * 4u, false))
        return;
    char raw[1024];
    snprintf(raw, sizeof raw, "%s.rgb", path);
    FILE *o = fopen(raw, "wb");
    if (!o)
        return;
    fwrite(rgb, 3, (size_t)w * h, o);
    fclose(o);
    printf("display: %ux%u\n", w, h);
}

static void screenshot(void) { screenshot_to(g_shot); }

/** @brief RELIFT_PS1_SHOT_FRAMES (a comma list of vertical blank counts) and RELIFT_PS1_SHOT_PREFIX: a picture at each, and a line of the frame and the SPU frames made so far. */
static void on_vblank(void *user, uint64_t n)
{
    (void)user;
    if (g_frame_log)
        log_frame(n);
    if (n == g_reinsert_frame) {
        rl_ps1_set_card(g_m, 0, NULL);
        rl_ps1_set_card(g_m, 0, g_card);
    }
    if (g_frame_limit && n >= g_frame_limit)
        rl_process_exit(0);
    if (!g_shot_frames || !g_shot_prefix)
        return;
    char key[32];
    snprintf(key, sizeof key, ",%llu,", (unsigned long long)n);
    char *list = malloc(strlen(g_shot_frames) + 3);
    sprintf(list, ",%s,", g_shot_frames);
    if (strstr(list, key)) {
        char path[1024];
        snprintf(path, sizeof path, "%s%llu.png", g_shot_prefix, (unsigned long long)n);
        if (g_audio)
            rl_ps1_spu_samples(g_m, NULL, 0);
        screenshot_to(path);
        fprintf(stderr, "shot frame %llu samples %lu\n", (unsigned long long)n, g_samples);
    }
    free(list);
}

static void report(void)
{
    if (g_cards && !rl_ps1_cards_flush(g_cards))
        fprintf(stderr, "test card flush failed\n");
    uint32_t v[3] = {0, 0, 0};
    for (int i = 0; i < 3; i++)
        rl_ps1_read(g_m, 0x1F801000u + 4u * (uint32_t)i, 4, &v[i]);
    printf("run: %u %u 0x%X\nframes: %llu\n", v[0], v[1], v[2], (unsigned long long)rl_ps1_vblanks(g_m));
    if (g_audio) {
        rl_ps1_spu_samples(g_m, NULL, 0);
        fflush(g_audio);
    }
    const char *vram = getenv("RELIFT_PS1_VRAM_OUT");
    if (vram && *vram) {
        FILE *o = fopen(vram, "wb");
        if (o) {
            fwrite(rl_ps1_vram(g_m), 2, 1024u * 512u, o);
            fclose(o);
        }
    }
    if (g_shot)
        screenshot();
    fflush(stdout);
}

/** @brief RELIFT_PS1_TIME_LIMIT seconds: ends the process through its exit path (which reports) for a program that never stores the marker. */
static void *time_limit(void *arg)
{
    sleep((unsigned)(uintptr_t)arg);
    rl_process_exit(0);
    return NULL;
}

static const rl_guest_desc guest = {.name = "ps1", .page_size = 0x1000, .address_bits = 32, .tick_hz = 33868800};

int main(int argc, char **argv)
{
    if (argc < 2)
        return 2;
    FILE *f = fopen(argv[1], "rb");
    if (!f)
        return 2;
    static uint8_t bytes[1 << 20];
    size_t len = fread(bytes, 1, sizeof bytes, f);
    fclose(f);
    if (rl_core_init(&guest, rl_r3000a_cpu()) != 0)
        return 3;
    rl_ps1 *m = rl_ps1_create();
    rl_ps1_exe x;
    if (!m || !rl_ps1_load_exe(m, bytes, len, &x))
        return 5;
    rl_ps1_disc *disc = NULL;
    if (argc > 2 && strcmp(argv[2], "-") != 0) {
        char err[256];
        disc = rl_ps1_disc_open_cue(argv[2], err, sizeof err);
        if (!disc) {
            fprintf(stderr, "%s\n", err);
            return 7;
        }
    }
    rl_ps1_set_disc(m, disc);
    g_m = m;
    const char *spu_out = getenv("RELIFT_PS1_SPU_OUT");
    if (spu_out && *spu_out) {
        g_audio = fopen(spu_out, "wb");
        if (!g_audio)
            return 10;
        rl_ps1_set_spu_sink(m, audio, NULL);
    }
    rl_ps1_set_pad(m, 0, true, 0);
    if (argc > 5 && *argv[4]) {
        const char *slot0 = strcmp(argv[4], "-") ? argv[4] : NULL;
        const char *slot1 = strcmp(argv[5], "-") ? argv[5] : NULL;
        g_cards = rl_ps1_cards_open(m, slot0, slot1);
        if (!g_cards)
            return 13;
        if (!slot0)
            rl_ps1_set_card(m, 0, NULL);
        if (!slot1)
            rl_ps1_set_card(m, 1, NULL);
    } else {
        rl_ps1_card_format(g_card);
        rl_ps1_set_card(m, 0, g_card);
    }
    const char *sio_out = getenv("RELIFT_PS1_SIO_TRACE");
    if (sio_out && *sio_out) {
        g_sio = fopen(sio_out, "w");
        if (!g_sio)
            return 11;
        rl_ps1_set_sio_trace(m, sio_trace, NULL);
    }
    const char *mdec_out = getenv("RELIFT_PS1_MDEC_TRACE");
    if (mdec_out && *mdec_out) {
        g_mdec = fopen(mdec_out, "w");
        if (!g_mdec)
            return 12;
        rl_ps1_set_mdec_trace(m, mdec_trace, NULL);
    }
    g_shot = argc > 3 && strcmp(argv[3], "-") ? argv[3] : NULL;
    g_shot_frames = getenv("RELIFT_PS1_SHOT_FRAMES");
    g_shot_prefix = getenv("RELIFT_PS1_SHOT_PREFIX");
    const char *fl = getenv("RELIFT_PS1_FRAME_LIMIT");
    if (fl && atoi(fl) > 0)
        g_frame_limit = (uint64_t)atoll(fl);
    if (!g_cards && argc > 7)
        g_reinsert_frame = strtoull(argv[7], NULL, 0);
    const char *frame_log = getenv("RELIFT_PS1_FRAME_LOG");
    if (frame_log && *frame_log) {
        g_frame_log = fopen(frame_log, "w");
        if (!g_frame_log)
            return 14;
    }
    if (g_frame_log || g_frame_limit || g_reinsert_frame || (g_shot_frames && g_shot_prefix))
        rl_ps1_set_vblank_hook(m, on_vblank, NULL);
    rl_at_process_exit(report);
    const char *limit = getenv("RELIFT_PS1_TIME_LIMIT");
    if (limit && atoi(limit) > 0) {
        pthread_t t;
        pthread_create(&t, NULL, time_limit, (void *)(uintptr_t)atoi(limit));
    }
    rl_ps1_run r;
    if (rl_ps1_run_unit(&r, m, &x, &rl_unit_ps1) != 0)
        return 6;
    if (argc > 6)
        r.c->r[4] = (uint32_t)strtoul(argv[6], NULL, 0);
    r.stop_on = true;
    r.stop_addr = 0x1F801008u;
    r.stop_value = 0xC0FFEEu;
    rl_ps1_run_start(&r);
    report();

    rl_ps1_run_free(&r);
    rl_ps1_cards_close(g_cards);
    if (g_audio)
        fclose(g_audio);
    rl_ps1_destroy(m);
    rl_ps1_disc_close(disc);
    return 0;
}