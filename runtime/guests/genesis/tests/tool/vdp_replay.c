/**
 * @file vdp_replay.c
 * @brief Replays a sega-oracle vdp.tsv (--vdp-log) into relift's VDP and
 * compares it with ares: every port read's value, every DMA source address
 * and every frame's picture CRC.
 *
 * Each access is applied at the logged VDP clock minus one, so relift's
 * VDP has done exactly the slots ares had done (ares logs the end of the
 * slot it is about to do). A 68000-to-VDP DMA takes its source words from
 * the log. Reads compare all bits but the 68000 open-bus bits 10-15 and the
 * sprite overflow bit 6 of the status (ares never sets it). A frame row
 * runs the VDP to its clock and compares the CRC of the active picture;
 * interlaced frames (CRC 0) are skipped. A frame with no active lines
 * (a short frame after a V28/V30 switch) has no picture on hardware: ares
 * presents a blank buffer, relift holds the previous picture, so such a
 * frame is checked to be unchanged instead of compared. Rows after the last frame are
 * left out, as the oracle stops part way through them.
 *
 * Usage: genesis_vdp_replay [--pal] [--max-report N] [--dump N FILE] vdp.tsv
 * (--dump writes the words of frame N, little endian, row by row)
 * Prints one summary line: frames compared, matched, the first mismatching
 * frame, reads compared and mismatched, DMA source reads and mismatches.
 * Exits 0 when every compared frame matched.
 */
#include "vdp.h"

#include "crc32.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct ev {
    char kind;
    uint64_t clock;
    uint32_t a, d, w, h;
} ev;

static md_vdp v;
static ev *evs;
static size_t nev;
static size_t dma_at;
static uint64_t dma_reads, dma_bad;
static uint32_t my_crc, my_prev_crc;
static bool my_held;
static uint64_t my_frames;
static unsigned max_report = 10;
static unsigned reported;
static uint64_t dump_frame = UINT64_MAX;
static const char *dump_path;

static void on_frame(void *user)
{
    (void)user;
    static uint8_t buf[MD_VDP_W * 240 * 2];
    uint32_t w = v.latch.width ? 320u : 256u;
    uint32_t h = v.pal ? (v.io.overscan ? 240u : 224u) : 224u;
    my_frames++;
    my_prev_crc = my_crc;
    my_held = v.last_rows_drawn == 0;
    if (my_frames - 1 == dump_frame && dump_path) {
        FILE *d = fopen(dump_path, "wb");
        for (uint32_t y = 0; d && y < h; y++)
            fwrite(&v.pixels[y * MD_VDP_W], 2, w, d);
        if (d)
            fclose(d);
    }
    if (v.latch.interlace) {
        my_crc = 0;
        return;
    }
    size_t n = 0;
    for (uint32_t y = 0; y < h; y++)
        for (uint32_t x = 0; x < w; x++) {
            uint16_t p = v.pixels[y * MD_VDP_W + x];
            buf[n++] = (uint8_t)p;
            buf[n++] = (uint8_t)(p >> 8);
        }
    my_crc = rl_crc32(0, buf, n);
}

static uint16_t dma_read(void *user, uint64_t now, uint32_t addr)
{
    (void)user;
    (void)now;
    while (dma_at < nev && evs[dma_at].kind != 'd')
        dma_at++;
    if (dma_at >= nev)
        return 0;
    dma_reads++;
    if (dma_at >= nev) {
        dma_bad++;
        return 0;
    }
    const ev *e = &evs[dma_at++];
    if ((e->a & 0xFFFFFEu) != (addr & 0xFFFFFEu)) {
        dma_bad++;
        if (reported++ < max_report)
            fprintf(stderr, "dma source %06" PRIx32 " where ares read %06" PRIx32 " at %" PRIu64 "\n", addr, e->a, e->clock);
    }
    return (uint16_t)e->d;
}

static int load(const char *path)
{
    FILE *f = fopen(path, "r");
    if (!f) {
        perror(path);
        return -1;
    }
    size_t cap = 1 << 16;
    evs = malloc(cap * sizeof *evs);
    char line[256];
    while (evs && fgets(line, sizeof line, f)) {
        ev e = {0};
        char k;
        unsigned long long c;
        unsigned a = 0, d = 0, w = 0, h = 0;
        if (line[0] == 'f') {
            if (sscanf(line, "%c %llu %x %u %u", &k, &c, &a, &w, &h) != 5)
                continue;
        } else if (sscanf(line, "%c %llu %x %x", &k, &c, &a, &d) != 4) {
            continue;
        }
        e.kind = k;
        e.clock = c;
        e.a = a;
        e.d = d;
        e.w = w;
        e.h = h;
        if (nev == cap) {
            cap *= 2;
            ev *n = realloc(evs, cap * sizeof *evs);
            if (!n) {
                free(evs);
                evs = NULL;
                break;
            }
            evs = n;
        }
        evs[nev++] = e;
    }
    fclose(f);
    return evs ? 0 : -1;
}

static uint16_t read_mask(uint32_t port)
{
    if (port >= 4 && port < 8)
        return 0x03BFu;
    return 0xFFFFu;
}

int main(int argc, char **argv)
{
    bool pal = false;
    const char *path = NULL;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--pal"))
            pal = true;
        else if (!strcmp(argv[i], "--dump") && i + 2 < argc) {
            dump_frame = strtoull(argv[++i], NULL, 0);
            dump_path = argv[++i];
        } else if (!strcmp(argv[i], "--max-report") && i + 1 < argc)
            max_report = (unsigned)strtoul(argv[++i], NULL, 0);
        else
            path = argv[i];
    }
    if (!path) {
        fprintf(stderr, "usage: genesis_vdp_replay [--pal] [--max-report N] [--dump N FILE] vdp.tsv\n");
        return 2;
    }
    if (load(path))
        return 2;
    v.on_frame = on_frame;
    v.dma_read = dma_read;
    md_vdp_reset(&v, pal);
    uint64_t now = 0;
    uint64_t frames = 0, matched = 0, skipped = 0, held = 0, held_bad = 0, first_bad = UINT64_MAX;
    uint64_t reads = 0, reads_bad = 0, late = 0;
    size_t end = nev;
    while (end && evs[end - 1].kind != 'f')
        end--;
    for (size_t i = 0; i < end; i++) {
        const ev *e = &evs[i];
        uint64_t at = e->clock ? e->clock - 1 : 0;
        if (e->kind == 'd')
            continue;
        if (e->kind == 'f') {
            md_vdp_run(&v, e->clock);
            if (now < e->clock)
                now = e->clock;
            if (e->a == 0) {
                skipped++;
                continue;
            }
            if (my_held) {
                held++;
                if (my_crc != my_prev_crc) {
                    held_bad++;
                    if (reported++ < max_report)
                        fprintf(stderr, "frame %" PRIu64 ": no rows drawn but the picture changed\n", frames + skipped + held - 1);
                }
                continue;
            }
            frames++;
            if (my_crc == e->a) {
                matched++;
            } else {
                if (first_bad == UINT64_MAX)
                    first_bad = frames - 1 + skipped + held;
                if (reported++ < max_report)
                    fprintf(stderr, "frame %" PRIu64 ": crc %08" PRIx32 " where ares has %08" PRIx32 "\n", frames - 1 + skipped, my_crc, e->a);
            }
            continue;
        }
        if (now < at)
            now = at;
        else if (now > at)
            late++;
        if (e->kind == 'a') {
            md_vdp_run(&v, now);
            md_vdp_ack(&v, e->a);
        } else if (e->kind == 'w') {
            md_vdp_write(&v, &now, e->a, (uint16_t)e->d);
        } else if (e->kind == 'r') {
            uint16_t got = md_vdp_read(&v, &now, e->a, 0);
            reads++;
            uint16_t m = read_mask(e->a);
            if ((got & m) != (e->d & m)) {
                reads_bad++;
                if (reported++ < max_report)
                    fprintf(stderr, "read port %02" PRIx32 " at %" PRIu64 ": %04x where ares read %04" PRIx32 "\n", e->a, e->clock, got, e->d);
            }
        }
    }
    printf("frames %" PRIu64 " matched %" PRIu64 " skipped %" PRIu64 " held %" PRIu64 " held_bad %" PRIu64 " first_bad %" PRId64 " reads %" PRIu64 " bad %" PRIu64
           " dma %" PRIu64 " bad %" PRIu64 " late %" PRIu64 " my_frames %" PRIu64 "\n",
           frames, matched, skipped, held, held_bad, first_bad == UINT64_MAX ? (int64_t)-1 : (int64_t)first_bad, reads, reads_bad, dma_reads,
           dma_bad, late, my_frames);
    free(evs);
    return frames && matched == frames && !held_bad ? 0 : 1;
}
