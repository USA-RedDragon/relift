/**
 * @file test_prompts.c
 * @brief Button prompts: the overlay's variant of the family and inputs in use is written over the made file, and
 * written again when the binding changes.
 */
#include "runner.h"
#if defined(_WIN32)
#include <sys/utime.h>
#endif
#include <relift/input.h>
#include <relift/override.h>
#include <relift/ports.h>
#include <relift/prompts.h>
#include <relift/settings.h>

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

typedef struct {
    uint8_t b[512];
    size_t n;
} buf;

static void put(buf *o, const void *p, size_t n)
{
    memcpy(o->b + o->n, p, n);
    o->n += n;
}
static void put8(buf *o, uint8_t v) { put(o, &v, 1); }
static void put16(buf *o, uint16_t v)
{
    uint8_t b[2] = { (uint8_t)v, (uint8_t)(v >> 8) };
    put(o, b, 2);
}
static void put32(buf *o, uint32_t v)
{
    uint8_t b[4] = { (uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24) };
    put(o, b, 4);
}
static void putstr(buf *o, const char *s)
{
    put16(o, (uint16_t)strlen(s));
    put(o, s, strlen(s));
}

/** @brief A variant: family, one input (kind, half, value), its code 0xF000 + byte, one run of one byte at offset 2. */
static void variant(buf *o, uint8_t family, int kind, int half, uint16_t value, uint8_t byte)
{
    put8(o, family);
    put8(o, kind ? 1 : 0);
    if (kind) {
        put8(o, (uint8_t)kind);
        put8(o, (uint8_t)half);
        put16(o, value);
    }
    put32(o, 0xF000u + byte);
    put32(o, 1);
    put32(o, 2);
    put32(o, 1);
    put8(o, byte);
    put32(o, 0);   /* (no live runs) */
}

static const rl_control_decl controls[] = {
    { "a", RL_CONTROL_BUTTON, "gamepad:east,key:e", NULL },
};
static const rl_port_decl ports[] = { { "p1", "Test pad", 1, controls } };

static int read_byte(const char *path, long at)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return -1;
    fseek(f, at, SEEK_SET);
    int c = fgetc(f);
    fclose(f);
    return c;
}

TEST(the_bound_inputs_variant_is_written_and_follows_rebinding)
{
    rl_settings_reset();
    rl_settings_declare_runtime();
    rl_ports_reset();
    CHECK(rl_ports_declare(ports, 1));
    char made[PATH_MAX];
    char out[PATH_MAX];
    CHECK(t_mkdtemp(made, sizeof made, "rl_prompts_made_XXXXXX"));
    CHECK(t_mkdtemp(out, sizeof out, "rl_prompts_out_XXXXXX"));
    char path[PATH_MAX + 128];
    snprintf(path, sizeof path, "%s/0.bin", made);
    FILE *f = fopen(path, "wb");
    CHECK(f != NULL);
    fwrite("ABCD", 1, 4, f);
    fclose(f);

    buf o = { { 0 }, 0 };
    put(&o, "RLPROMPT", 8);
    put32(&o, 5);
    put32(&o, 1);
    putstr(&o, "Font/Icons.otf");
    putstr(&o, "0.bin");
    put32(&o, 4);
    put32(&o, 0);
    put8(&o, 0);
    put8(&o, 1);   /* (the base entry of its path) */
    put32(&o, 0);   /* (no anchors, no samples) */
    put32(&o, 0);
    put32(&o, 1);
    putstr(&o, "p1");
    put8(&o, 1);
    putstr(&o, "a");
    put8(&o, 0);
    put32(&o, 0xE040);
    put32(&o, 0xF0FF);
    put8(&o, 0);
    put32(&o, 4);
    variant(&o, RL_FAMILY_XBOX, RL_PROMPT_PAD_BUTTON, 0, RL_BTN_EAST, 'e');
    variant(&o, RL_FAMILY_XBOX, RL_PROMPT_PAD_BUTTON, 0, RL_BTN_NORTH, 'n');
    variant(&o, RL_FAMILY_XBOX, 0, 0, 0, 'x');
    variant(&o, RL_FAMILY_KEYBOARD, RL_PROMPT_KEY, 0, 8, 'k');
    CHECK(rl_prompts_load(o.b, o.n, made));
    CHECK_EQ(rl_prompts_count(), 1);

    CHECK_EQ(rl_settings_set("input.prompts", "xbox"), RL_SETTING_OK);
    CHECK_EQ(rl_prompts_install(out), 1);
    char served[PATH_MAX + 128];
    snprintf(served, sizeof served, "%s/Font/Icons.otf", out);
    CHECK_EQ(read_byte(served, 0), 'A');
    CHECK_EQ(read_byte(served, 2), 'e');

    CHECK_EQ(rl_prompts_code(0xE040), 0xF000u + 'e');
    uint32_t serial = rl_prompts_serial();
    CHECK_EQ(rl_prompts_serial(), serial);
    CHECK(rl_ports_bind("p1", "a", "gamepad:north"));
    CHECK(rl_prompts_serial() != serial);
    /* A text's code, the button's or one rewritten before, follows the binding; any other code stays. */
    CHECK_EQ(rl_prompts_code(0xE040), 0xF000u + 'n');
    CHECK_EQ(rl_prompts_code(0xF000u + 'e'), 0xF000u + 'n');
    CHECK_EQ(relift_prompts_code(0xE041), 0xE041u);
    CHECK(rl_prompts_update());
    CHECK_EQ(read_byte(served, 2), 'n');
    CHECK(!rl_prompts_update());
    /* Unchanged frames never touch the served file: its time is set back, and 100 updates keep it. */
#if defined(_WIN32)
    struct _utimbuf old = { 1000000000, 1000000000 };
    CHECK(_utime(served, &old) == 0);
#else
    struct timespec old[2] = { { 1000000000, 0 }, { 1000000000, 0 } };
    CHECK(utimensat(AT_FDCWD, served, old, 0) == 0);
#endif
    struct stat before, after;
    CHECK(stat(served, &before) == 0);
    for (int i = 0; i < 100; i++)
        CHECK(!rl_prompts_update());
    CHECK(stat(served, &after) == 0);
    CHECK_EQ(after.st_mtime, 1000000000);
    CHECK_EQ(after.st_ino, before.st_ino);

    CHECK(rl_ports_bind("p1", "a", "gamepad:guide"));
    CHECK(rl_prompts_update());
    CHECK_EQ(read_byte(served, 2), 'x');

    CHECK(rl_ports_bind("p1", "a", "key:e"));
    CHECK_EQ(rl_settings_set("input.prompts", "keyboard"), RL_SETTING_OK);
    size_t n = 0;
    char *b = rl_prompts_file("Font/Icons.otf", &n);
    CHECK(b != NULL);
    CHECK_EQ(n, 4);
    CHECK_EQ(b[2], 'k');
    free(b);
    CHECK(rl_prompts_file("Font/Other.otf", &n) == NULL);

    CHECK_EQ(rl_settings_set("input.prompts", "playstation4"), RL_SETTING_OK);
    CHECK(rl_prompts_update());
    CHECK_EQ(read_byte(served, 2), 'C');
    /* No drawing for the family: the game's own glyph, under its own code. */
    CHECK_EQ(rl_prompts_code(0xF000u + 'k'), 0xF0FFu);

    remove(served);
    snprintf(path, sizeof path, "%s/Font", out);
    rmdir(path);
    rmdir(out);
    snprintf(path, sizeof path, "%s/0.bin", made);
    remove(path);
    rmdir(made);
}

TEST(an_overlay_that_runs_past_its_file_is_refused)
{
    buf o = { { 0 }, 0 };
    put(&o, "RLPROMPT", 8);
    put32(&o, 5);
    put32(&o, 1);
    putstr(&o, "f");
    putstr(&o, "0.bin");
    put32(&o, 2);
    put32(&o, 0);
    put8(&o, 0);
    put8(&o, 1);   /* (the base entry of its path) */
    put32(&o, 0);
    put32(&o, 0);
    put32(&o, 1);
    putstr(&o, "p1");
    put8(&o, 1);
    putstr(&o, "a");
    put8(&o, 0);
    put32(&o, 0);
    put32(&o, 0);
    put8(&o, 0);
    put32(&o, 1);
    variant(&o, 1, 0, 0, 0, 'x');
    CHECK(!rl_prompts_load(o.b, o.n, "."));
    CHECK_EQ(rl_prompts_count(), 0);
}
/* A served file 1 MiB long, every byte its variant's own: east 'e', north 'n'. */
#define BIG (1u << 20)

typedef struct {
    const char *path;
    volatile int stop;
    int reads, mixed;
} big_reader;

static void *read_big(void *arg)
{
    big_reader *r = arg;
    uint8_t *b = malloc(BIG);
    while (!r->stop) {
        rl_prompts_read_lock();
        FILE *f = fopen(r->path, "rb");
        size_t got = f ? fread(b, 1, BIG, f) : 0;
        if (f)
            fclose(f);
        rl_prompts_read_unlock();
        if (got != BIG)
            continue;
        r->reads++;
        for (size_t i = 1; i < BIG; i++)
            if (b[i] != b[0]) {
                r->mixed++;
                break;
            }
    }
    free(b);
    return NULL;
}

static void big_variant(uint8_t **o, uint8_t family, uint16_t button, uint8_t byte)
{
    uint8_t *p = *o;
    *p++ = family;
    *p++ = 1;
    *p++ = RL_PROMPT_PAD_BUTTON;
    *p++ = 0;
    *p++ = (uint8_t)button;
    *p++ = (uint8_t)(button >> 8);
    for (int k = 0; k < 4; k++)
        *p++ = (uint8_t)((0xF000u + byte) >> (8 * k));
    const uint32_t words[3] = { 1, 0, BIG };   /* (then the live count, 0, after the bytes) */
    for (int w = 0; w < 3; w++)
        for (int k = 0; k < 4; k++)
            *p++ = (uint8_t)(words[w] >> (8 * k));
    memset(p, byte, BIG);
    p += BIG;
    memset(p, 0, 4);
    *o = p + 4;
}

TEST(a_read_holding_the_read_lock_never_sees_a_change_half_written)
{
    rl_settings_reset();
    rl_settings_declare_runtime();
    rl_ports_reset();
    CHECK(rl_ports_declare(ports, 1));
    CHECK_EQ(rl_settings_set("input.prompts", "xbox"), RL_SETTING_OK);
    char made[PATH_MAX];
    char out[PATH_MAX];
    CHECK(t_mkdtemp(made, sizeof made, "rl_prompts_made_XXXXXX"));
    CHECK(t_mkdtemp(out, sizeof out, "rl_prompts_out_XXXXXX"));
    char path[PATH_MAX + 128];
    snprintf(path, sizeof path, "%s/0.bin", made);
    uint8_t *zero = calloc(1, BIG);
    FILE *f = fopen(path, "wb");
    CHECK(f && fwrite(zero, 1, BIG, f) == BIG);
    fclose(f);
    free(zero);
    uint8_t *ov = malloc(2 * BIG + 256), *o = ov;
    memcpy(o, "RLPROMPT", 8);
    o += 8;
    const uint32_t head[2] = { 5, 1 };
    for (int w = 0; w < 2; w++)
        for (int k = 0; k < 4; k++)
            *o++ = (uint8_t)(head[w] >> (8 * k));
    const char *strs[2] = { "Font/Big.otf", "0.bin" };
    for (int i = 0; i < 2; i++) {
        size_t n = strlen(strs[i]);
        *o++ = (uint8_t)n;
        *o++ = 0;
        memcpy(o, strs[i], n);
        o += n;
    }
    const uint32_t mid[5] = { BIG, 0, 0, 0, 1 };   /* (size, not sought, no anchors, no samples, one slot) */
    for (int w = 0; w < 5; w++) {
        for (int k = 0; k < 4; k++)
            *o++ = (uint8_t)(mid[w] >> (8 * k));
        if (w == 1) {
            *o++ = 0;   /* (not sought) */
            *o++ = 1;   /* (the base entry) */
        }
    }
    *o++ = 2;
    *o++ = 0;
    memcpy(o, "p1", 2);
    o += 2;
    *o++ = 1;
    *o++ = 1;
    *o++ = 0;
    *o++ = 'a';
    *o++ = 0;
    const uint32_t codes[3] = { 0xE040, 0xF0FF, 2 };
    for (int w = 0; w < 3; w++) {
        if (w == 2)
            *o++ = 0;
        for (int k = 0; k < 4; k++)
            *o++ = (uint8_t)(codes[w] >> (8 * k));
    }
    big_variant(&o, RL_FAMILY_XBOX, RL_BTN_EAST, 'e');
    big_variant(&o, RL_FAMILY_XBOX, RL_BTN_NORTH, 'n');
    CHECK(rl_prompts_load(ov, (size_t)(o - ov), made));
    free(ov);
    CHECK_EQ(rl_prompts_install(out), 1);
    char served[PATH_MAX + 128];
    snprintf(served, sizeof served, "%s/Font/Big.otf", out);
    CHECK_EQ(read_byte(served, BIG - 1), 'e');

    big_reader r = { served, 0, 0, 0 };
    pthread_t t;
    CHECK(pthread_create(&t, NULL, read_big, &r) == 0);
    int writes = 0;
    for (int i = 0; i < 200; i++) {
        CHECK(rl_ports_bind("p1", "a", i % 2 ? "gamepad:east" : "gamepad:north"));
        writes += rl_prompts_update();
    }
    r.stop = 1;
    pthread_join(t, NULL);
    CHECK_EQ(writes, 200);
    CHECK(r.reads > 0);
    CHECK_EQ(r.mixed, 0);

    remove(served);
    snprintf(path, sizeof path, "%s/Font", out);
    rmdir(path);
    rmdir(out);
    snprintf(path, sizeof path, "%s/0.bin", made);
    remove(path);
    rmdir(made);
}

typedef struct {
    uint64_t addr[16];
    uint8_t byte[16];
    size_t n, calls;
} seen;

static void note_write(void *user, const rl_prompts_seg *segs, size_t n)
{
    seen *w = user;
    w->calls++;
    for (size_t i = 0; i < n && w->n < 16; i++, w->n++) {
        w->addr[w->n] = segs[i].addr;
        w->byte[w->n] = segs[i].bytes[0];
    }
}

/* A live variant: family, no inputs, no code, no served runs, one live run of one byte at content offset 6. */
static void live_variant(buf *o, uint8_t family, uint8_t byte)
{
    put8(o, family);
    put8(o, 0);
    put32(o, 0);
    put32(o, 0);
    put32(o, 1);
    put32(o, 6);
    put32(o, 1);
    put8(o, byte);
}

TEST(a_loaded_copy_found_by_its_samples_follows_the_family)
{
    rl_settings_reset();
    rl_settings_declare_runtime();
    rl_ports_reset();
    CHECK(rl_ports_declare(ports, 1));
    CHECK_EQ(rl_settings_set("input.prompts", "keyboard"), RL_SETTING_OK);
    char made[PATH_MAX];
    char out[PATH_MAX];
    CHECK(t_mkdtemp(made, sizeof made, "rl_prompts_made_XXXXXX"));
    CHECK(t_mkdtemp(out, sizeof out, "rl_prompts_out_XXXXXX"));
    char path[PATH_MAX + 128];
    snprintf(path, sizeof path, "%s/0.bin", made);
    FILE *f = fopen(path, "wb");
    CHECK(f != NULL);
    fwrite("HEADpqXrs", 1, 9, f);
    fclose(f);

    buf o = { { 0 }, 0 };
    put(&o, "RLPROMPT", 8);
    put32(&o, 5);
    put32(&o, 1);
    putstr(&o, "UI/Pics.bntx");
    putstr(&o, "0.bin");
    put32(&o, 9);
    put32(&o, 0);
    put8(&o, 0);
    put8(&o, 1);   /* (the base entry of its path) */
    put32(&o, 2);   /* anchors: the file's start, or its data at 4 */
    put32(&o, 0);
    put32(&o, 4);
    put32(&o, 1);   /* one sample: "pq" at 4 */
    put32(&o, 4);
    put32(&o, 2);
    put(&o, "pq", 2);
    put32(&o, 1);
    putstr(&o, "p1");
    put8(&o, 0);
    put32(&o, 0);
    put32(&o, 0);
    put8(&o, 0);
    put32(&o, 2);
    live_variant(&o, RL_FAMILY_XBOX, 'x');
    live_variant(&o, RL_PROMPTS_OWN, 'X');
    CHECK(rl_prompts_load(o.b, o.n, made));
    seen w = { { 0 }, { 0 }, 0, 0 };
    rl_prompts_set_writer(note_write, &w);
    CHECK_EQ(rl_prompts_install(out), 1);

    /* guest memory: another pool, then the file's data alone (from its offset 4) at 0x100 */
    static uint8_t mem[0x200];
    memcpy(mem + 0x40, "pz", 2);
    rl_prompts_loaded(mem, 0x40, 2);   /* (other bytes where a sample would be: not the file) */
    memcpy(mem + 0x100, "pqXrs", 5);
    rl_prompts_loaded(mem, 0x100, 5);

    CHECK_EQ(rl_settings_set("input.prompts", "xbox"), RL_SETTING_OK);
    CHECK(rl_prompts_update());
    /* the game's own byte back, then the family's, at content offset 6 of a copy whose content starts at 0xfc */
    CHECK_EQ(w.n, 2);
    CHECK_EQ(w.addr[0], 0x102);
    CHECK_EQ(w.byte[0], 'X');
    CHECK_EQ(w.addr[1], 0x102);
    CHECK_EQ(w.byte[1], 'x');
    CHECK(!rl_prompts_update());
    CHECK_EQ(w.calls, 1);

    CHECK_EQ(rl_settings_set("input.prompts", "keyboard"), RL_SETTING_OK);
    CHECK(rl_prompts_update());
    CHECK_EQ(w.n, 3);
    CHECK_EQ(w.byte[2], 'X');

    /* given back: nothing written there any more */
    rl_prompts_unloaded(0x100);
    CHECK_EQ(rl_settings_set("input.prompts", "xbox"), RL_SETTING_OK);
    rl_prompts_update();
    CHECK_EQ(w.n, 3);
    rl_prompts_set_writer(NULL, NULL);

    snprintf(path, sizeof path, "%s/UI/Pics.bntx", out);
    remove(path);
    snprintf(path, sizeof path, "%s/UI", out);
    rmdir(path);
    rmdir(out);
    snprintf(path, sizeof path, "%s/0.bin", made);
    remove(path);
    rmdir(made);
}

TEST(a_variant_with_any_input_serves_when_no_exact_one_matches)
{
    rl_settings_reset();
    rl_settings_declare_runtime();
    rl_ports_reset();
    CHECK(rl_ports_declare(ports, 1));
    CHECK_EQ(rl_settings_set("input.prompts", "xbox"), RL_SETTING_OK);
    char made[PATH_MAX];
    CHECK(t_mkdtemp(made, sizeof made, "rl_prompts_made_XXXXXX"));
    char path[PATH_MAX + 128];
    snprintf(path, sizeof path, "%s/0.bin", made);
    FILE *f = fopen(path, "wb");
    CHECK(f != NULL);
    fwrite("ABCD", 1, 4, f);
    fclose(f);

    buf o = { { 0 }, 0 };
    put(&o, "RLPROMPT", 8);
    put32(&o, 5);
    put32(&o, 1);
    putstr(&o, "UI/Ring.blarc");
    putstr(&o, "0.bin");
    put32(&o, 4);
    put32(&o, 0);
    put8(&o, 1);
    put8(&o, 1);   /* (the base entry of its path) */
    put32(&o, 0);
    put32(&o, 0);
    put32(&o, 1);
    putstr(&o, "p1");
    put8(&o, 1);
    putstr(&o, "a");
    put8(&o, 0);
    put32(&o, 0);
    put32(&o, 0);
    put8(&o, 0);
    put32(&o, 2);
    variant(&o, 0xff, 0xff, 0, 0, 'w');
    variant(&o, 0xff, RL_PROMPT_PAD_BUTTON, 0, RL_BTN_EAST, 'e');
    CHECK(rl_prompts_load(o.b, o.n, made));
    size_t n = 0;
    char *b = rl_prompts_file("UI/Ring.blarc", &n);
    CHECK(b != NULL && n == 4);
    CHECK_EQ(b[2], 'e');
    free(b);
    CHECK(rl_ports_bind("p1", "a", "gamepad:north"));
    b = rl_prompts_file("UI/Ring.blarc", &n);
    CHECK(b != NULL);
    CHECK_EQ(b[2], 'w');
    free(b);
    remove(path);
    rmdir(made);
}

TEST(an_add_slots_deltas_sum_onto_the_files_floats)
{
    rl_settings_reset();
    rl_settings_declare_runtime();
    rl_ports_reset();
    CHECK(rl_ports_declare(ports, 1));
    CHECK_EQ(rl_settings_set("input.prompts", "xbox"), RL_SETTING_OK);
    char made[PATH_MAX];
    CHECK(t_mkdtemp(made, sizeof made, "rl_prompts_made_XXXXXX"));
    char path[PATH_MAX + 128];
    snprintf(path, sizeof path, "%s/0.bin", made);
    const float xs[2] = { 100.0f, 5.0f };
    FILE *f = fopen(path, "wb");
    CHECK(f != NULL);
    fwrite(xs, 4, 2, f);
    fclose(f);

    buf o = { { 0 }, 0 };
    put(&o, "RLPROMPT", 8);
    put32(&o, 5);
    put32(&o, 1);
    putstr(&o, "UI/Row.blarc");
    putstr(&o, "0.bin");
    put32(&o, 8);
    put32(&o, 0);
    put8(&o, 1);
    put8(&o, 1);   /* (the base entry of its path) */
    put32(&o, 0);
    put32(&o, 0);
    put32(&o, 2);
    const float d = -31.0f;
    for (int s = 0; s < 2; s++) {
        putstr(&o, "p1");
        put8(&o, 1);
        putstr(&o, "a");
        put8(&o, 0);
        put32(&o, 0);
        put32(&o, 0);
        put8(&o, 1);
        put32(&o, 1);
        put8(&o, RL_FAMILY_XBOX);
        put8(&o, 1);
        put8(&o, RL_PROMPT_PAD_BUTTON);
        put8(&o, 0);
        put16(&o, RL_BTN_EAST);
        put32(&o, 0);
        put32(&o, 1);
        put32(&o, 0);
        put32(&o, 4);
        put(&o, &d, 4);
        put32(&o, 0);
    }
    CHECK(rl_prompts_load(o.b, o.n, made));
    size_t n = 0;
    float *b = rl_prompts_file("UI/Row.blarc", &n);
    CHECK(b != NULL && n == 8);
    CHECK(b[0] == 38.0f);
    CHECK(b[1] == 5.0f);
    free(b);
    CHECK(rl_ports_bind("p1", "a", "gamepad:north"));
    b = rl_prompts_file("UI/Row.blarc", &n);
    CHECK(b != NULL);
    CHECK(b[0] == 100.0f);
    free(b);
    remove(path);
    rmdir(made);
}

/* An entry of overlay v5 with no anchors worth naming: path, made, size, seek 0, base, one anchor at 0, one sample. */
static void entry_head(buf *o, const char *path, uint32_t size, bool base, uint32_t sample_at, const char *sample)
{
    putstr(o, path);
    putstr(o, "0.bin");
    put32(o, size);
    put32(o, 0);
    put8(o, 0);
    put8(o, base ? 1 : 0);
    put32(o, sample ? 1 : 0);
    if (sample)
        put32(o, 0);
    put32(o, sample ? 1 : 0);
    if (sample) {
        put32(o, sample_at);
        put32(o, (uint32_t)strlen(sample));
        put(o, sample, strlen(sample));
    }
}

/** @brief One slot without inputs: variants for xbox, keyboard and the game's own, each one served byte at served_at
 * and one live byte at content offset 6. */
static void member_slot(buf *o, uint32_t served_at, const char *xbox, const char *keyboard, const char *own)
{
    putstr(o, "p1");
    put8(o, 0);
    put32(o, 0);
    put32(o, 0);
    put8(o, 0);
    put32(o, 3);
    const uint8_t fam[3] = { RL_FAMILY_XBOX, RL_FAMILY_KEYBOARD, RL_PROMPTS_OWN };
    const char *by[3] = { xbox, keyboard, own };
    for (int v = 0; v < 3; v++) {
        put8(o, fam[v]);
        put8(o, 0);
        put32(o, 0);
        put32(o, fam[v] == RL_PROMPTS_OWN ? 0 : 1);
        if (fam[v] != RL_PROMPTS_OWN) {
            put32(o, served_at);
            put32(o, 1);
            put8(o, (uint8_t)by[v][0]);
        }
        put32(o, 1);
        put32(o, 6);
        put32(o, 1);
        put8(o, (uint8_t)by[v][0]);
    }
}

static uint8_t g_mem[0x400];

static void apply_write(void *user, const rl_prompts_seg *segs, size_t n)
{
    (void)user;
    for (size_t i = 0; i < n; i++)
        memcpy(g_mem + segs[i].addr, segs[i].bytes, segs[i].len);
}

TEST(two_members_of_one_archive_switch_live_apart_and_an_ordinary_file_stays_out)
{
    rl_settings_reset();
    rl_settings_declare_runtime();
    rl_ports_reset();
    CHECK(rl_ports_declare(ports, 1));
    CHECK_EQ(rl_settings_set("input.prompts", "keyboard"), RL_SETTING_OK);
    char made[PATH_MAX];
    char out[PATH_MAX];
    CHECK(t_mkdtemp(made, sizeof made, "rl_prompts_made_XXXXXX"));
    CHECK(t_mkdtemp(out, sizeof out, "rl_prompts_out_XXXXXX"));
    char path[PATH_MAX + 128];
    snprintf(path, sizeof path, "%s/0.bin", made);
    FILE *f = fopen(path, "wb");
    CHECK(f != NULL);
    fwrite("0123456789abcdef", 1, 16, f);   /* the archive's made bytes: A's served byte at 2, B's at 9 */
    fclose(f);

    buf o = { { 0 }, 0 };
    put(&o, "RLPROMPT", 8);
    put32(&o, 5);
    put32(&o, 3);
    entry_head(&o, "UI/Pack.arc", 16, true, 4, "pq");   /* member A */
    put32(&o, 1);
    member_slot(&o, 2, "x", "k", "X");
    entry_head(&o, "UI/Pack.arc", 16, false, 4, "rs");   /* member B, the same served file */
    put32(&o, 1);
    member_slot(&o, 9, "y", "m", "Y");
    entry_head(&o, "Font/Plain.otf", 16, true, 0, NULL);   /* an ordinary file: no loaded copy to find */
    put32(&o, 1);
    member_slot(&o, 5, "f", "g", "F");
    CHECK(rl_prompts_load(o.b, o.n, made));
    rl_prompts_set_writer(apply_write, NULL);
    CHECK_EQ(rl_prompts_install(out), 2);   /* two served files, three entries */

    /* One archive file carries both members' served bytes. */
    char served[PATH_MAX + 128];
    snprintf(served, sizeof served, "%s/UI/Pack.arc", out);
    CHECK_EQ(read_byte(served, 2), 'k');
    CHECK_EQ(read_byte(served, 9), 'm');
    snprintf(path, sizeof path, "%s/Font/Plain.otf", out);
    CHECK_EQ(read_byte(path, 5), 'g');

    /* Loaded copies: A at 0x100, B (the neighbour) at 0x140, the font's lookalike at 0x180, a decoy holding B's
     * samples in a short pool at 0x1c0, and bytes that are neither at 0x200. */
    memset(g_mem, '.', sizeof g_mem);
    memcpy(g_mem + 0x100 + 4, "pq", 2);
    g_mem[0x100 + 6] = 'X';
    memcpy(g_mem + 0x140 + 4, "rs", 2);
    g_mem[0x140 + 6] = 'Y';
    g_mem[0x180 + 6] = 'F';
    memcpy(g_mem + 0x200 + 4, "pz", 2);
    g_mem[0x200 + 6] = 'Z';
    rl_prompts_loaded(g_mem, 0x200, 16);   /* (samples differ: nothing is written there, ever) */
    rl_prompts_loaded(g_mem, 0x180, 16);
    memcpy(g_mem + 0x1c4, "rs", 2);
    rl_prompts_loaded(g_mem, 0x1c0, 6);   /* same samples, but the live byte lies outside this smaller pool */
    rl_prompts_loaded(g_mem, 0x140, 16);   /* B's samples: only B takes it, not A */
    rl_prompts_loaded(g_mem, 0x100, 16);

    CHECK_EQ(rl_settings_set("input.prompts", "xbox"), RL_SETTING_OK);
    CHECK(rl_prompts_update());
    CHECK_EQ(g_mem[0x106], 'x');
    CHECK_EQ(g_mem[0x146], 'y');
    CHECK_EQ(g_mem[0x186], 'F');   /* the ordinary file's bytes are never written in memory */
    CHECK_EQ(g_mem[0x206], 'Z');
    CHECK_EQ(g_mem[0x104], 'p');   /* the neighbours' other bytes are untouched */
    CHECK_EQ(g_mem[0x144], 'r');
    CHECK_EQ(read_byte(served, 2), 'x');
    CHECK_EQ(read_byte(served, 9), 'y');

    CHECK_EQ(rl_settings_set("input.prompts", "keyboard"), RL_SETTING_OK);
    CHECK(rl_prompts_update());
    CHECK_EQ(g_mem[0x106], 'k');
    CHECK_EQ(g_mem[0x146], 'm');
    CHECK_EQ(g_mem[0x186], 'F');
    CHECK_EQ(g_mem[0x206], 'Z');
    CHECK_EQ(read_byte(served, 2), 'k');
    CHECK_EQ(read_byte(served, 9), 'm');

    CHECK_EQ(rl_settings_set("input.prompts", "xbox"), RL_SETTING_OK);   /* A, B, A */
    CHECK(rl_prompts_update());
    CHECK_EQ(g_mem[0x106], 'x');
    CHECK_EQ(g_mem[0x146], 'y');
    CHECK_EQ(g_mem[0x186], 'F');
    CHECK_EQ(g_mem[0x206], 'Z');
    rl_prompts_set_writer(NULL, NULL);

    remove(served);
    snprintf(path, sizeof path, "%s/UI", out);
    rmdir(path);
    snprintf(path, sizeof path, "%s/Font/Plain.otf", out);
    remove(path);
    snprintf(path, sizeof path, "%s/Font", out);
    rmdir(path);
    rmdir(out);
    snprintf(path, sizeof path, "%s/0.bin", made);
    remove(path);
    rmdir(made);
}

TEST(an_overlay_whose_members_disagree_with_their_archive_is_refused)
{
    char made[PATH_MAX];
    CHECK(t_mkdtemp(made, sizeof made, "rl_prompts_made_XXXXXX"));
    char path[PATH_MAX + 128];
    snprintf(path, sizeof path, "%s/0.bin", made);
    FILE *f = fopen(path, "wb");
    CHECK(f != NULL);
    fwrite("0123456789abcdef", 1, 16, f);
    fclose(f);
    /* A second member that claims another size than the archive's base entry. */
    buf o = { { 0 }, 0 };
    put(&o, "RLPROMPT", 8);
    put32(&o, 5);
    put32(&o, 2);
    entry_head(&o, "UI/Pack.arc", 16, true, 4, "pq");
    put32(&o, 0);
    entry_head(&o, "UI/Pack.arc", 8, false, 4, "rs");
    put32(&o, 0);
    CHECK(!rl_prompts_load(o.b, o.n, made));
    CHECK_EQ(rl_prompts_count(), 0);
    /* A member before any base entry of its path. */
    buf p = { { 0 }, 0 };
    put(&p, "RLPROMPT", 8);
    put32(&p, 5);
    put32(&p, 1);
    entry_head(&p, "UI/Pack.arc", 16, false, 4, "rs");
    put32(&p, 0);
    CHECK(!rl_prompts_load(p.b, p.n, made));
    /* The last version's files: refused whole. */
    buf q = { { 0 }, 0 };
    put(&q, "RLPROMPT", 8);
    put32(&q, 4);
    put32(&q, 0);
    CHECK(!rl_prompts_load(q.b, q.n, made));
    CHECK_EQ(rl_prompts_count(), 0);
    remove(path);
    rmdir(made);
}
