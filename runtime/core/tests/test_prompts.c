/**
 * @file test_prompts.c
 * @brief Button prompts: the overlay's variant of the family and inputs in use is written over the made file, and
 * written again when the binding changes.
 */
#include "runner.h"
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
    { "a", RL_CONTROL_BUTTON, "gamepad:east,key:e" },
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
    char made[] = "./rl_prompts_made_XXXXXX";
    char out[] = "./rl_prompts_out_XXXXXX";
    CHECK(mkdtemp(made) != NULL);
    CHECK(mkdtemp(out) != NULL);
    char path[256];
    snprintf(path, sizeof path, "%s/0.bin", made);
    FILE *f = fopen(path, "wb");
    CHECK(f != NULL);
    fwrite("ABCD", 1, 4, f);
    fclose(f);

    buf o = { { 0 }, 0 };
    put(&o, "RLPROMPT", 8);
    put32(&o, 4);
    put32(&o, 1);
    putstr(&o, "Font/Icons.otf");
    putstr(&o, "0.bin");
    put32(&o, 4);
    put32(&o, 0);
    put8(&o, 0);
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
    char served[256];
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
    struct timespec old[2] = { { 1000000000, 0 }, { 1000000000, 0 } };
    CHECK(utimensat(AT_FDCWD, served, old, 0) == 0);
    struct stat before, after;
    CHECK(stat(served, &before) == 0);
    for (int i = 0; i < 100; i++)
        CHECK(!rl_prompts_update());
    CHECK(stat(served, &after) == 0);
    CHECK_EQ(after.st_mtim.tv_sec, 1000000000);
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
    put32(&o, 4);
    put32(&o, 1);
    putstr(&o, "f");
    putstr(&o, "0.bin");
    put32(&o, 2);
    put32(&o, 0);
    put8(&o, 0);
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
    char made[] = "./rl_prompts_made_XXXXXX";
    char out[] = "./rl_prompts_out_XXXXXX";
    CHECK(mkdtemp(made) != NULL);
    CHECK(mkdtemp(out) != NULL);
    char path[256];
    snprintf(path, sizeof path, "%s/0.bin", made);
    uint8_t *zero = calloc(1, BIG);
    FILE *f = fopen(path, "wb");
    CHECK(f && fwrite(zero, 1, BIG, f) == BIG);
    fclose(f);
    free(zero);
    uint8_t *ov = malloc(2 * BIG + 256), *o = ov;
    memcpy(o, "RLPROMPT", 8);
    o += 8;
    const uint32_t head[2] = { 4, 1 };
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
        if (w == 1)
            *o++ = 0;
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
    char served[256];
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
    char made[] = "./rl_prompts_made_XXXXXX";
    char out[] = "./rl_prompts_out_XXXXXX";
    CHECK(mkdtemp(made) != NULL);
    CHECK(mkdtemp(out) != NULL);
    char path[256];
    snprintf(path, sizeof path, "%s/0.bin", made);
    FILE *f = fopen(path, "wb");
    CHECK(f != NULL);
    fwrite("HEADpqXrs", 1, 9, f);
    fclose(f);

    buf o = { { 0 }, 0 };
    put(&o, "RLPROMPT", 8);
    put32(&o, 4);
    put32(&o, 1);
    putstr(&o, "UI/Pics.bntx");
    putstr(&o, "0.bin");
    put32(&o, 9);
    put32(&o, 0);
    put8(&o, 0);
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
    char made[] = "./rl_prompts_made_XXXXXX";
    CHECK(mkdtemp(made) != NULL);
    char path[256];
    snprintf(path, sizeof path, "%s/0.bin", made);
    FILE *f = fopen(path, "wb");
    CHECK(f != NULL);
    fwrite("ABCD", 1, 4, f);
    fclose(f);

    buf o = { { 0 }, 0 };
    put(&o, "RLPROMPT", 8);
    put32(&o, 4);
    put32(&o, 1);
    putstr(&o, "UI/Ring.blarc");
    putstr(&o, "0.bin");
    put32(&o, 4);
    put32(&o, 0);
    put8(&o, 1);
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
    char made[] = "./rl_prompts_made_XXXXXX";
    CHECK(mkdtemp(made) != NULL);
    char path[256];
    snprintf(path, sizeof path, "%s/0.bin", made);
    const float xs[2] = { 100.0f, 5.0f };
    FILE *f = fopen(path, "wb");
    CHECK(f != NULL);
    fwrite(xs, 4, 2, f);
    fclose(f);

    buf o = { { 0 }, 0 };
    put(&o, "RLPROMPT", 8);
    put32(&o, 4);
    put32(&o, 1);
    putstr(&o, "UI/Row.blarc");
    putstr(&o, "0.bin");
    put32(&o, 8);
    put32(&o, 0);
    put8(&o, 1);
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
