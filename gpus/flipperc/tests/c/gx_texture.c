/*
 * gx_texture: lesson 8's first frame (gpus/flipper/src/testdata/lesson08-frame1.fifo) through the real path, the
 * front end's generated programs (rlfl.h) drawn by the runtime's Vulkan renderer (gxvk.h), over a main memory whose
 * texture is chosen here, and the pixels of the cube's face checked.
 *
 *   gx_texture <stream>
 *
 * The face is textured through a Q = 0 texture matrix (the matrix's third row gives q = 0 for every vertex), which the
 * hardware answers by halving s and t and clamping them to -1..1 per vertex, then using them undivided (Dolphin's
 * VertexShaderGen / PixelShaderGen special case, seen on the console with this very example). So the face shows the
 * texture's quadrants mirrored left to right on this face: the face's top left shows the texture's top right.
 *
 * The check: the lit, blended face is rendered over four flat textures (red, green, blue, white) and then over one
 * texture whose four quadrants are those colours. At a sample point in each quadrant of the face the quadrant texture's
 * pixel must equal, to the bit, the flat texture's pixel of that quadrant's colour at the same point. A face that
 * does not sample the texture (no texture lookup, or a coordinate lost to a division by zero) fails: every point then
 * has one colour.
 *
 * Exit 0 when every check holds, 77 when the machine has no Vulkan device.
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gxvk.h"
#include "rlfl.h"

#define MEM1_SIZE (24u << 20)
#define TEX_ADDR (0xE86u << 5)

static int fails;

#define CHECK(c)                                                                                                     \
    do {                                                                                                             \
        if (!(c)) {                                                                                                  \
            fprintf(stderr, "gx_texture: check failed: %s (line %d)\n", #c, __LINE__);                               \
            fails++;                                                                                                 \
        }                                                                                                            \
    } while (0)

static const uint16_t COL[4] = { 0xF800, 0x07E0, 0x001F, 0xFFFF }; /* RGB565 red, green, blue, white */

/** @brief The 128x128 RGB565 texture in main memory: quadrant q of each tile from `quad` (0..3 colours), or flat colour `flat`. */
static void texture(uint8_t *mem, int flat)
{
    for (unsigned t = 0; t < 32 * 32; t++) {
        unsigned tx = t % 32, ty = t / 32;
        uint16_t c = flat >= 0 ? COL[flat] : COL[(ty >= 16) * 2 + (tx >= 16)];
        for (unsigned k = 0; k < 16; k++) {
            uint8_t *p = mem + TEX_ADDR + 32 * t + 2 * k;
            p[0] = (uint8_t)(c >> 8);
            p[1] = (uint8_t)c;
        }
    }
}

/** @brief The frame of the stream's last XFB copy, 640x480 RGBA8, over memory `mem`. False without one. */
static bool render(const uint8_t *stream, size_t n, uint8_t *mem, uint8_t *out)
{
    rl_gxvk *vk = rl_gxvk_create();
    if (!vk)
        return false;
    rlfl_sink sink;
    rl_gxvk_sink(vk, &sink);
    rlfl *g = rlfl_new(mem, MEM1_SIZE, &sink);
    CHECK(g != NULL);
    for (size_t at = 0; g && at < n; at += 32) {
        size_t k = n - at < 32 ? n - at : 32;
        if (rlfl_write(g, stream + at, k) != 0) {
            fprintf(stderr, "gx_texture: %s\n", rlfl_error(g));
            fails++;
        }
    }
    uint32_t w = 0, h = 0;
    uint64_t frame = rl_gxvk_frame(vk, out, 640u * 528u * 4u, &w, &h);
    CHECK(frame == 2 && w == 640 && h == 480);
    rlfl_free(g);
    rl_gxvk_destroy(vk);
    return true;
}

static uint32_t px(const uint8_t *f, unsigned x, unsigned y)
{
    const uint8_t *p = f + ((size_t)y * 640 + x) * 4;
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

int main(int argc, char **argv)
{
    if (argc != 2) {
        fprintf(stderr, "usage: gx_texture <stream>\n");
        return 2;
    }
    FILE *f = fopen(argv[1], "rb");
    if (!f) {
        perror(argv[1]);
        return 2;
    }
    static uint8_t stream[1 << 20];
    size_t n = fread(stream, 1, sizeof stream, f);
    fclose(f);
    setenv("VK_LOADER_DRIVERS_SELECT", "*lvp*", 0);
    rl_gxvk_require();
    uint8_t *mem = calloc(1, MEM1_SIZE);
    static uint8_t flat[4][640 * 528 * 4], quad[640 * 528 * 4];
    if (!mem)
        return 2;
    for (int c = 0; c < 4; c++) {
        texture(mem, c);
        if (!render(stream, n, mem, flat[c])) {
            printf("gx_texture: no Vulkan device, skipped\n");
            return 77;
        }
    }
    texture(mem, -1);
    CHECK(render(stream, n, mem, quad));
    /* The face (x 223..415, y 143..337 of the 640x480 frame); the quadrant edges are at x 274 and y 240. */
    static const unsigned X[2] = { 250, 360 }, Y[2] = { 190, 290 };
    for (int qy = 0; qy < 2; qy++)
        for (int qx = 0; qx < 2; qx++) {
            int colour = qy * 2 + (1 - qx); /* mirrored: see above */
            uint32_t want = px(flat[colour], X[qx], Y[qy]), got = px(quad, X[qx], Y[qy]);
            printf("quadrant %d at (%u, %u): quad texture %08x, flat texture %08x\n", colour, X[qx], Y[qy], got, want);
            CHECK(got == want);
            /* The four flat textures must give four different pixels here, or the equality says nothing. */
            for (int i = 0; i < 4; i++)
                for (int j = 0; j < i; j++)
                    CHECK(px(flat[i], X[qx], Y[qy]) != px(flat[j], X[qx], Y[qy]));
        }
    /* Off the face the frame is the clear colour. */
    CHECK(px(quad, 20, 20) == px(flat[0], 20, 20));
    free(mem);
    if (fails)
        fprintf(stderr, "gx_texture: %d checks failed\n", fails);
    else
        printf("gx_texture: ok\n");
    return fails ? 1 : 0;
}
