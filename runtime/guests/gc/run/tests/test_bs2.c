/**
 * @file test_bs2.c
 * @brief BS2 must load the apploader and honor its requests before entering a DOL.
 */
#include "gcmain.h"
#include "ppc.h"
#include "runner.h"
#include <stdio.h>
#include <string.h>

static void word(uint8_t *p, uint32_t v)
{
    for (int i = 3; i >= 0; --i, v >>= 8)
        p[i] = (uint8_t)v;
}

static void expect(uint64_t a, uint64_t b) { CHECK_EQ(a, b); }

static uint64_t callbacks(rl_ctx *c, uint8_t *ram)
{
    expect(c->r[3], 0x80003100);
    expect(ram[0x1200000], 0x47);
    expect(ram[0x8000], 0);
    word(ram + 0x3100, 0x81200004);
    word(ram + 0x3104, 0x81200008);
    word(ram + 0x3108, 0x8120000c);
    return c->lr;
}

static uint64_t init(rl_ctx *c, uint8_t *ram)
{
    expect(c->r[3], 0x81300000);
    ram[0x4000] = 1;
    return c->lr;
}

static uint64_t request(rl_ctx *c, uint8_t *ram)
{
    expect(c->r[3], 0x81300004);
    expect(c->r[4], 0x81300008);
    expect(c->r[5], 0x8130000c);
    word(ram + 0x1300004, 0x80008000);
    word(ram + 0x1300008, 4);
    word(ram + 0x130000c, 0x2480);
    c->r[3] = ram[0x4000]++ == 1;
    return c->lr;
}

static uint64_t finish(rl_ctx *c, uint8_t *ram)
{
    expect(ram[0x4000], 3);
    expect(memcmp(ram + 0x8000, "test", 4), 0);
    c->r[3] = 0x80008000;
    return c->lr;
}

TEST(gc_bs2_runs_callbacks_and_copies_disc_data)
{
    static const rl_guest_desc guest = {.name = "gc-test", .page_size = 0x1000, .address_bits = 32, .tick_hz = RL_GC_CPU_HZ};
    CHECK_EQ(rl_core_init(&guest, rl_ppc_cpu()), 0);
    rl_units_reset();
    static const rl_fn_entry fns[] = {{0x81200000, 4, 0, callbacks}, {0x81200004, 4, 0, init},
                                      {0x81200008, 4, 0, request}, {0x8120000c, 4, 0, finish}};
    static const rl_unit u = {.abi_version = RL_ABI_VERSION, .ctx_size = sizeof(rl_ctx), .fn_count = 4,
                              .fns = fns, .name = "loader"};
    const rl_unit *list[] = {&u};
    CHECK_EQ(rl_units_register(list, 1), 0);
    struct rl_thread *t = rl_thread_alloc();
    CHECK(t != NULL);
    rl_thread_bind(t);
    rl_gc *m = rl_gc_create();
    rl_gc_run_attach(m);
    uint8_t image[0x2484] = "GN4E01";
    word(image + 28, 0xc2339f3d);
    word(image + 0x2450, 0x81200000);
    word(image + 0x2454, 32);
    image[0x2460] = 0x47;
    memcpy(image + 0x2480, "test", 4);
    const char *path = "gc-bs2-test.gcm";
    FILE *f = fopen(path, "wbx");
    CHECK(f != NULL);
    CHECK_EQ(fwrite(image, 1, sizeof image, f), sizeof image);
    CHECK_EQ(fclose(f), 0);
    CHECK(rl_gc_mount_disc(m, path));
    uint8_t *ram = rl_gc_mem1(m);
    ram[0x8000] = 42;
    uint32_t entry = 0;
    CHECK(rl_gc_bs2(m, t->ctx, ram, &entry));
    CHECK_EQ(entry, 0x80008000);
    CHECK_EQ(memcmp(ram, image, 32), 0);
    CHECK_EQ(ram[0x20], 0x0d);
    CHECK_EQ(ram[0x28], 1);
    rl_gc_destroy(m);
    CHECK_EQ(remove(path), 0);
}