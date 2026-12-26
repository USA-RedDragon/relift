/**
 * @file relift-replay.c
 * @brief Replays a MAME TRS-80 oracle log (oracle.lua) through
 * runtime/guests/trs80 and counts where relift differs; the comparison is
 * runtime/guests/trs80/tests/oracle_replay.h, shared with oracle_test.c.
 *
 * usage: relift-replay MODEL RAM_KB LOG [CAS [level1]]
 * MODEL is 1, 3 or 4; the stub ROM and character generator are the ones
 * stubs.py gave MAME. REPLAY_TOLERANCE_NS widens the edge window (90703
 * for the cassette, two of MAME's 11,025 Hz samples); REPLAY_PRINT=N prints
 * the first N differences (default 40).
 */
#include <stdio.h>
#include <stdlib.h>

#include "oracle_replay.h"

typedef struct {
    FILE *f;
    char *line;
    size_t cap;
    bool again;
} file_src;

static const char *file_next(void *user)
{
    file_src *s = user;
    if (s->again) {
        s->again = false;
        return s->line;
    }
    return getline(&s->line, &s->cap, s->f) > 0 ? s->line : NULL;
}

static void file_back(void *user) { ((file_src *)user)->again = true; }

static uint8_t *load(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *b = malloc(n > 0 ? (size_t)n : 1);
    if (b && fread(b, 1, (size_t)n, f) != (size_t)n) {
        free(b);
        b = NULL;
    }
    fclose(f);
    *len = (size_t)n;
    return b;
}

int main(int argc, char **argv)
{
    if (argc < 4) {
        fprintf(stderr, "usage: relift-replay MODEL RAM_KB LOG [CAS [level1]]\n");
        return 2;
    }
    static rp_state r;
    static uint8_t rom[0x3800], cg[0x800];
    int model = atoi(argv[1]);
    rp_stub_rom(rom, sizeof rom);
    rp_stub_chargen(cg, sizeof cg);
    r.print = getenv("REPLAY_PRINT") ? atoi(getenv("REPLAY_PRINT")) : 40;
    if (getenv("REPLAY_TOLERANCE_NS"))
        r.tolerance = strtoull(getenv("REPLAY_TOLERANCE_NS"), NULL, 10);
    if (argc > 4)
        r.cas = load(argv[4], &r.cas_len);
    r.level1 = argc > 5;
    file_src s = {fopen(argv[3], "r"), NULL, 0, false};
    if (!s.f)
        return 2;
    rp_source src = {file_next, file_back, &s};
    bool ok = rp_run(&r, (rl_trs80_model)model, (size_t)atoi(argv[2]) * 1024u, rom,
                     model == 1 ? 0x3000u : sizeof rom, cg, &src);
    unsigned total = 0, dtotal = 0;
    for (int k = 0; k < RP_COUNT; k++) {
        printf("T %s %u differ %u\n", RP_NAMES[k], r.n[k], r.diff[k]);
        total += r.n[k];
        dtotal += r.diff[k];
    }
    printf("TOTAL %u differ %u (matched edges within %lu ns)%s\n", total, dtotal, (unsigned long)r.max_edge_dt,
           ok ? "" : " LOG ERROR");
    rl_trs80_free(&r.m);
    return ok ? 0 : 1;
}
