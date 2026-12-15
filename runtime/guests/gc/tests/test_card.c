/**
 * @file test_card.c
 * @brief Exercise EXI slot A via the same immediate and DMA operations as CARD.
 */
#include "runner.h"
#include "gc.h"
#include <stdio.h>
#include <string.h>

#define EXI 0xcc006800u
static void select_a(rl_gc *m, unsigned csr) { rl_gc_write(m, EXI, 4, csr); }
static void send_bytes(rl_gc *m, uint32_t v, unsigned n)
{
    rl_gc_write(m, EXI + 16, 4, v);
    rl_gc_write(m, EXI + 12, 4, (n - 1) * 16 + 5);
}
static void dma(rl_gc *m, int write)
{
    rl_gc_write(m, EXI + 4, 4, 0x5000);
    rl_gc_write(m, EXI + 8, 4, write ? 128 : 512);
    rl_gc_write(m, EXI + 12, 4, write ? 7 : 3);
}

TEST(gc_exi_card_page_persists_and_sector_erase_resets_it)
{
    const char *path = "gc-test-card.raw";
    rl_gc *m = rl_gc_create();
    CHECK(m != NULL);
    CHECK(!(rl_gc_read(m, EXI, 4) & 0x1000));
    CHECK(rl_gc_mount_card(m, path));
    CHECK(rl_gc_read(m, EXI, 4) & 0x1000);
    select_a(m, 0x80);
    send_bytes(m, 0, 2);
    rl_gc_write(m, EXI + 12, 4, 0x31);
    CHECK_EQ(rl_gc_read(m, EXI + 16, 4), 4);
    select_a(m, 0x0a);
    select_a(m, 0x80);
    send_bytes(m, 0x81010000, 2);
    select_a(m, 0x0a);
    rl_gc_write(m, RL_GC_PI_INTMR, 4, 16);
    select_a(m, 0x84);
    send_bytes(m, 0xf2005000, 4);
    send_bytes(m, 0, 1);
    select_a(m, 0x8c);
    CHECK(!rl_gc_external(m));
    memset(rl_gc_mem1(m) + 0x5000, 0x35, 128);
    dma(m, 1);
    CHECK(rl_gc_external(m));
    select_a(m, 0x09);
    CHECK(rl_gc_external(m));
    select_a(m, 0x03);
    CHECK(!rl_gc_external(m));
    rl_gc_destroy(m);
    m = rl_gc_create();
    CHECK(rl_gc_mount_card(m, path));
    for (int pass = 0; pass < 2; pass++) {
        select_a(m, 0x80);
        send_bytes(m, 0x52005000, 4);
        send_bytes(m, 0, 1);
        send_bytes(m, 0, 4);
        dma(m, 0);
        CHECK_EQ(rl_gc_mem1(m)[0x507f], pass ? 0xff : 0x35);
        CHECK_EQ(rl_gc_mem1(m)[0x5080], 0xff);
        select_a(m, 0);
        select_a(m, 0x80);
        send_bytes(m, 0xf1005000, 3);
        select_a(m, 0);
    }
    rl_gc_destroy(m);
    CHECK_EQ(remove(path), 0);
}
