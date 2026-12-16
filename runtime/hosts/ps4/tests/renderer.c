/** @file renderer.c
 *  @brief Exercise the ordered GNM sink on Linux without a console or a guest.
 *
 * Use opengnm's Orbis driver to record commands, inspect the submitted
 * packets and signal their fence. No draw is rasterized by this test.
 */
#include "ps4host.h"
#include "gxcopy.h"
#include "gxvk.h"

#include <assert.h>
#include <gnm.h>
#include <pm4/sid.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

unsigned test_allocations;
static unsigned submissions, draws;

void rl_wstamp_wrote(rl_wstamp *w, uint64_t addr, uint64_t size)
{
    (void)w;
    (void)addr;
    (void)size;
    abort();
}

void ps4_say(const char *fmt, ...)
{
    va_list args;
    va_start(args, fmt);
    vfprintf(stderr, fmt, args);
    va_end(args);
}

_Noreturn void ps4_stop(int code)
{
    fprintf(stderr, "renderer stopped with %d\n", code);
    abort();
}

int32_t sceKernelIsNeoMode(void) { return 0; }
int sceGnmSubmitDone(void) { return 0; }

/* Hardware initialization belongs to the system driver on Orbis. */
uint32_t sceGnmDrawInitDefaultHardwareState350(uint32_t *dst, uint32_t capacity)
{
    assert(capacity);
    dst[0] = PKT2_NOP_PAD;
    return 1;
}

int32_t sceGnmSubmitCommandBuffers(uint32_t count, void *const bases[], uint32_t *sizes, void *const ccb[],
                                   uint32_t *csz)
{
    assert(count == 1 && !ccb && !csz && sizes[0] >= 24);
    const uint32_t *p = bases[0], *eop = p + sizes[0] / 4 - 6;
    const uint32_t release = EVENT_TC_WB_ACTION_ENA | EVENT_TC_ACTION_ENA | EVENT_TCL1_ACTION_ENA;
    assert(eop[0] == PKT3(PKT3_EVENT_WRITE_EOP, 4, 0) && (eop[1] & release) == release);
    /* All test triangles overlap. Each pair in a DCB requires a full image acquire. */
    bool ordered = true;
    for (; p < eop; ++p) {
        if (*p == PKT3(PKT3_ACQUIRE_MEM, 5, 0) && p[1] == 0xc40000)
            ordered = true;
        if (*p == PKT3(PKT3_DRAW_INDEX_AUTO, 1, 0)) {
            assert(ordered && p[1] == 3);
            ++draws;
            ordered = false;
        }
    }
    ++submissions;
    uintptr_t label = eop[2] | ((uintptr_t)(eop[3] & 0xffff) << 32);
    *(volatile uint64_t *)label = eop[4] | ((uint64_t)eop[5] << 32);
    return 0;
}

static void check_efb(void)
{
    uint8_t mem[8] = {0};
    ps4_gx_set_mem1(mem, sizeof mem);
    rl_gc_efb op = {.write = true, .value = 0xffff0000};
    ps4_gx_efb(0, &op);
    op.write = false;
    assert(ps4_gx_efb(0, &op) == 0xffff0000);
    rlfl_copy copy = {.src = {0, 0, 2, 1},
                      .stride = 4,
                      .y_scale = 256,
                      .filter = {0, 64, 0},
                      .clear_color = 1,
                      .clear_rgba = 0xff00ff00,
                      .clear_z = 1,
                      .clear_zvalue = 0x12345};
    ps4_gx_copy(&copy);
    assert(mem[0] > mem[2] && mem[2] == 16 && mem[4] == 0);
    assert(ps4_gx_efb(0, &op) == 0xff00ff00);
    op.depth = true;
    assert(ps4_gx_efb(0, &op) == 0x12345);

    op = (rl_gc_efb){.x = RL_GXVK_EFB_W - 1, .y = RL_GXVK_EFB_H - 1, .write = true, .value = 0xff456789};
    ps4_gx_efb(0, &op);
    op.write = false;
    assert(ps4_gx_efb(0, &op) == 0xff456789);
    op.y++;
    assert(ps4_gx_efb(0, &op) == 0);
    ps4_gx_set_mem1(NULL, 0);
}

static void check_texture_address(void)
{
    /* The native allocations here are low. Also check the top six bits of
     * the 46-bit Orbis address, including replacing a previously high base. */
    GnmTexture tex = {.tilingindex = GNM_TM_DISPLAY_LINEAR_ALIGNED};
    for (unsigned bits = 0; bits <= 6; ++bits) {
        uintptr_t addr = ((UINT64_C(63) >> bits) << 40) | UINT64_C(0x1234567800);
        sceGnmTexSetBaseAddress(&tex, (void *)addr);
        assert(tex.baseaddresshi == (addr >> 40));
        assert((uintptr_t)sceGnmTexGetBaseAddress(&tex) == addr);
    }
}

int main(void)
{
    check_texture_address();
    /* Exhaust the low descriptor arena on the final group, then overlap
     * that group from a second draw, before the next submit. */
    enum { triangles = (256 << 10) / (13 * 64) + 1 };
    static float verts[RLFL_VERTEX_FLOATS * 3 * triangles];
    static uint32_t regs[0x1208 + 4 * triangles];
    static uint8_t rgba[8 * 8 * 4];
    rlfl_draw d = {.vertex_count = 3 * triangles,
                   .vertices = verts,
                   .regs = regs,
                   .regs_words = sizeof regs / sizeof regs[0],
                   .scissor = {0, 0, RL_GXVK_EFB_W, RL_GXVK_EFB_H}};
    d.maps[0] = (rlfl_map){.used = 1, .id = 1, .width = 8, .height = 8, .rgba = rgba};
    ps4_gx_draw(&d);
    d.vertex_count = 3;
    ps4_gx_draw(&d);
    ps4_gx_sync();
    assert(submissions >= 2 && draws == triangles + 1);
    check_efb();
    ps4_gx_release();
    assert(!test_allocations);
    puts("GNM draw ordering across submissions, texture upload, EFB copy, clear and access passed");
}
