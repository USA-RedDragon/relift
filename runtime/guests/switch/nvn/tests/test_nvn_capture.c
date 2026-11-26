/**
 * @file test_nvn_capture.c
 * @brief Captures at submit: a replay of a take reads the bytes as they were at that take, not later writes.
 */
#include "hos.h"
#include "nvn_capture.h"
#include "runner.h"

#include <string.h>

/** @brief Pages the test marks as written since the last take, as the tracker would. */
static uint64_t dirty_lo, dirty_hi;

static bool test_dirty(uint64_t a) { return a >= dirty_lo && a < dirty_hi; }

TEST(nvn_a_replay_reads_its_take_and_not_later_writes)
{
    if (!hos.vm.host_page)
        hos.vm.host_page = 4096;
    const uint64_t pg = hos.vm.host_page;
    static uint8_t mem[16 * 65536];
    if (pg * 8 > sizeof mem)
        return;
    nvn_capture_written_hook(test_dirty);
    dirty_lo = dirty_hi = 0;
    uint64_t late0, b, t, ns, late;
    nvn_capture_stats(&late0, &b, &t, &ns);
    /* Take 1: page 1 holds 0x11 (written before it). */
    memset(mem, 0, pg * 8);
    memset(mem + pg, 0x11, pg);
    uint64_t t1 = nvn_capture_begin();
    CHECK(nvn_capture_add(t1, mem, pg, pg));
    /* The guest goes on: page 1 becomes 0x22 and page 2 (never captured) 0x33; take 2 takes both. */
    memset(mem + pg, 0x22, pg);
    memset(mem + 2 * pg, 0x33, pg);
    uint64_t t2 = nvn_capture_begin();
    CHECK(t2 == t1 + 1);
    CHECK(nvn_capture_add(t2, mem, pg, 2 * pg));
    /* Then page 1 becomes 0x44, not taken yet (dirty in the tracker); page 3 is never written. */
    memset(mem + pg, 0x44, pg);
    memset(mem + 3 * pg, 0x55, pg);
    dirty_lo = pg;
    dirty_hi = 2 * pg;
    uint8_t got[16];
    /* The replay of take 1 reads page 1 as at take 1, though two later writes happened. */
    nvn_capture_read(t1, mem, pg + 8, got, sizeof got);
    for (unsigned i = 0; i < sizeof got; i++)
        CHECK_EQ(got[i], 0x11);
    /* The replay of take 2 reads take 2's bytes, not the write after it. */
    nvn_capture_read(t2, mem, pg + pg - 8, got, 8);
    for (unsigned i = 0; i < 8; i++)
        CHECK_EQ(got[i], 0x22);
    /* A page not written since a take reads live. */
    nvn_capture_read(t1, mem, 3 * pg, got, 4);
    CHECK_EQ(got[0], 0x55);
    /* A read over two pages takes each page by its own rule: page 1 from take 2, page 2 live (same bytes). */
    nvn_capture_read(t2, mem, 2 * pg - 4, got, 8);
    CHECK_EQ(got[0], 0x22);
    CHECK_EQ(got[7], 0x33);
    nvn_capture_stats(&late, &b, &t, &ns);
    CHECK_EQ(late, late0);
    /* Page 2 as at take 1: written since (take 2 has it) and in no capture at or before take 1: read live, late. */
    nvn_capture_read(t1, mem, 2 * pg, got, 4);
    CHECK_EQ(got[0], 0x33);
    nvn_capture_stats(&late, &b, &t, &ns);
    CHECK_EQ(late, late0 + 1);
    nvn_capture_written_hook(NULL);
}

TEST(nvn_a_capture_past_the_kept_ring_is_gone)
{
    if (!hos.vm.host_page)
        hos.vm.host_page = 4096;
    static uint8_t mem[65536];
    uint64_t first = nvn_capture_begin();
    CHECK(nvn_capture_add(first, mem, 0, 64));
    for (unsigned i = 0; i < NVN_CAPTURE_KEEP; i++)
        nvn_capture_begin();
    CHECK(!nvn_capture_add(first, mem, 0, 64));
    CHECK_EQ(nvn_capture_last(), first + NVN_CAPTURE_KEEP);
}
