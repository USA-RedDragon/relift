/** @file gx_feedback.c
 * @brief Synthetic GX packets to PE MMIO, through the real fragment shader. No guest program or frame capture.
 */
#include "gc.h"
#include "gxvk.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static rlfl *gpu;
static rl_gc *machine;
static unsigned failures;

static void send_bytes(const uint8_t *bytes, size_t len)
{
    if (rlfl_write(gpu, bytes, len)) {
        fprintf(stderr, "gx_feedback: %s\n", rlfl_error(gpu));
        exit(1);
    }
}

static void word(uint32_t w)
{
    const uint8_t bytes[] = { w >> 24, w >> 16, w >> 8, w };
    send_bytes(bytes, sizeof bytes);
}

static uint32_t bits(float x)
{
    uint32_t v;
    memcpy(&v, &x, sizeof v);
    return v;
}

static void bp(unsigned reg, unsigned v)
{
    send_bytes((const uint8_t[]){ 0x61 }, 1);
    word(reg << 24 | v);
}

static void xf(unsigned reg, unsigned v)
{
    send_bytes((const uint8_t[]){ 0x10 }, 1);
    word(reg);
    word(v);
}

static void scissor(unsigned x, unsigned y, unsigned w, unsigned h)
{
    bp(0x20, (y + 342) | (x + 342) << 12);
    bp(0x21, (y + h + 341) | (x + w + 341) << 12);
}

/** @brief Identity position and orthographic projection; unlit RGBA8 from the vertex; no colour writes. */
static void setup(void)
{
    send_bytes((const uint8_t[]){ 8, 0x50 }, 2);
    word(1 << 13 | 1 << 9);
    send_bytes((const uint8_t[]){ 8, 0x70 }, 2);
    word(1 | 4 << 1 | 1 << 13 | 5 << 14);
    for (unsigned k = 0; k < 3; k++) {
        xf(5 * k, bits(1));
        xf(0x1020 + 2 * k, bits(1));
    }
    const float viewport[] = { 320, -240, 16777215, 662, 582, 16777215 };
    for (unsigned k = 0; k < 6; k++)
        xf(0x101A + k, bits(viewport[k]));
    xf(0x1026, 1);
    xf(0x1009, 1);
    xf(0x100E, 1);
    xf(0x1010, 1);
    bp(0, 1 << 4);
    bp(0x28, 0x38);
    bp(0xC0, 0xFFFA | 1 << 19);
    bp(0xC1, 7 << 13 | 7 << 10 | 7 << 7 | 5 << 4 | 1 << 19);
    bp(0x59, 171 | 171 << 10);
    bp(0xF3, 7 << 16 | 7 << 19);
    scissor(0, 0, 640, 480);
}

static void triangle(unsigned x, unsigned y, unsigned side)
{
    send_bytes((const uint8_t[]){ 0x90, 0, 3 }, 3);
    for (unsigned k = 0; k < 3; k++) {
        word(bits((x + (k == 1 ? side : 0)) / 320.0f - 1));
        word(bits(1 - (y + (k == 2 ? side : 0)) / 240.0f));
        word(bits(-0.5f));
        word(0xFFFFFFFF);
    }
}

static void expect(unsigned offset, unsigned want)
{
    unsigned got = rl_gc_read(machine, 0xCC001000u + offset, 2);
    if (got != want) {
        fprintf(stderr, "gx_feedback: PE %02x: expected %u, got %u\n", offset, want, got);
        failures++;
    }
}

static void box(unsigned l, unsigned r, unsigned t, unsigned b)
{
    expect(0x10, l);
    expect(0x12, r);
    expect(0x14, t);
    expect(0x16, b);
}

static void bounds(void)
{
    bp(0x55, 1023);
    bp(0x56, 1023);
    /* A side-two triangle covers just (13, 21); Dolphin SW Tev.cpp:674-677 expands that to the whole quad. */
    triangle(13, 21, 2);
    box(12, 13, 20, 21);
    triangle(100, 100, 8);
    box(12, 13, 20, 21);
    bp(0x55, 1023);
    bp(0x52, 1 << 14);
    triangle(100, 100, 8);
    box(1023, 0, 20, 21);
    bp(0x55, 1023);
    scissor(31, 41, 4, 4);
    triangle(30, 40, 16);
    box(30, 35, 20, 45);
    bp(0x56, 1023);
    bp(0xF3, 0);
    triangle(30, 40, 16);
    bp(0xF3, 7 << 16 | 7 << 19);
    bp(0x40, 1);
    triangle(30, 40, 16);
    box(30, 35, 1023, 0);
    bp(0x55, 37 | 42 << 10);
    bp(0xFE, 0x3FF);
    bp(0x55, 19);
    box(19, 42, 1023, 0);
    /* An identical seed after an intervening draw must still take effect, without a CPU wait. */
    bp(0x40, 15);
    triangle(30, 40, 16);
    bp(0x56, 1023);
    box(19, 42, 1023, 0);
    rl_gc_write(machine, 0xCC001010, 2, 99);
    box(19, 42, 1023, 0);
}

static void counters(uint32_t in_early, uint32_t out_early, uint32_t in_late, uint32_t out_late, uint32_t blend)
{
    const uint32_t want[] = { in_early, out_early, in_late, out_late, blend };
    for (unsigned i = 0; i < 5; i++) {
        expect(0x18 + i * 4 + 2, want[i] >> 16);
        expect(0x18 + i * 4, want[i] & 0xFFFF);
    }
}

static void metrics(rl_gxvk *vk)
{
    /* The triangle fills the 8x8 scissor. Each pass issues 16 groups of four pixels. */
    scissor(32, 40, 8, 8);
    bp(0x57, 0xAAA);
    for (unsigned early = 0; early < 2; early++) {
        bp(0x43, early << 6);
        bp(0x40, 15);
        triangle(30, 38, 24);
        bp(0xF3, 0);
        triangle(30, 38, 24);
        bp(0xF3, 7 << 16 | 7 << 19);
        bp(0x40, 1);
        triangle(30, 38, 24);
    }
    counters(48, 32, 32, 16, 32);
    bp(0x57, 0);
    counters(0, 0, 0, 0, 0);
    /* Seed just below a guest halfword carry and a raw pixel-count carry. */
    const uint32_t seed[] = { 0x3FFFC, 0, 0xFFFFFFFC, 0 };
    rl_gxvk_feedback_write(vk, 4, seed, 4);
    bp(0x40, 15);
    triangle(30, 38, 24);
    counters(0x1000F, 0x4000000F, 0, 0, 16);
    bp(0x57, 0);
    triangle(30, 38, 24);
    bp(0x57, 0);
    counters(0, 0, 0, 0, 0);
}

int main(void)
{
    setenv("VK_LOADER_DRIVERS_SELECT", "*lvp*", 0);
    rl_gxvk_require();
    rl_gxvk *vk = rl_gxvk_create();
    if (!vk)
        return 77;
    machine = rl_gc_create();
    if (!machine)
        return 1;
    rlfl_sink sink;
    rl_gxvk_sink(vk, &sink);
    gpu = rlfl_new(rl_gc_mem1(machine), RL_GC_MEM1_SIZE, &sink);
    if (!gpu || rlfl_set_pe(gpu, rl_gxvk_pe(vk)))
        return 1;
    rl_gc_set_pe_feedback(machine, rl_gxvk_pe_read, vk);
    setup();
    bounds();
    metrics(vk);
    printf("gx_feedback: PE %u, %u failures\n", rl_gxvk_pe(vk), failures);
    rlfl_free(gpu);
    rl_gc_destroy(machine);
    rl_gxvk_destroy(vk);
    return failures != 0;
}
