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
    put32(&o, 2);
    put32(&o, 1);
    putstr(&o, "Font/Icons.otf");
    putstr(&o, "0.bin");
    put32(&o, 4);
    put32(&o, 0);
    put32(&o, 1);
    putstr(&o, "p1");
    put8(&o, 1);
    putstr(&o, "a");
    put8(&o, 0);
    put32(&o, 0xE040);
    put32(&o, 0xF0FF);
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
    put32(&o, 2);
    put32(&o, 1);
    putstr(&o, "f");
    putstr(&o, "0.bin");
    put32(&o, 2);
    put32(&o, 0);
    put32(&o, 1);
    putstr(&o, "p1");
    put8(&o, 1);
    putstr(&o, "a");
    put8(&o, 0);
    put32(&o, 0);
    put32(&o, 0);
    put32(&o, 1);
    variant(&o, 1, 0, 0, 0, 'x');
    CHECK(!rl_prompts_load(o.b, o.n, "."));
    CHECK_EQ(rl_prompts_count(), 0);
}