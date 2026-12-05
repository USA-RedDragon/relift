/**
 * @file devcmp.c
 * @brief Device comparison against the rustyboi oracle (check/oracle/rustyboi).
 *
 *   gb_devcmp [--model dmg|cgb|cgbe|agb|mgb] [--frames N] [--skew DOTS] ROM...
 *
 * For each ROM two oracle machines run the same frames: N on rustyboi's own
 * CPU, X on the test SM83 (sm83.c) through the external-CPU calls, every
 * access of X recorded as it is issued. After every instruction the
 * registers and the dot count must match; at every frame boundary the
 * device state (rbo_state) and the presented frame must match. This checks
 * the test CPU and the access stream the device comparisons replay. --skew
 * adds DOTS to every body X ends, which must be caught (the self-check).
 * Exit status 0 when every ROM matches, 1 on a difference, 2 on a usage or
 * file error.
 */
#include "rbo.h"
#include "sm83.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct counts {
    uint64_t steps, bodies, controls, boundaries, reads, writes, internals;
} counts;

typedef struct ext {
    rbo *h;
    counts n;
} ext;

static uint8_t x_read(void *c, uint16_t a)
{
    ext *x = c;
    x->n.reads++;
    return rbo_read(x->h, a);
}

static void x_write(void *c, uint16_t a, uint8_t v)
{
    ext *x = c;
    x->n.writes++;
    rbo_write(x->h, a, v);
}

static void x_internal(void *c)
{
    ext *x = c;
    x->n.internals++;
    rbo_internal(x->h);
}

static void x_idu(void *c, uint16_t pre)
{
    ext *x = c;
    rbo_idu(x->h, pre);
}

static uint8_t *load(const char *path, size_t *n)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return NULL;
    fseek(f, 0, SEEK_END);
    long len = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *b = len > 0 ? malloc((size_t)len) : NULL;
    if (b && fread(b, 1, (size_t)len, f) != (size_t)len) {
        free(b);
        b = NULL;
    }
    fclose(f);
    *n = (size_t)len;
    return b;
}

/** @brief One instruction of x on the test CPU. */
static void step_ext(ext *x, uint32_t skew)
{
    int32_t op = rbo_begin(x->h);
    if (op < 0) {
        x->n.boundaries++;
        return;
    }
    if (tsm83_is_control((uint8_t)op)) {
        rbo_control(x->h, (uint8_t)op);
        x->n.controls++;
        return;
    }
    rbo_regs r;
    rbo_get_regs(x->h, &r);
    tsm83_regs t;
    memcpy(&t, &r, sizeof t);
    tsm83_bus bus = {x_read, x_write, x_internal, x_idu, x};
    int total = tsm83_body(&bus, &t, (uint8_t)op);
    memcpy(&r, &t, sizeof r);
    rbo_set_regs(x->h, &r);
    rbo_end(x->h, (uint32_t)total + skew);
    x->n.bodies++;
}

static int regs_eq(const rbo_regs *a, const rbo_regs *b)
{
    return a->a == b->a && a->f == b->f && a->b == b->b && a->c == b->c && a->d == b->d && a->e == b->e && a->h == b->h &&
           a->l == b->l && a->pc == b->pc && a->sp == b->sp && a->ime == b->ime;
}

/** @brief The first difference of two states, or NULL. */
static const char *state_diff(const rbo_state_t *a, const rbo_state_t *b, unsigned *at)
{
    *at = 0;
#define CMP(field, name)                                                                                                       \
    do {                                                                                                                       \
        const uint8_t *pa = (const uint8_t *)&a->field, *pb = (const uint8_t *)&b->field;                                      \
        for (unsigned i = 0; i < sizeof a->field; i++)                                                                         \
            if (pa[i] != pb[i]) {                                                                                              \
                *at = i;                                                                                                       \
                return name;                                                                                                   \
            }                                                                                                                  \
    } while (0)
    CMP(now, "now");
    CMP(master_cc, "master cc");
    CMP(div_counter, "timer counter");
    CMP(ime_delay, "EI delay");
    CMP(double_speed, "double speed");
    CMP(rom_bank, "ROM bank");
    CMP(rom_bank0, "ROM bank 0");
    CMP(io, "I/O");
    CMP(wram, "WRAM");
    CMP(vram, "VRAM");
    CMP(oam, "OAM");
    CMP(bg_palette, "BG palette");
    CMP(obj_palette, "OBJ palette");
#undef CMP
    return NULL;
}

/** @brief Compares the device state and the presented frame; 1 (reported) on a difference. */
static int frame_check(const char *path, rbo *a, rbo *b, uint64_t steps)
{
    static rbo_state_t sa, sb;
    rbo_state(a, &sa);
    rbo_state(b, &sb);
    unsigned at;
    const char *what = state_diff(&sa, &sb, &at);
    if (!what && rbo_present_hash(a) != rbo_present_hash(b))
        what = "frame";
    if (!what)
        return 0;
    printf("%s: step %llu cc=%llu: %s differs at byte %u\n", path, (unsigned long long)steps, (unsigned long long)sa.now, what, at);
    return 1;
}

static int compare(const char *path, uint32_t model, uint64_t frames, uint32_t skew)
{
    size_t len = 0;
    uint8_t *rom = load(path, &len);
    if (!rom) {
        printf("%s: cannot read\n", path);
        return 2;
    }
    rbo *nat = rbo_new(model, rom, len, 0);
    ext x = {rbo_new(model, rom, len, 0), {0}};
    if (!nat || !x.h) {
        printf("%s: SKIP (not a cartridge)\n", path);
        rbo_free(nat);
        rbo_free(x.h);
        free(rom);
        return 0;
    }
    uint64_t start = rbo_now(nat), end = start + frames * 70224u, next = start + 70224u, limit = frames * 70224u / 2 + 1000;
    int bad = 0, stalled = 0;
    while (!bad && rbo_now(nat) < end) {
        if (x.n.steps >= limit) {
            stalled = 1;
            break;
        }
        rbo_step_native(nat);
        step_ext(&x, skew);
        x.n.steps++;
        rbo_regs ra, rb;
        rbo_get_regs(nat, &ra);
        rbo_get_regs(x.h, &rb);
        uint64_t ca = rbo_now(nat), cb = rbo_now(x.h);
        if (!regs_eq(&ra, &rb) || ca != cb) {
            printf("%s: step %llu: native pc=%04x cc=%llu, test CPU pc=%04x cc=%llu\n", path, (unsigned long long)x.n.steps, ra.pc,
                   (unsigned long long)ca, rb.pc, (unsigned long long)cb);
            bad = 1;
            break;
        }
        if (ca >= next) {
            next += 70224u;
            bad = frame_check(path, nat, x.h, x.n.steps);
        }
    }
    if (!bad)
        bad = frame_check(path, nat, x.h, x.n.steps);
    if (!bad)
        printf("%s: OK %llu frames%s, %llu steps (%llu bodies, %llu control, %llu boundary), %llu reads, %llu writes, %llu internal\n",
               path, (unsigned long long)frames, stalled ? " (the clock stopped)" : "", (unsigned long long)x.n.steps, (unsigned long long)x.n.bodies,
               (unsigned long long)x.n.controls, (unsigned long long)x.n.boundaries, (unsigned long long)x.n.reads,
               (unsigned long long)x.n.writes, (unsigned long long)x.n.internals);
    rbo_free(nat);
    rbo_free(x.h);
    free(rom);
    return bad;
}

static int model_code(const char *s, uint32_t *out)
{
    static const struct {
        const char *name;
        uint32_t code;
    } t[] = {{"dmg", 0}, {"cgb", 1}, {"cgbe", 2}, {"agb", 3}, {"mgb", 4}, {"cgbb", 5}, {"dmg0", 6}, {"sgb", 7}, {"sgb2", 8}, {"cgb0", 9}};
    for (size_t i = 0; i < sizeof t / sizeof t[0]; i++)
        if (strcmp(s, t[i].name) == 0) {
            *out = t[i].code;
            return 0;
        }
    return -1;
}

int main(int argc, char **argv)
{
    uint32_t model = 1, skew = 0;
    uint64_t frames = 60;
    int i = 1, rc = 0, roms = 0;
    for (; i < argc; i++) {
        if (strcmp(argv[i], "--model") == 0 && i + 1 < argc) {
            if (model_code(argv[++i], &model) != 0) {
                fprintf(stderr, "gb_devcmp: unknown model %s\n", argv[i]);
                return 2;
            }
        } else if (strcmp(argv[i], "--frames") == 0 && i + 1 < argc) {
            frames = strtoull(argv[++i], NULL, 10);
        } else if (strcmp(argv[i], "--skew") == 0 && i + 1 < argc) {
            skew = (uint32_t)strtoul(argv[++i], NULL, 10);
        } else {
            int r = compare(argv[i], model, frames, skew);
            rc = r > rc ? r : rc;
            roms++;
        }
    }
    if (roms == 0) {
        fprintf(stderr, "usage: gb_devcmp [--model dmg|cgb|cgbe|agb|mgb] [--frames N] [--skew DOTS] ROM...\n");
        return 2;
    }
    return rc;
}
