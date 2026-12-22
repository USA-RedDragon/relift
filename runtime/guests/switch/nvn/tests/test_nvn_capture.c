/**
 * @file test_nvn_capture.c
 * @brief Captures at submit: a replay of a take reads the bytes as they were at that take, not later writes.
 */
#include "hos.h"
#include "nvn_test_vm.h"
#include "nvn_capture.h"
#include "runner.h"

#include <string.h>

/** @brief Pages the test marks as written since the last take, as the tracker would. */
static uint64_t dirty_lo, dirty_hi;

static bool test_dirty(uint64_t a) { return a >= dirty_lo && a < dirty_hi; }

TEST(nvn_a_replay_reads_its_take_and_not_later_writes)
{
    static uint8_t mem[16 * 65536];
    nvn_test_guest_memory(mem, sizeof mem);
    const uint64_t pg = hos.vm.host_page;
    if (!T_PREREQUISITE("host pages fit the capture fixture", pg <= sizeof mem / 8))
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

TEST(nvn_a_replay_view_is_live_until_the_guest_writes_after_its_take)
{
    static uint8_t mem[16 * 65536];
    nvn_test_guest_memory(mem, sizeof mem);
    const uint64_t pg = hos.vm.host_page;
    if (!T_PREREQUISITE("host pages fit the capture fixture", pg <= sizeof mem / 4))
        return;
    nvn_capture_force(1);
    nvn_capture_written_hook(test_dirty);
    dirty_lo = dirty_hi = 0;
    memset(mem, 0x66, pg);
    uint64_t t = nvn_capture_begin();
    CHECK(nvn_capture_add(t, mem, 0, pg));
    /* A replay reading live: the pointer into guest memory itself. */
    nvn_capture_replay_begin(0);
    CHECK(nvn_capture_view(mem, 16, 8) == mem + 16);
    /* A replay of take t with nothing written since: live too. */
    nvn_capture_replay_begin(t);
    CHECK(nvn_capture_view(mem, 16, 8) == mem + 16);
    /* The guest writes the page after the take: the replay's view holds the take's bytes, not the new ones. */
    memset(mem, 0x77, pg);
    dirty_lo = 0;
    dirty_hi = pg;
    const uint8_t *v = nvn_capture_view(mem, 16, 8);
    CHECK(v != mem + 16);
    CHECK_EQ(v[0], 0x66);
    CHECK_EQ(v[7], 0x66);
    nvn_capture_replay_begin(0);
    CHECK(nvn_capture_view(mem, 16, 8) == mem + 16);
    nvn_capture_written_hook(NULL);
    nvn_capture_force(0);
}

TEST(nvn_a_capture_past_the_kept_ring_is_gone)
{
    static uint8_t mem[65536];
    nvn_test_guest_memory(mem, sizeof mem);
    uint64_t first = nvn_capture_begin();
    CHECK(nvn_capture_add(first, mem, 0, 64));
    for (unsigned i = 0; i < NVN_CAPTURE_KEEP; i++)
        nvn_capture_begin();
    CHECK(!nvn_capture_add(first, mem, 0, 64));
    CHECK_EQ(nvn_capture_last(), first + NVN_CAPTURE_KEEP);
}

TEST(nvn_a_flush_takes_no_capture_when_captures_are_taken_at_submit_only)
{
    static uint8_t mem[4096];
    nvn_capture_force(1);
    nvn_capture_at_flush_force(1);
    uint64_t before = nvn_capture_last();
    CHECK(nvn_capture_take_flush(mem) == before + 1);
    nvn_capture_at_flush_force(0);
    CHECK_EQ(nvn_capture_take_flush(mem), 0u);
    CHECK_EQ(nvn_capture_last(), before + 1);
    /* the submit's take still takes */
    CHECK(nvn_capture_take(mem) == before + 2);
    nvn_capture_at_flush_force(-1);
    nvn_capture_force(0);
}
