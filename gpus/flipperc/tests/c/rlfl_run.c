/*
 * rlfl_run: drives librelift_gpu_flipperc through rlfl.h only, as the runtime does.
 *
 *   rlfl_run <stream> <out dir>
 *
 * Feeds the command stream in 32-byte gather pipe bursts over a 24 MiB main memory holding lesson 8's texture
 * (RGB565 128x128 at 0xE86 << 5, each 4x4 tile filled with its number), prints one line per event, checks the
 * first draw field by field and writes its programs to <out dir>/vert.spv and frag.spv for spirv-val. Exit 0 when
 * every check holds.
 */
#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "rlfl.h"

#ifdef RL_TEST_OPTIONAL_PROVIDER
int rl_test_provider_disabled(rlfl *g);
#endif

/* The layout the Rust side's the_structs_have_the_headers_layout test pins, on a 64-bit host. */
#if UINTPTR_MAX == 0xFFFFFFFFFFFFFFFFu
_Static_assert(sizeof(rlfl_map) == 40 && offsetof(rlfl_map, rgba) == 24, "rlfl_map");
_Static_assert(sizeof(rlfl_draw) == 440 && sizeof(rlfl_sink) == 48, "legacy ABI4 sizes");
_Static_assert(offsetof(rlfl_draw, prim) == 40 && offsetof(rlfl_draw, vertices) == 48, "rlfl_draw");
_Static_assert(offsetof(rlfl_draw, regs) == 64 && offsetof(rlfl_draw, maps) == 80, "rlfl_draw maps");
_Static_assert(offsetof(rlfl_draw, scissor) == 80 + 8 * 40 + 24, "rlfl_draw scissor");
_Static_assert(offsetof(rlfl_copy, frame) == 48 && offsetof(rlfl_copy, pixel_format) == 56 && offsetof(rlfl_copy, stride) == 60 &&
                   offsetof(rlfl_copy, pe_control) == 112 && offsetof(rlfl_copy, gen_mode) == 116 && sizeof(rlfl_copy) == 120,
               "rlfl_copy");
#endif

#define MEM1_SIZE (24u << 20)

static const float lesson8_clip_w = 7.0f - 1.0f;
static const float lesson8_corner_x = (1.81066f * -1.0f / lesson8_clip_w) * 320.0f + 320.0f;
static const float lesson8_corner_y = (2.4142134f * 1.0f / lesson8_clip_w) * -240.0f + 240.0f;
static const unsigned lesson8_cube_triangles = 36 / 3;
static const unsigned lesson8_planes = 2 + 4 * 1 + 3 * 1;

static int fails;

#define CHECK(c)                                                                                                     \
    do {                                                                                                             \
        if (!(c)) {                                                                                                  \
            fprintf(stderr, "rlfl_run: check failed: %s (line %d)\n", #c, __LINE__);                                 \
            fails++;                                                                                                 \
        }                                                                                                            \
    } while (0)

typedef struct seen {
    const char *out;
    int draws, copies, finishes;
    char order[64];
} seen;

static void put(const char *dir, const char *name, const uint32_t *w, size_t n)
{
    char path[4096];
    snprintf(path, sizeof path, "%s/%s", dir, name);
    FILE *f = fopen(path, "wb");
    if (!f || fwrite(w, 4, n, f) != n) {
        fprintf(stderr, "rlfl_run: cannot write %s\n", path);
        fails++;
    }
    if (f)
        fclose(f);
}

static void on_draw(void *user, const rlfl_draw *d)
{
    seen *s = user;
    strcat(s->order, "D");
    printf("draw key %016llx vert %zu frag %zu prim %d vertices %u map0 %ux%u\n", (unsigned long long)d->key,
           d->vert_words, d->frag_words, (int)d->prim, d->vertex_count, d->maps[0].width, d->maps[0].height);
    if (s->draws++)
        return;
    CHECK(d->key != 0);
    CHECK(d->vert[0] == 0x07230203 && d->frag[0] == 0x07230203);
    CHECK(d->prim == RLFL_TRIANGLES);
    CHECK(d->vertex_count == 36);
    CHECK(fabsf(d->vertices[0] * 2048.0f - lesson8_corner_x) < 1.0f / 16.0f);
    CHECK(fabsf(-d->vertices[1] * 2048.0f - lesson8_corner_y) < 1.0f / 16.0f);
    CHECK(d->vertices[2] > 0.0f && d->vertices[2] < 1.0f);
    CHECK(d->regs_words == 0x1208 + lesson8_cube_triangles * (4 + 3 * lesson8_planes));
    CHECK(d->regs[0x1100 + 0x28] == 0x049040); /* TREF0 */
    CHECK(d->maps[0].used == 1 && d->maps[0].width == 128 && d->maps[0].height == 128);
    CHECK(d->maps[0].wrap_s == 1 && d->maps[0].wrap_t == 1 && d->maps[0].mag_linear == 1);
    for (int i = 1; i < RLFL_MAPS; i++)
        CHECK(!d->maps[i].used);
    CHECK(d->maps[0].rgba != NULL);
    if (d->maps[0].rgba) {
        const uint8_t *px = d->maps[0].rgba + (9 * 128 + 5) * 4; /* tile 65: blue 1, green 2 */
        CHECK(px[0] == 0 && px[1] == 8 && px[2] == 8 && px[3] == 255);
    }
    CHECK(d->vp_x == -2048.0f && d->vp_y == -2048.0f && d->vp_w == 4096.0f && d->vp_h == 4096.0f);
    CHECK(d->vp_near == 0.0f && d->vp_far == 1.0f);
    CHECK(d->scissor[0] == 0 && d->scissor[1] == 0 && d->scissor[2] == 640 && d->scissor[3] == 480);
    put(s->out, "vert.spv", d->vert, d->vert_words);
    put(s->out, "frag.spv", d->frag, d->frag_words);
}

static void on_copy(void *user, const rlfl_copy *c)
{
    seen *s = user;
    strcat(s->order, "C");
    s->copies++;
    printf("copy dest %#x texture %u src %u %u %u %u clear %u%u%u rgba %08x z %06x frame %llu\n", c->dest,
           c->to_texture, c->src[0], c->src[1], c->src[2], c->src[3], c->clear_color, c->clear_alpha, c->clear_z,
           c->clear_rgba, c->clear_zvalue, (unsigned long long)c->frame);
    CHECK(c->dest == 0x138960 && !c->to_texture);
    CHECK(c->src[2] == 640 && c->src[3] == 480);
    CHECK(c->frame == (uint64_t)s->copies);
}

static void on_finish(void *user)
{
    seen *s = user;
    strcat(s->order, "F");
    s->finishes++;
    printf("finish\n");
}

int main(int argc, char **argv)
{
    if (argc != 3) {
        fprintf(stderr, "usage: rlfl_run <stream> <out dir>\n");
        return 2;
    }
    CHECK(rlfl_abi() == RLFL_ABI);
    FILE *f = fopen(argv[1], "rb");
    if (!f) {
        perror(argv[1]);
        return 2;
    }
    static uint8_t stream[1 << 20];
    size_t n = fread(stream, 1, sizeof stream, f);
    fclose(f);
    uint8_t *mem = calloc(1, MEM1_SIZE);
    if (!mem)
        return 2;
    for (unsigned t = 0; t < 32 * 32; t++)
        for (unsigned k = 0; k < 16; k++) {
            uint8_t *p = mem + (0xE86u << 5) + 32 * t + 2 * k;
            p[0] = (uint8_t)(t >> 8);
            p[1] = (uint8_t)t;
        }
    seen s = { .out = argv[2] };
    rlfl_sink sink = { .user = &s, .draw = on_draw, .copy = on_copy, .finish = on_finish };
    rlfl *g = rlfl_new(mem, MEM1_SIZE, &sink);
    CHECK(g != NULL);
    if (!g)
        return 1;
#ifdef RL_TEST_OPTIONAL_PROVIDER
    CHECK(rl_test_provider_disabled(g) == 0);
#endif
    for (size_t at = 0; at < n; at += 32) {
        size_t k = n - at < 32 ? n - at : 32;
        if (rlfl_write(g, stream + at, k) != 0) {
            fprintf(stderr, "rlfl_run: %s\n", rlfl_error(g));
            fails++;
        }
    }
    CHECK(strcmp(rlfl_error(g), "") == 0);
    static const uint8_t bad[] = { 0x13 };
    CHECK(rlfl_write(g, bad, 1) == -1 && strstr(rlfl_error(g), "0x13") != NULL);
    rlfl_free(g);
    free(mem);
    printf("events %s\n", s.order);
    CHECK(strcmp(s.order, "CDCF") == 0);
    if (fails)
        fprintf(stderr, "rlfl_run: %d checks failed\n", fails);
    return fails ? 1 : 0;
}
