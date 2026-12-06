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
 * empty. With RELIFT_PS1_SIO_TRACE set, each SIO0 byte goes to that file as
 * a line "out in ack" (hex, hex, decimal cycles from the byte's start to
 * the /ACK, 0 for none). With RELIFT_PS1_MDEC_TRACE set, each MDEC word
 * goes to that file as a line "kind word offset" (kind 0 a command taken,
 * 1 a word the CPU read, 2 a word DMA1 read with its RAM offset in words).
 * With RELIFT_PS1_TIME_LIMIT=n, the run reports and ends after n seconds.
 */
#include "ps1run.h"

#include "png.h"

#include <stdio.h>
#include <stdlib.h>
#include <pthread.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>

extern const rl_unit rl_unit_ps1;

static rl_ps1 *g_m;
static FILE *g_audio;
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
}
static const char *g_shot;

/** @brief Writes the displayed picture as a PNG at g_shot and as raw RGB next to it. */
static void screenshot(void)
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
    if (!rl_png_write_rgb(g_shot, w, h, rgba, (size_t)w * 4u, false))
        return;
    char raw[1024];
    snprintf(raw, sizeof raw, "%s.rgb", g_shot);
    FILE *o = fopen(raw, "wb");
    if (!o)
        return;
    fwrite(rgb, 3, (size_t)w * h, o);
    fclose(o);
    printf("display: %ux%u\n", w, h);
}

static void report(void)
{
    uint32_t v[3] = {0, 0, 0};
    for (int i = 0; i < 3; i++)
        rl_ps1_read(g_m, 0x1F801000u + 4u * (uint32_t)i, 4, &v[i]);
    printf("run: %u %u 0x%X\n", v[0], v[1], v[2]);
    if (g_audio) {
        rl_ps1_spu_samples(g_m, NULL, 0);
        fflush(g_audio);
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
    rl_units_reset();
    const rl_unit *list[] = {&rl_unit_ps1};
    if (rl_units_register(list, 1) != 0)
        return 4;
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
    rl_ps1_card_format(g_card);
    rl_ps1_set_card(m, 0, g_card);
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
    g_shot = argc > 3 ? argv[3] : NULL;
    rl_at_process_exit(report);
    const char *limit = getenv("RELIFT_PS1_TIME_LIMIT");
    if (limit && atoi(limit) > 0) {
        pthread_t t;
        pthread_create(&t, NULL, time_limit, (void *)(uintptr_t)atoi(limit));
    }
    rl_ps1_run r;
    if (rl_ps1_run_init(&r, m, &x) != 0)
        return 6;
    r.stop_on = true;
    r.stop_addr = 0x1F801008u;
    r.stop_value = 0xC0FFEEu;
    rl_ps1_run_start(&r);
    report();

    rl_ps1_run_free(&r);
    if (g_audio)
        fclose(g_audio);
    rl_ps1_destroy(m);
    rl_ps1_disc_close(disc);
    return 0;
}