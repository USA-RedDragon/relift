/**
 * @file oracle_test.c
 * @brief Replays the MAME TRS-80 oracle cases of oracle_cases.h
 * (check/oracle/mame/trs80) through rl_trs80 and checks that relift agrees
 * with MAME on every access, latch, edge and frame except the counted ones,
 * where relift follows the Tandy technical reference manuals
 * (check/oracle/mame/README.md, trs80 section, lists each).
 */
#include <string.h>

#include "oracle_cases.h"
#include "oracle_replay.h"
#include "runner.h"

typedef struct {
    const rl_trs80_oracle_case *c;
    size_t at;
    bool again;
} case_src;

static const char *case_next(void *user)
{
    case_src *s = user;
    if (s->again) {
        s->again = false;
        return s->c->lines[s->at - 1];
    }
    return s->at < s->c->count ? s->c->lines[s->at++] : NULL;
}

static void case_back(void *user) { ((case_src *)user)->again = true; }

static size_t make_cas(const char *kind, uint8_t *out)
{
    size_t n = 0;
    unsigned len, seed;
    if (!strcmp(kind, "1500")) {
        for (int i = 0; i < 64; i++)
            out[n++] = 0x55;
        out[n++] = 0x7F;
        len = 48;
        seed = 3;
    } else {
        for (int i = 0; i < 32; i++)
            out[n++] = 0x00;
        out[n++] = 0xA5;
        bool fast = !strcmp(kind, "500");
        len = fast ? 40 : 20;
        seed = fast ? 1 : 2;
    }
    for (unsigned i = 0; i < len; i++)
        out[n++] = (uint8_t)(((i * 73 + seed * 29 + (i >> 3)) ^ (i * i)) & 0xFF);
    return n;
}

TEST(trs80_matches_mame_oracle_cases)
{
    static uint8_t rom[0x3800], cg[0x800], cas[128];
    rp_stub_rom(rom, sizeof rom);
    rp_stub_chargen(cg, sizeof cg);
    for (size_t k = 0; k < sizeof rl_trs80_oracle_cases / sizeof rl_trs80_oracle_cases[0]; k++) {
        const rl_trs80_oracle_case *c = &rl_trs80_oracle_cases[k];
        static rp_state r;
        memset(&r, 0, sizeof r);
        if (c->cas[0]) {
            r.cas = cas;
            r.cas_len = make_cas(c->cas, cas);
            r.level1 = c->level1;
            r.tolerance = 90703;
        }
        case_src s = {c, 0, false};
        rp_source src = {case_next, case_back, &s};
        bool ok = rp_run(&r, (rl_trs80_model)c->model, (size_t)c->ram_kb * 1024u, rom,
                         c->model == 1 ? 0x3000u : sizeof rom, cg, &src);
        CHECK(ok);
        for (int i = 0; i < RP_COUNT; i++) {
            if (r.n[i] != c->n[i] || r.diff[i] != c->diff[i])
                printf("  case %s %s: %u compared, %u differ (pinned %u, %u)\n", c->name, RP_NAMES[i], r.n[i],
                       r.diff[i], c->n[i], c->diff[i]);
            CHECK_EQ(r.n[i], c->n[i]);
            CHECK_EQ(r.diff[i], c->diff[i]);
        }
        rl_trs80_free(&r.m);
    }
}
