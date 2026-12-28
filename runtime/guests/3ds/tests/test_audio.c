/**
 * @file test_audio.c
 * @brief Authored IPC probes using libctru's command headers and kernel events.
 */
#include "ctr.h"
#include "services.h"
#include "dsp.h"
#include <relift/audio.h>
#include <relift/datacheck.h>
#ifdef CTR_DSP_PROBE
#include <relift/teak/dispatch.h>
#include "uploads.h"
#endif
#include "runner.h"

#include <stdlib.h>
#include <string.h>

#include "ctr_client.h"

TEST(dsp_dram_word_range_is_independent_of_upload)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    uint32_t h = service(c, "dsp::DSP"), out[16];
    CHECK(h);
    for (uint32_t word = 0; word < 0x20000; ++word) {
        uint32_t addr = call(c, h, (uint32_t[]){0xc0040, word});
        CHECK_EQ(addr, 0x1ff40000 + word * 2);
        CHECK(ctr_mem_ok(addr, 2, true));
    }
    CHECK_EQ(request(c, h, (uint32_t[]){0xc0040, 0x20000}, 2, out), RL_OK);
    CHECK_EQ(out[1], CTR_INVALID_ADDRESS);
    CHECK_EQ(request(c, h, (uint32_t[]){0xc0042, 1, 0, CTR_CUR_PROCESS}, 4, out), RL_OK);
    CHECK_EQ(out[1], CTR_WRONG_ARG);
}

TEST(dsp_converts_both_word_banks_and_checks_cache_ranges)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    CHECK(c);
    uint32_t dsp = service(c, "dsp::DSP");
    CHECK(dsp != 0);
    if (!dsp)
        return;
    uint32_t out[16];
    for (unsigned bank = 0; bank < 2; bank++) {
        uint32_t convert[] = { 0xC0040, 0x1234 + bank * 0x10000 };
        CHECK_EQ(request(c, dsp, convert, 2, out), RL_OK);
        CHECK_EQ(out[1], CTR_OK);
        CHECK_EQ(out[2], 0x1FF42468u + bank * 0x20000);
        CHECK(ctr_mem_ok(out[2], 4, true));
    }
    uint32_t flush[] = { 0x130082, BUF, 16, 0, CTR_CUR_PROCESS };
    CHECK_EQ(request(c, dsp, flush, 5, out), RL_OK);
    CHECK_EQ(out[1], CTR_OK);
    flush[0] = 0x140082;
    flush[1] = BUF + 0xFFFC;
    CHECK_EQ(request(c, dsp, flush, 5, out), RL_OK);
    CHECK_EQ(out[1], CTR_INVALID_ADDRESS);
    uint32_t sem[] = { 0x160000 };
    CHECK_EQ(request(c, dsp, sem, 1, out), RL_OK);
    ctr_event *e = ctr_handle_kind(ctr_self(c), out[3], CTR_K_EVENT);
    CHECK(e && !e->signaled);
    CHECK_EQ(request(c, dsp, sem, 1, out), RL_OK);
    CHECK(ctr_handle_kind(ctr_self(c), out[3], CTR_K_EVENT) == e);
}

/** @brief A two-record DSP1 container with zero data, not executable code. */
static void component(void)
{
    ctr_write32(BUF + 0x100, 0x31505344);
    ctr_write32(BUF + 0x104, 0x308);
    ctr_write32(BUF + 0x108, 0xFFFF);
    ctr_write32(BUF + 0x10C, 0x01020000);
    ctr_write32(BUF + 0x120, 0x300);
    ctr_write32(BUF + 0x128, 4);
    ctr_write32(BUF + 0x150, 0x304);
    ctr_write32(BUF + 0x158, 4);
    ctr_write32(BUF + 0x15C, 0x02000000);
    static const uint8_t digest[] = {
        0xdf, 0x3f, 0x61, 0x98, 0x04, 0xa9, 0x2f, 0xdb, 0x40, 0x57, 0x19, 0x2d, 0xc4, 0x3d, 0xd7, 0x48,
        0xea, 0x77, 0x8a, 0xdc, 0x52, 0xbc, 0x49, 0x8c, 0xe8, 0x05, 0x24, 0xc0, 0x14, 0xb8, 0x11, 0x19
    };
    ctr_write(BUF + 0x130, digest, sizeof digest);
    ctr_write(BUF + 0x160, digest, sizeof digest);
#ifdef CTR_DSP_PROBE
    ctr_p.uploads = rl_3ds_uploads;
#else
    static char hash[65];
    static const rl_3ds_dsp uploads[] = { { .digest = hash, .size = 0x308 }, { 0 } };
    rl_data_sha256((const uint8_t *)ctr_p.vm.base + BUF, 0x308, hash);
    ctr_p.uploads = uploads;
#endif
}

TEST(dsp_identity_includes_header_and_total_size)
{
    if (!T_FIXTURE(boot()))
        return;
    component();
    const uint8_t *bytes = (const uint8_t *)ctr_p.vm.base + BUF;
    CHECK(ctr_dsp_identify(bytes, 0x308));
    CHECK(!ctr_dsp_identify(bytes, 0x306));
    ctr_write32(BUF, 1);
    CHECK(!ctr_dsp_identify(bytes, 0x308));
    ctr_write32(BUF, 0);
    ctr_write32(BUF + 0x304, 1);
    CHECK(!ctr_dsp_identify(bytes, 0x308));
}

static rl_audio_input source;
static unsigned opens, closes;

static rl_audio_input *input_open(void)
{
    opens++;
    return &source;
}

static void input_close(rl_audio_input *in)
{
    CHECK(in == &source);
    closes++;
}

static uint32_t input_read(rl_audio_input *in, uint32_t rate, int16_t *pcm, uint32_t count)
{
    if (in != &source || rate != CTR_TICK_HZ / 8192) {
        t_fail(__FILE__, __LINE__, "capture stream or rate", rate, CTR_TICK_HZ / 8192, 1);
        return 0;
    }
    for (uint32_t i = 0; i < count; i++)
        pcm[i] = (int16_t)(i ? 0x1234 : -256);
    return count;
}

static const rl_audio_backend mic_backend = {
    .name = "3ds-mic", .input_open = input_open, .input_read = input_read, .input_close = input_close
};

TEST(csnd_cache_commands_require_linear_ranges)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    uint32_t h = service(c, "csnd:SND"), va, out[16];
    CHECK_EQ(ctr_control_memory(0x10003, 0, 0, CTR_PAGE, 3, &va), CTR_OK);
    for (unsigned id = 9; id <= 11; ++id) {
        uint32_t args[] = {id << 16 | 0x82, va, CTR_PAGE, 0, CTR_CUR_PROCESS};
        CHECK_EQ(request(c, h, args, 5, out), RL_OK);
        CHECK_EQ(out[1], CTR_OK);
        args[1] = BUF;
        CHECK_EQ(request(c, h, args, 5, out), RL_OK);
        CHECK_EQ(out[1], CTR_INVALID_POINTER);
        args[1] = ctr_p.profile->linear_base + ctr_p.profile->linear_size - CTR_PAGE;
        CHECK_EQ(request(c, h, args, 5, out), RL_OK);
        CHECK_EQ(out[1], CTR_OK);
        ++args[2];
        CHECK_EQ(request(c, h, args, 5, out), RL_OK);
        CHECK_EQ(out[1], CTR_INVALID_POINTER);
        args[2] = UINT32_MAX;
        CHECK_EQ(request(c, h, args, 5, out), RL_OK);
        CHECK_EQ(out[1], CTR_INVALID_POINTER);
        args[4] = h;
        CHECK_EQ(request(c, h, args, 5, out), RL_OK);
        CHECK_EQ(out[1], CTR_INVALID_HANDLE);
    }
}

TEST(csnd_sessions_own_distinct_init_handles_and_offsets)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    uint32_t first = service(c, "csnd:SND"), second = service(c, "csnd:SND");
    CHECK(first && second && first != second);
    const uint32_t init[] = {0x10140, 0x21d4, 0x2000, 0x2008, 0x2188, 0x2198};
    const uint32_t small[] = {0x10140, 0x2c0, 0x100, 0x108, 0x228, 0x238};
    uint32_t a[16], b[16];
    CHECK_EQ(request(c, first, init, 6, a), RL_OK);
    CHECK_EQ(a[1], CTR_OK);
    CHECK_EQ(request(c, second, small, 6, b), RL_OK);
    CHECK_EQ(b[1], CTR_OK);
    CHECK_EQ(b[0], 0x10043);
    CHECK_EQ(b[2], 0x4000000);
    CHECK(ctr_handle_kind(ctr_self(c), b[3], CTR_K_MUTEX));
    CHECK(a[3] != b[3]);
    ctr_memblock *x = ctr_handle_kind(ctr_self(c), a[4], CTR_K_MEMBLOCK);
    ctr_memblock *y = ctr_handle_kind(ctr_self(c), b[4], CTR_K_MEMBLOCK);
    CHECK(x && y && x != y);
    CHECK_EQ(x->size, 3 * CTR_PAGE);
    CHECK_EQ(y->size, CTR_PAGE);
    uint32_t mem = CTR_SHARED_BASE;
    CHECK_EQ(ctr_memblock_map(y, mem, 3), CTR_OK);
    CHECK_EQ(ctr_read32(mem + 0x108), 0);
    CHECK_EQ(ctr_handle_close(first), CTR_OK);
    CHECK_EQ(call(c, second, (uint32_t[]){0x50000}), 0xffffff00);
    ctr_write32(mem, 0x300ffff);
    ctr_write32(mem + 0x108, 0xaabbccdd);
    call(c, second, (uint32_t[]){0x30040, 0});
    CHECK_EQ(ctr_read32(mem + 0x108), 0xaabbcc00);
    call(c, second, (uint32_t[]){0x20000});
    CHECK_EQ(ctr_memblock_unmap(y, mem), CTR_OK);
    CHECK_EQ(request(c, second, init, 6, b), RL_OK);
    CHECK_EQ(b[1], CTR_OK);
    CHECK_EQ(ctr_handle_close(second), CTR_OK);
}

TEST(csnd_publishes_channel_and_capture_records_at_supplied_offsets)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    uint32_t h = service(c, "csnd:SND"), reply[16];
    CHECK(h);
    uint32_t init[] = {0x10140, 0x1000, 0x100, 0x120, 0x300, 0x340};
    CHECK_EQ(request(c, h, init, 6, reply), RL_OK);
    CHECK_EQ(reply[1], CTR_OK);
    CHECK_EQ(reply[2], 0x4000000);
    ctr_memblock *block = ctr_handle_kind(ctr_self(c), reply[4], CTR_K_MEMBLOCK);
    CHECK(block);
    uint32_t mem = CTR_SHARED_BASE;
    CHECK_EQ(ctr_memblock_map(block, mem, 3), CTR_OK);
    CHECK_EQ(call(c, h, (uint32_t[]){0x50000}), 0xffffff00);
    CHECK_EQ(call(c, h, (uint32_t[]){0x70000}), 0);
    ctr_write32(mem + 0x300, 0x112233ff);
    ctr_write32(mem + 0x304, 0xdeadbeef);
    ctr_write32(mem + 0x308, 0x89abcdef);
    ctr_write32(mem + 0x12c, 0x123456ff);
    ctr_write32(mem + 0x130, 0xee000000);
    ctr_write32(mem, 0xb0020);
    ctr_write32(mem + 8, 9);
    ctr_write32(mem + 12, 0xffe1);
    ctr_write32(mem + 16, 42);
    ctr_write32(mem + 32, 0x300ffff);
    call(c, h, (uint32_t[]){0x30040, 0});
    CHECK_EQ(ctr_read32(mem + 4), 1);
    CHECK_EQ(ctr_read32(mem + 0x12c), 0x12345600);
    CHECK_EQ(ctr_read32(mem + 0x130), 0xee2affe1);
    CHECK_EQ(ctr_read32(mem + 0x300), 0x11223300);
    CHECK_EQ(ctr_read32(mem + 0x304), 0);
    CHECK_EQ(ctr_read32(mem + 0x308), 0x89abcdef);
    CHECK_EQ(ctr_memblock_unmap(block, mem), CTR_OK);
    call(c, h, (uint32_t[]){0x20000});
}

static void split_buffer(bool microphone)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    uint32_t h = service(c, microphone ? "mic:u" : "ir:USER");
    uint32_t base = CTR_HEAP_BASE, addr = base + CTR_PAGE, result, reply[16];
    CHECK_EQ(ctr_control_memory(3, base, 0, 2 * CTR_PAGE, 3, &result), CTR_OK);
    ctr_memblock *first = ctr_p.private_backings;
    CHECK_EQ(ctr_control_memory(3, addr + CTR_PAGE, 0, CTR_PAGE, 3, &result), CTR_OK);
    ctr_memblock *second = ctr_p.private_backings;
    c->r[0] = 3;
    c->r[1] = addr;
    c->r[2] = 2 * CTR_PAGE;
    c->r[3] = 3;
    CHECK_EQ(svc(c, 0x1e), RL_OK);
    CHECK_EQ(c->r[0], CTR_OK);
    uint32_t block = c->r[1];
    uint32_t mic[] = {0x10042, 2 * CTR_PAGE, 0, block};
    uint32_t ir[] = {0x180182, 2 * CTR_PAGE, CTR_PAGE - 36, 2, 64, 2, 4, 0, block};
    uint32_t edge = addr + CTR_PAGE;
    ctr_write32(edge - 4, 0x12345678);
    ctr_write32(edge, 0x12345678);
    CHECK_EQ(request(c, h, microphone ? mic : ir, microphone ? 4 : 9, reply), RL_OK);
    if (!first || !second || first->mapped != base || second->mapped != edge) {
        CHECK_EQ(reply[1], CTR_INVALID_ADDRESS);
        return;
    }
    CHECK_EQ(reply[1], CTR_OK);
    CHECK_EQ(ctr_handle_close(block), CTR_OK);
    CHECK_EQ(first->o.refs, 2);
    CHECK_EQ(second->o.refs, 2);
    if (microphone) {
        call(c, h, (uint32_t[]){0x30140, 1, 0, CTR_PAGE - 2, 8, 1});
        ctr_mic_tick(16384);
        CHECK_EQ(ctr_read32(edge - 4), 0xffff5678);
        CHECK_EQ(ctr_read32(edge), 0x1234ffff);
        CHECK_EQ(ctr_read32(edge + CTR_PAGE - 4), CTR_PAGE + 2);
    } else {
        CHECK_EQ(ctr_read32(addr + 12), 0x10000);
        CHECK_EQ(ctr_read32(edge - 4), 0);
        CHECK_EQ(ctr_read32(edge), 0);
        ctr_write32(edge - 4, 1);
        ctr_write32(edge, 2);
    }
    ctr_obj_ref(&first->o);
    ctr_obj_ref(&second->o);
    CHECK_EQ(ctr_control_memory(1, base, 0, 3 * CTR_PAGE, 0, &result), CTR_OK);
    CHECK_EQ(ctr_control_memory(3, base, 0, 3 * CTR_PAGE, 3, &result), CTR_OK);
    ctr_write32(edge - 4, 0x12345678);
    ctr_write32(edge, 0x12345678);
    ctr_write32(edge + CTR_PAGE - 4, 0x11223344);
    uint8_t *a = first->shm.host, *b = second->shm.host;
    if (microphone) {
        ctr_mic_tick(16384);
        CHECK_EQ(b[2], 255);
        CHECK_EQ(b[5], 255);
    } else {
        call(c, h, (uint32_t[]){0x40000});
        CHECK_EQ(a[2 * CTR_PAGE - 4], 0);
        CHECK_EQ(b[0], 0);
    }
    CHECK_EQ(ctr_read32(edge - 4), 0x12345678);
    CHECK_EQ(ctr_read32(edge), 0x12345678);
    CHECK_EQ(ctr_read32(edge + CTR_PAGE - 4), 0x11223344);
    CHECK_EQ(ctr_handle_close(h), CTR_OK);
    CHECK_EQ(first->o.refs, 1);
    CHECK_EQ(second->o.refs, 1);
    ctr_obj_unref(&first->o);
    ctr_obj_unref(&second->o);
}

TEST(mic_retains_two_allocations_across_heap_reuse) { split_buffer(true); }
TEST(iruser_clears_a_queue_split_between_allocations) { split_buffer(false); }

TEST(mic_map_resets_only_the_selected_cursor_and_retains_the_handle)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    uint32_t h = service(c, "mic:u"), block, out[16];
    c->r[0] = 3;
    c->r[1] = 0;
    c->r[2] = CTR_PAGE;
    c->r[3] = 3;
    CHECK_EQ(svc(c, 0x1e), RL_OK);
    CHECK_EQ(c->r[0], CTR_OK);
    block = c->r[1];
    ctr_memblock *b = ctr_handle_kind(ctr_self(c), block, CTR_K_MEMBLOCK);
    CHECK(b);
    c->r[0] = block;
    c->r[1] = CTR_SHARED_BASE;
    c->r[2] = 3;
    c->r[3] = CTR_PERM_DONTCARE;
    CHECK_EQ(svc(c, 0x1f), RL_OK);
    CHECK_EQ(c->r[0], CTR_OK);
    uint32_t last = CTR_SHARED_BASE + CTR_PAGE - 4;
    ctr_write32(last, 0x11223344);
    ctr_write32(last - 4, 0x55667788);
    uint32_t args[] = {0x10042, CTR_PAGE + 1, 0, block};
    CHECK_EQ(request(c, h, args, 4, out), RL_OK);
    CHECK_EQ(out[1], CTR_INVALID_SIZE);
    CHECK_EQ(ctr_read32(last), 0x11223344);
    args[1] = CTR_PAGE;
    CHECK_EQ(request(c, h, args, 4, out), RL_OK);
    CHECK_EQ(out[0], 0x10040);
    CHECK_EQ(out[1], CTR_OK);
    CHECK_EQ(ctr_read32(last), 0);
    CHECK_EQ(ctr_read32(last - 4), 0x55667788);
    CHECK_EQ(request(c, h, args, 4, out), RL_OK);
    CHECK_EQ(out[1], CTR_INVALID_COMBINATION);
    CHECK_EQ(ctr_handle_close(block), CTR_OK);
    call(c, h, (uint32_t[]){0x30140, 1, 0, 0, 4, 0});
    ctr_mic_tick(16384);
    CHECK_EQ(ctr_read32(last), 4);
    call(c, h, (uint32_t[]){0x20000});
    CHECK_EQ(ctr_memblock_unmap(b, CTR_SHARED_BASE), CTR_OK);
}

TEST(mic_writes_through_private_mapping_and_follows_unmap)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    uint32_t m = service(c, "mic:u"), h, out[16], va = CTR_SHARED_BASE;
    CHECK(m);
    CHECK_EQ(ctr_memblock_create(0, CTR_PAGE, 3, 3, &h), CTR_OK);
    ctr_memblock *block = ctr_handle_kind(ctr_self(c), h, CTR_K_MEMBLOCK);
    CHECK(block);
    uint64_t size = block->shm.size;
    block->shm.size = 0;
    uint32_t result = ctr_memblock_map(block, va, CTR_PERM_R);
    block->shm.size = size;
    CHECK_EQ(result, CTR_OK);
    CHECK(block->private_map);
    CHECK_EQ(request(c, m, (uint32_t[]){0x10042, CTR_PAGE, 0, h}, 4, out), RL_OK);
    CHECK_EQ(out[1], CTR_OK);
    call(c, m, (uint32_t[]){0x30140, 1, 0, 4, 8, 0});
    ctr_mic_tick(16384);
    CHECK_EQ(ctr_read32(va + 4), UINT32_MAX);
    CHECK_EQ(ctr_read32(va + CTR_PAGE - 4), 8);
    CHECK_EQ(ctr_memblock_unmap(block, va), CTR_OK);
    uint32_t next;
    CHECK_EQ(ctr_memblock_create(0, CTR_PAGE, 3, 3, &next), CTR_OK);
    ctr_memblock *replacement = ctr_handle_kind(ctr_self(c), next, CTR_K_MEMBLOCK);
    CHECK_EQ(ctr_memblock_map(replacement, va, 3), CTR_OK);
    ctr_write32(va + 8, 0xdeadbeef);
    ctr_mic_tick(16384);
    CHECK_EQ(ctr_read32(va + 8), 0xdeadbeef);
    CHECK_EQ(ctr_memblock_unmap(replacement, va), CTR_OK);
    CHECK_EQ(ctr_memblock_map(block, va, 3), CTR_OK);
    CHECK_EQ(ctr_read32(va + 8), UINT32_MAX);
    CHECK_EQ(ctr_read32(va + CTR_PAGE - 4), 12);
    call(c, m, (uint32_t[]){0x20000});
    CHECK_EQ(ctr_memblock_unmap(block, va), CTR_OK);
    CHECK_EQ(ctr_handle_close(next), CTR_OK);
    CHECK_EQ(ctr_handle_close(h), CTR_OK);
    CHECK_EQ(ctr_handle_close(m), CTR_OK);
}

TEST(dsp_headphone_status_is_independent_of_component_occupancy)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    uint32_t h = service(c, "dsp::DSP"), out[16];
    CHECK(h);
    CHECK_EQ(request(c, h, (uint32_t[]){0x1f0000}, 1, out), RL_OK);
    CHECK_EQ(out[0], 0x1f0080);
    CHECK_EQ(out[1], CTR_OK);
    CHECK_EQ(out[2], 0);
    component();
    CHECK_EQ(call(c, h, (uint32_t[]){0x1100c2, 0x308, 255, 255, 0x308a, BUF}), 1);
    CHECK_EQ(call(c, h, (uint32_t[]){0x1f0000}), 0);
    call(c, h, (uint32_t[]){0x120000});
}

TEST(csnd_capture_units_are_exclusive_and_reusable)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    uint32_t h = service(c, "csnd:SND"), out[16];
    CHECK(h);
    call(c, h, (uint32_t[]){ 0x10140, 0x21D4, 0x2000, 0x2008, 0x2188, 0x2198 });
    uint32_t a = call(c, h, (uint32_t[]){ 0x70000 });
    uint32_t b = call(c, h, (uint32_t[]){ 0x70000 });
    CHECK(a < 2 && b < 2 && a != b);
    CHECK_EQ(request(c, h, (uint32_t[]){ 0x70000 }, 1, out), RL_OK);
    CHECK_EQ(out[1], CTR_LIMIT);
    call(c, h, (uint32_t[]){ 0x80040, a });
    CHECK_EQ(request(c, h, (uint32_t[]){ 0x80040, a }, 2, out), RL_OK);
    CHECK(out[1]);
    CHECK_EQ(call(c, h, (uint32_t[]){ 0x70000 }), a);
    call(c, h, (uint32_t[]){ 0x20000 });
}

TEST(dsp_reports_memory_and_mailbox_state)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    uint32_t h = service(c, "dsp::DSP");
    CHECK(h);
    CHECK_EQ(call(c, h, (uint32_t[]){ 0x210000 }), 0);
    uint32_t va;
    CHECK_EQ(ctr_control_memory(0x10003, 0, 0, 0x1000, 3, &va), CTR_OK);
    CHECK_EQ(call(c, h, (uint32_t[]){ 0x180040, va + 12 }), 0x2000000c);
    CHECK_EQ(call(c, h, (uint32_t[]){ 0x190040, 0x2000000c }), va + 12);
    for (unsigned i = 0; i < 3; i++) {
        CHECK_EQ(call(c, h, (uint32_t[]){ 0x40040, i }), 1);
        CHECK_EQ(call(c, h, (uint32_t[]){ 0x20040, i }), 0);
    }
    call(c, h, (uint32_t[]){ 0xA0040, 0x80 });
    CHECK_EQ(call(c, h, (uint32_t[]){ 0x80000 }), 0);
    CHECK_EQ(call(c, h, (uint32_t[]){ 0xB0000 }), 0);
    call(c, h, (uint32_t[]){ 0x90040, 0x80 });
    call(c, h, (uint32_t[]){ 0x120000 });
}

TEST(mic_ignores_a_display_tick_after_process_exit)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    uint32_t m = service(c, "mic:u"), handle;
    CHECK_EQ(ctr_memblock_create(0, CTR_PAGE, 3, 3, &handle), CTR_OK);
    ctr_memblock *block = ctr_handle_kind(ctr_self(c), handle, CTR_K_MEMBLOCK);
    CHECK(block && block->has_shm);
    uint8_t *data = block->shm.host;
    call(c, m, (uint32_t[]){0x10042, CTR_PAGE, 0, handle});
    call(c, m, (uint32_t[]){0x30140, 1, 0, 8, 16, 1});
    data[8] = 0x5a;
    ctr_lock();
    ctr_obj *session = ctr_handle_get(ctr_self(c), m);
    CHECK(session);
    ctr_obj_ref(session);
    ctr_obj_ref(&block->o);
    ctr_process_exit(0);
    CHECK(ctr_p.exited);
    CHECK_EQ(ctr_handle_close(handle), CTR_INVALID_HANDLE);
    CHECK_EQ(ctr_handle_close(m), CTR_INVALID_HANDLE);
    ctr_mic_tick(8192);
    CHECK_EQ(data[8], 0x5a);
    CHECK_EQ(data[CTR_PAGE - 4], 8);
    ctr_obj_unref(session);
    ctr_obj_unref(&block->o);
    ctr_unlock();
}

TEST(mic_skips_private_storage_released_at_exit)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    uint32_t m = service(c, "mic:u"), handle;
    CHECK_EQ(ctr_memblock_create(BUF, CTR_PAGE, 3, 3, &handle), CTR_OK);
    ctr_memblock *block = ctr_handle_kind(ctr_self(c), handle, CTR_K_MEMBLOCK);
    CHECK(block);
    if (!block->backing) {
        CHECK_EQ(ctr_handle_close(handle), CTR_OK);
        CHECK_EQ(ctr_handle_close(m), CTR_OK);
        return;
    }
    call(c, m, (uint32_t[]){0x10042, CTR_PAGE, 0, handle});
    call(c, m, (uint32_t[]){0x30140, 1, 0, 8, 16, 1});
    ctr_lock();
    ctr_obj *session = ctr_handle_get(ctr_self(c), m);
    CHECK(session);
    ctr_obj_ref(session);
    ctr_obj_ref(&block->o);
    ctr_process_exit(0);
    CHECK(ctr_p.exited);
    CHECK(!block->backing->has_shm);
    ctr_mic_tick(8192);
    CHECK_EQ(ctr_p.exit_code, 0);
    CHECK_EQ(ctr_handle_close(handle), CTR_INVALID_HANDLE);
    CHECK_EQ(ctr_handle_close(m), CTR_INVALID_HANDLE);
    ctr_obj_unref(session);
    ctr_obj_unref(&block->o);
    ctr_unlock();
}

TEST(mic_capture_stays_on_the_original_heap_pages)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    uint32_t m = service(c, "mic:u"), addr = CTR_HEAP_BASE, result, block;
    CHECK(m);
    CHECK_EQ(ctr_control_memory(3, addr, 0, 2 * CTR_PAGE, 3, &result), CTR_OK);
    uint32_t window = addr + CTR_PAGE;
    CHECK_EQ(ctr_memblock_create(window, CTR_PAGE, 3, 3, &block), CTR_OK);
    ctr_memblock *original = ctr_p.private_backings;
    if (!original || original->mapped != addr) {
        uint32_t out[16];
        CHECK_EQ(request(c, m, (uint32_t[]){0x10042, CTR_PAGE, 0, block}, 4, out), RL_OK);
        CHECK_EQ(out[1], CTR_INVALID_ADDRESS);
        return;
    }
    ctr_obj_ref(&original->o);
    uint8_t *old = (uint8_t *)original->shm.host + CTR_PAGE;
    call(c, m, (uint32_t[]){0x10042, CTR_PAGE, 0, block});
    CHECK_EQ(ctr_handle_close(block), CTR_OK);
    call(c, m, (uint32_t[]){0x30140, 1, 0, 8, 16, 1});
    CHECK_EQ(ctr_control_memory(1, addr, 0, 2 * CTR_PAGE, 0, &result), CTR_OK);
    CHECK_EQ(ctr_control_memory(3, addr, 0, 2 * CTR_PAGE, 3, &result), CTR_OK);
    ctr_write32(window + 8, 0x11223344);
    ctr_write32(window + CTR_PAGE - 4, 0x55667788);
    ctr_mic_tick(16384);
    CHECK_EQ(ctr_read32(window + 8), 0x11223344);
    CHECK_EQ(ctr_read32(window + CTR_PAGE - 4), 0x55667788);
    CHECK_EQ(original->o.refs, 2);
    CHECK_EQ(old[8], 255);
    CHECK_EQ(old[11], 255);
    CHECK_EQ(old[CTR_PAGE - 4], 12);
    call(c, m, (uint32_t[]){0x50000});
    ctr_mic_tick(16384);
    CHECK_EQ(old[12], 0);
    call(c, m, (uint32_t[]){0x30140, 1, 0, 12, 16, 1});
    CHECK_EQ(ctr_handle_close(m), CTR_OK);
    CHECK_EQ(original->o.refs, 1);
    ctr_mic_tick(16384);
    CHECK_EQ(old[12], 0);
    CHECK_EQ(ctr_read32(window + 12), 0);
    ctr_obj_unref(&original->o);
}

TEST(mic_does_not_retarget_a_block_before_map)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    uint32_t m = service(c, "mic:u"), addr = CTR_HEAP_BASE, result, block, out[16];
    CHECK_EQ(ctr_control_memory(3, addr, 0, CTR_PAGE, 3, &result), CTR_OK);
    CHECK_EQ(ctr_memblock_create(addr, CTR_PAGE, 3, 3, &block), CTR_OK);
    CHECK_EQ(ctr_control_memory(1, addr, 0, CTR_PAGE, 0, &result), CTR_OK);
    CHECK_EQ(ctr_control_memory(3, addr, 0, CTR_PAGE, 3, &result), CTR_OK);
    ctr_write32(addr + CTR_PAGE - 4, 0xaabbccdd);
    CHECK_EQ(request(c, m, (uint32_t[]){0x10042, CTR_PAGE, 0, block}, 4, out), RL_OK);
    CHECK(out[1] == CTR_OK || out[1] == CTR_INVALID_ADDRESS);
    CHECK_EQ(ctr_read32(addr + CTR_PAGE - 4), 0xaabbccdd);
    CHECK_EQ(ctr_handle_close(m), CTR_OK);
    CHECK_EQ(ctr_handle_close(block), CTR_OK);
}

TEST(mic_records_into_a_bounded_guest_window)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    CHECK(c);
    uint32_t m = service(c, "mic:u");
    CHECK(m);
    if (!m)
        return;
    CHECK_EQ(service(c, "mic:u"), 0);
    c->r[0] = c->r[3] = 3;
    c->r[1] = BUF;
    c->r[2] = CTR_PAGE;
    CHECK_EQ(svc(c, 0x1e), RL_OK);
    CHECK_EQ(c->r[0], CTR_OK);
    uint32_t block = c->r[1], out[16];
    if (ctr_p.vm.host_page != CTR_PAGE) {
        CHECK_EQ(request(c, m, (uint32_t[]){0x10042, CTR_PAGE, 0, block}, 4, out), RL_OK);
        CHECK_EQ(out[1], CTR_INVALID_ADDRESS);
        CHECK_EQ(ctr_handle_close(block), CTR_OK);
        CHECK_EQ(ctr_handle_close(m), CTR_OK);
        return;
    }
    call(c, m, (uint32_t[]){0x10042, CTR_PAGE, 0, block});
    CHECK_EQ(ctr_handle_close(block), CTR_OK);
    call(c, m, (uint32_t[]){0x80040, 27});
    CHECK_EQ(call(c, m, (uint32_t[]){0x90000}), 27);
    call(c, m, (uint32_t[]){0xD0040, 2});
    CHECK(call(c, m, (uint32_t[]){0xE0000}));
    call(c, m, (uint32_t[]){0xA0040, 0});
    CHECK_EQ(call(c, m, (uint32_t[]){0xB0000}), 0);
    CHECK_EQ(request(c, m, (uint32_t[]){0x30140, 1, 0, 4, CTR_PAGE - 4, 0}, 6, out), RL_OK);
    CHECK_EQ(out[1], CTR_INVALID_SIZE);
    CHECK_EQ(call(c, m, (uint32_t[]){0x60000}), 0);
    uint32_t event = call(c, m, (uint32_t[]){0x70000});
    CHECK(event);
    call(c, m, (uint32_t[]){0x30140, 0xff000001, 0x12340000, 4, 8, 0x100});
    CHECK_EQ(call(c, m, (uint32_t[]){0x60000}), 1);
    call(c, m, (uint32_t[]){0x40040, 1});
    ctr_mic_tick(32768);
    CHECK_EQ(ctr_read32(BUF + CTR_PAGE - 4), 8);
    CHECK_EQ(ctr_read32(BUF + 4), UINT32_MAX);
    CHECK_EQ(ctr_read32(BUF + 8), 0);
    ctr_event *e = ctr_handle_kind(ctr_self(c), event, CTR_K_EVENT);
    CHECK(e && e->signaled);
    ctr_mic_tick(32768);
    CHECK_EQ(ctr_read32(BUF + CTR_PAGE - 4), 12);
    CHECK_EQ(ctr_read32(BUF + 8), UINT32_MAX);
    CHECK_EQ(ctr_read32(BUF + 12), 0);
    CHECK_EQ(call(c, m, (uint32_t[]){0x60000}), 0);
    call(c, m, (uint32_t[]){0x30140, 0x100, 0xff00, 16, 3, 0x101});
    ctr_mic_tick(32768);
    CHECK_EQ(ctr_read32(BUF + 16), 0xffffff);
    CHECK_EQ(ctr_read32(BUF + CTR_PAGE - 4), 17);
    call(c, m, (uint32_t[]){0x50000});
    ctr_mic_tick(8192);
    CHECK_EQ(ctr_read32(BUF + CTR_PAGE - 4), 17);
    const char *opt = getenv("RELIFT_3DS_MIC");
    bool capture = opt && !strcmp(opt, "true");
    opens = closes = 0;
    rl_audio_set_backend(&mic_backend);
    call(c, m, (uint32_t[]){0xA0040, 1});
    CHECK_EQ(call(c, m, (uint32_t[]){0xB0000}), 1);
    const uint32_t samples[] = {0x927f, 0x92347f00, 0x12ff, 0x1234ff00};
    const uint32_t silent[] = {0x8080, 0x80008000, 0, 0};
    for (unsigned format = 0; format < 4; format++) {
        ctr_write32(BUF + 32, 0);
        call(c, m, (uint32_t[]){0x30140, format, 0, 32, 2 + (format & 1) * 2, 0});
        ctr_mic_tick(16384);
        CHECK_EQ(ctr_read32(BUF + 32), capture ? samples[format] : silent[format]);
    }
    CHECK_EQ(opens, capture ? 4 : 0);
    CHECK_EQ(closes, opens);
    rl_audio_set_backend(NULL);
    call(c, m, (uint32_t[]){0x20000});
    CHECK_EQ(ctr_handle_close(m), CTR_OK);
    m = service(c, "mic:u");
    CHECK(m);
    CHECK_EQ(ctr_handle_close(m), CTR_OK);
}

static void irq_wait(rl_ctx *c, uint32_t irq)
{
    c->r[0] = irq;
    c->r[2] = 1000000000;
    c->r[3] = 0;
    CHECK_EQ(svc(c, 0x24), RL_OK);
    CHECK_EQ(c->r[0], CTR_OK);
    c->r[0] = irq;
    CHECK_EQ(svc(c, 0x19), RL_OK);
}

typedef struct audio_client {
    bool ready;
    uint32_t dsp, irq, sem, vars[15];
} audio_client;

static void table_start(rl_ctx *c, audio_client *a)
{
    uint32_t h = a->dsp = service(c, "dsp::DSP");
    if (!h || !ctr_service_find("dsp::DSP")->command_name(0x11))
        return;
    component();
    call(c, h, (uint32_t[]){ 0x120000 });
    CHECK_EQ(call(c, h, (uint32_t[]){ 0x1100C2, 0x308, 255, 255, 0x308A, BUF }), 1u);
    c->r[1] = CTR_RESET_STICKY;
    CHECK_EQ(svc(c, 0x17), RL_OK);
    a->irq = c->r[1];
    call(c, h, (uint32_t[]){ 0x150082, 2, 2, 0, a->irq });
    a->sem = call(c, h, (uint32_t[]){ 0x160000 });
    call(c, h, (uint32_t[]){ 0x170040, 0x2000 });
    call(c, h, (uint32_t[]){ 0xD0082, 2, 4, 0x10402, BUF + 0x400 });
    call(c, h, (uint32_t[]){ 0x70040, 0x4000 });
    irq_wait(c, a->irq);
    ctr_write32(ctr_self(c)->tls + 0x180, (32u << 14) | 2);
    ctr_write32(ctr_self(c)->tls + 0x184, BUF + 0x500);
    a->ready = true;
}

TEST(dsp_table_reads_follow_byte_cursor_and_preserve_short_requests)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    audio_client a = {0};
    table_start(c, &a);
    CHECK(a.ready);
    uint32_t h = a.dsp, out[16];
    uint32_t size[] = {0xf0080, 2, 0};
    CHECK_EQ(call(c, h, size), 32);
    ctr_write32(BUF + 0x500, 0xfeedface);
    CHECK_EQ(request(c, h, (uint32_t[]){0x1000c0, 2, 0, 3}, 4, out), RL_OK);
    CHECK_EQ(out[2], 3);
    CHECK_EQ(ctr_read32(BUF + 0x500), 0xfe00000f);
    CHECK_EQ(call(c, h, size), 29);
    CHECK_EQ(call(c, h, (uint32_t[]){0x1000c0, 2, 0, 30}), 0);
    CHECK_EQ(call(c, h, size), 29);
    CHECK_EQ(ctr_read32(BUF + 0x500), 0xfe00000f);
    CHECK_EQ(request(c, h, (uint32_t[]){0xe00c0, 2, 0, 3}, 4, out), RL_OK);
    CHECK_EQ(out[0], 0xe0042);
    CHECK_EQ(ctr_read32(BUF + 0x500), 0xfe802080);
    CHECK_EQ(call(c, h, size), 26);
    CHECK_EQ(call(c, h, (uint32_t[]){0x1000c0, 2, 0, 26}), 26);
    CHECK_EQ(call(c, h, size), 0);
    call(c, h, (uint32_t[]){0x70040, 0x4000});
    CHECK_EQ(call(c, h, size), 0);
    CHECK_EQ(call(c, h, (uint32_t[]){0x1000c0, 2, 0, 2}), 0);
    call(c, h, (uint32_t[]){0x120000});
}

static void start(rl_ctx *c, audio_client *a)
{
    table_start(c, a);
    if (!a->ready)
        return;
    uint32_t h = a->dsp;
    CHECK_EQ(call(c, h, (uint32_t[]){ 0x1000C0, 2, 0, 2 }), 2u);
    CHECK_EQ(ctr_read32(BUF + 0x500), 15u);
    CHECK_EQ(call(c, h, (uint32_t[]){ 0x1000C0, 2, 0, 30 }), 30u);
    for (unsigned i = 0; i < 15; i++) {
        uint32_t word = ctr_read32(BUF + 0x500 + 2*i) & 65535;
        a->vars[i] = call(c, h, (uint32_t[]){ 0xC0040, word });
        CHECK_EQ(call(c, h, (uint32_t[]){ 0xC0040, word | 65536 }), a->vars[i] + 0x20000);
    }
    call(c, h, (uint32_t[]){ 0x70040, 0x4000 });
    a->ready = true;
}

static void frame(rl_ctx *c, audio_client *a, uint16_t n)
{
    ctr_write32(a->vars[0] + (n & 1) * 0x20000, n);
    c->r[0] = a->sem;
    CHECK_EQ(svc(c, 0x18), RL_OK);
    irq_wait(c, a->irq);
}

TEST(dsp_pipe_negotiates_two_banks_and_frame_interrupts)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    audio_client a = { 0 };
    start(c, &a);
    CHECK(a.ready);
    CHECK_EQ(call(c, a.dsp, (uint32_t[]){ 0x210000 }), 1);
    CHECK_EQ(call(c, a.dsp, (uint32_t[]){ 0xC0040, 0x1ffff }), 0x1ff7fffe);
    frame(c, &a, 4);
    frame(c, &a, 5);
    ctr_write32(BUF + 0x400, 1);
    call(c, a.dsp, (uint32_t[]){ 0xD0082, 2, 4, 0x10402, BUF + 0x400 });
    CHECK_EQ(call(c, a.dsp, (uint32_t[]){ 0x20040, 0 }), 1u);
    CHECK_EQ(call(c, a.dsp, (uint32_t[]){ 0x10040, 0 }), 1u);
    CHECK_EQ(call(c, a.dsp, (uint32_t[]){ 0x20040, 0 }), 0u);
    call(c, a.dsp, (uint32_t[]){ 0x150082, 2, 2, 0, 0 });
    call(c, a.dsp, (uint32_t[]){ 0x120000 });
}
static int16_t captured[320];
static unsigned writes, sink_opens;
static rl_audio_out sink, concurrent;
static unsigned primary_frames, secondary_frames;

static rl_audio_out *capture_open(uint32_t rate, uint32_t channels)
{
    sink_opens++;
    if (rate != 32728 || channels != 2)
        return NULL;
    return sink_opens == 1 ? &sink : &concurrent;
}

static void capture_write(rl_audio_out *o, const int16_t *pcm, uint32_t frames)
{
    CHECK(o == &sink || o == &concurrent);
    if (o == &sink)
        primary_frames += frames;
    else
        secondary_frames += frames;
    CHECK(frames == 160 || frames == 1);
    if (frames == 160 || frames == 1)
        memcpy(captured, pcm, frames * 2 * sizeof *pcm);
    writes++;
}

static uint32_t capture_queued(rl_audio_out *o) { (void)o; return 0; }
static void capture_close(rl_audio_out *o) { (void)o; }
static void capture_pause(rl_audio_out *o, bool paused) { (void)o; (void)paused; }
static const rl_audio_backend backend = {
    .name = "3ds-test", .open = capture_open, .write = capture_write, .queued = capture_queued,
    .close = capture_close, .pause = capture_pause
};

static uint32_t swap_words(uint32_t x) { return (x << 16) | (x >> 16); }

static void voice(uint32_t at, uint32_t pa, uint32_t count, uint32_t format, uint32_t rate)
{
    ctr_write32(at, 0x5E270010);
    ctr_write32(at + 4, 0x3F800000);
    ctr_write32(at + 8, 0x3F000000);
    ctr_write32(at + 52, rate);
    ctr_write32(at + 56, 2);
    ctr_write32(at + 160, 0x70001);
    ctr_write32(at + 172, swap_words(pa));
    ctr_write32(at + 176, swap_words(count));
    ctr_write32(at + 180, format);
    ctr_write32(at + 188, 0x10000);
}

TEST(dsp_mixes_signed_pcm_loop_queue_and_predictor_into_host_audio)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_audio_set_backend(&backend);
    rl_ctx *c = caller();
    audio_client a = { 0 };
    start(c, &a);
    CHECK(a.ready);
    uint32_t va;
    CHECK_EQ(ctr_control_memory(0x10003, 0, 0, 0x1000, 3, &va), CTR_OK);
    CHECK_EQ(va, CTR_LINEAR_BASE);
    ctr_write32(va, 0xFFF00020);
    ctr_write32(va + 4, 0x00400080);
    ctr_write32(va + 8, 0x0000FF01);
    ctr_write32(va + 12, 0x00002100);
    uint32_t v = a.vars[1];
    voice(v, 0x20000000, 2, 5, 0x3F800000);
    ctr_write32(v, 0x5E2F0010);
    ctr_write32(v + 74, 1);
    ctr_write32(v + 76, swap_words(0x20000004));
    ctr_write32(v + 80, swap_words(1));
    ctr_write32(v + 92, 2);
    voice(v + 192, 0x20000008, 2, 1, 0x3F800000);
    ctr_write32(v + 192 + 188, 0x10002);
    voice(v + 384, 0x2000000C, 2, 9, 0x3F800000);
    ctr_write32(v + 384, 0x5E270014);
    ctr_write32(a.vars[3] + 64, 2048);
    ctr_write32(a.vars[0], 4);
    ctr_lock();
    const char *error = ctr_dsp_signal();
    ctr_unlock();
    CHECK(!error);
    irq_wait(c, a.irq);
    CHECK_EQ(writes, 1u);
    /** @brief Two samples of delay; then 32+256+2, -16-256+3, 128+256 and -256. */
    static const int16_t expected[] = { 0, 0, 0, 0, 290, 145, -269, -134, 384, 192, -256, -128 };
    CHECK(!memcmp(captured, expected, sizeof expected));
    uint32_t out = a.vars[6] + 0x20000;
    CHECK_EQ(ctr_read32(out + 4) & 65535, 290u);
    CHECK_EQ(ctr_read32(out + 324) & 65535, 145u);
    CHECK_EQ(ctr_read32(a.vars[2] + 0x20000), 0x70100u);
    CHECK_EQ(ctr_read32(a.vars[2] + 0x20008), 0x20000u);
    CHECK_EQ(ctr_read32(v), 0u);
    frame(c, &a, 5);
    CHECK_EQ(captured[0], 256);
    CHECK_EQ(captured[2], -256);
    call(c, a.dsp, (uint32_t[]){ 0x120000 });
    rl_audio_set_backend(NULL);
}
TEST(dsp_linear_rate_and_master_gain_apply_before_stereo_output)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_audio_set_backend(&backend);
    rl_ctx *c = caller();
    audio_client a = { 0 };
    start(c, &a);
    CHECK(a.ready);
    uint32_t va;
    CHECK_EQ(ctr_control_memory(0x10003, 0, 0, 0x1000, 3, &va), CTR_OK);
    ctr_write32(va, 0xFFF00008);
    ctr_write32(va + 4, 0x00200018);
    voice(a.vars[1], 0x20000000, 2, 6, 0x3F000000);
    ctr_write32(a.vars[1] + 56, 1);
    ctr_write32(a.vars[4], 0x10000);
    ctr_write32(a.vars[4] + 4, 0x3F000000);
    frame(c, &a, 4);
    static const int16_t expected[] = { 0, 0, 0, 0, 0, 0, 2, -2, 4, -4, 8, 2, 12, 8, 6, 4 };
    CHECK(!memcmp(captured, expected, sizeof expected));
    call(c, a.dsp, (uint32_t[]){ 0x120000 });
    rl_audio_set_backend(NULL);
}

static void sound_client(rl_ctx *c, uint32_t *handle)
{
    uint32_t h = service(c, "csnd:SND"), out[16];
    uint32_t init[] = {0x10140, 0x21d4, 0x2000, 0x2008, 0x2188, 0x2198};
    CHECK_EQ(request(c, h, init, 6, out), RL_OK);
    CHECK_EQ(out[1], CTR_OK);
    ctr_memblock *block = ctr_handle_kind(ctr_self(c), out[4], CTR_K_MEMBLOCK);
    CHECK(block);
    CHECK_EQ(ctr_memblock_map(block, CTR_SHARED_BASE, 3), CTR_OK);
    CHECK(call(c, h, (uint32_t[]){0x50000}) & (1 << 8));
    rl_audio_set_backend(&backend);
    *handle = h;
}

static void sound_list(rl_ctx *c, uint32_t h, const uint32_t list[][8], unsigned count)
{
    for (unsigned i = 0; i < count; i++) {
        uint32_t off = CTR_SHARED_BASE + i * 32;
        uint32_t link = i + 1 < count ? (i + 1) * 32 : 0xffff;
        ctr_write32(off, list[i][0] << 16 | link);
        for (unsigned j = 1; j < 8; j++)
            ctr_write32(off + j * 4, list[i][j]);
    }
    call(c, h, (uint32_t[]){0x30040, 0});
    CHECK_EQ(ctr_read32(CTR_SHARED_BASE + 4), 1);
}

static void pair_play(unsigned close_first, bool exit_process, bool reinitialize)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    uint32_t h[2], out[16], mem[2] = {CTR_SHARED_BASE, CTR_SHARED_BASE + CTR_PAGE};
    ctr_memblock *blocks[2];
    const uint32_t init[] = {0x10140, 0x1000, 0x100, 0x108, 0x288, 0x298};
    uint32_t va;
    CHECK_EQ(ctr_control_memory(0x10003, 0, 0, 0x1000, 3, &va), CTR_OK);
    ctr_write32(va, 0x0201);
    rl_audio_set_backend(&backend);
    for (unsigned i = 0; i < 2; ++i) {
        h[i] = service(c, "csnd:SND");
        CHECK_EQ(request(c, h[i], init, 6, out), RL_OK);
        CHECK_EQ(out[1], CTR_OK);
        blocks[i] = ctr_handle_kind(ctr_self(c), out[4], CTR_K_MEMBLOCK);
        CHECK(blocks[i]);
        CHECK_EQ(ctr_memblock_map(blocks[i], mem[i], 3), CTR_OK);
        CHECK_EQ(call(c, h[i], (uint32_t[]){0x50000}), 0xffffff00);
        CHECK_EQ(call(c, h[i], (uint32_t[]){0x70000}), i);
        ctr_write32(mem[i], 0xeffff);
        ctr_write32(mem[i] + 8, 0x08004408 + i);
        ctr_write32(mem[i] + 12, 0x8000u << (16 * i));
        ctr_write32(mem[i] + 20, 0x20000000 + i);
        ctr_write32(mem[i] + 24, 0x20000000 + i);
        ctr_write32(mem[i] + 28, 1);
        call(c, h[i], (uint32_t[]){0x30040, 0});
    }
    CHECK_EQ(request(c, h[0], (uint32_t[]){0x80040, 1}, 2, out), RL_OK);
    CHECK(out[1]);
    uint64_t ticks = CTR_TICK_HZ * 160 / 32728 + 1;
    ctr_csnd_tick(ticks);
    CHECK_EQ(captured[0], 256);
    CHECK_EQ(captured[1], 512);
    if (reinitialize) {
        call(c, h[0], (uint32_t[]){0x20000});
        ctr_csnd_tick(ticks);
        CHECK_EQ(captured[0], 256);
        CHECK_EQ(captured[1], 512);
        CHECK_EQ(request(c, h[0], init, 6, out), RL_OK);
        CHECK_EQ(out[1], CTR_OK);
        ctr_memblock *replacement = ctr_handle_kind(ctr_self(c), out[4], CTR_K_MEMBLOCK);
        CHECK(replacement && replacement != blocks[0]);
        ctr_write32(mem[0] + 0x108, 0x11223344);
        mem[0] += 2 * CTR_PAGE;
        CHECK_EQ(ctr_memblock_map(replacement, mem[0], 3), CTR_OK);
        ctr_write32(mem[0], 0x300ffff);
        call(c, h[0], (uint32_t[]){0x30040, 0});
        CHECK_EQ(ctr_read32(mem[0] + 0x108), 1);
        CHECK_EQ(ctr_read32(CTR_SHARED_BASE + 0x108), 0x11223344);
        CHECK_EQ(request(c, h[0], (uint32_t[]){0x70000}, 1, out), RL_OK);
        CHECK_EQ(out[1], CTR_LIMIT);
        ctr_csnd_tick(ticks);
        CHECK_EQ(captured[0], 256);
        CHECK_EQ(captured[1], 512);
    }
    if (exit_process) {
        ctr_lock();
        ctr_obj_ref(&blocks[0]->o);
        ctr_obj_ref(&blocks[1]->o);
        ctr_process_exit(0);
        CHECK(ctr_p.exited);
        ctr_csnd_tick(ticks);
        CHECK_EQ(writes, 2);
        for (unsigned i = 0; i < 2; ++i) {
            CHECK_EQ(blocks[i]->o.refs, 1);
            ctr_obj_unref(&blocks[i]->o);
        }
        ctr_unlock();
    } else {
        unsigned survivor = 1 - close_first;
        CHECK_EQ(ctr_handle_close(h[close_first]), CTR_OK);
        ctr_csnd_tick(ticks);
        CHECK_EQ(writes, reinitialize ? 5u : 3u);
        CHECK_EQ(captured[close_first], 0);
        CHECK_EQ(captured[survivor], 256 << survivor);
        CHECK_EQ(call(c, h[survivor], (uint32_t[]){0x70000}), close_first);
        ctr_write32(mem[survivor], 0x300ffff);
        call(c, h[survivor], (uint32_t[]){0x30040, 0});
        CHECK_EQ(ctr_read32(mem[survivor] + 0x108 + 12 * survivor), 1);
        CHECK_EQ(ctr_handle_close(h[survivor]), CTR_OK);
        ctr_csnd_tick(ticks);
        CHECK_EQ(writes, reinitialize ? 5u : 3u);
    }
    rl_audio_set_backend(NULL);
}

TEST(csnd_first_session_closes_while_second_plays) { pair_play(0, false, false); }
TEST(csnd_second_session_closes_while_first_plays) { pair_play(1, false, false); }
TEST(csnd_process_exit_releases_both_sessions) { pair_play(0, true, false); }

TEST(csnd_shutdown_preserves_playback_until_disconnect) { pair_play(0, false, true); }

TEST(csnd_shutdown_without_a_block_is_idempotent)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    uint32_t h = service(c, "csnd:SND");
    call(c, h, (uint32_t[]){0x20000});
    call(c, h, (uint32_t[]){0x10140, 0x21d4, 0x2000, 0x2008, 0x2188, 0x2198});
    call(c, h, (uint32_t[]){0x20000});
    call(c, h, (uint32_t[]){0x20000});
}

TEST(csnd_ima_first_block_and_loop_use_distinct_states_at_half_rate)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    uint32_t h = 0, va;
    sound_client(c, &h);
    CHECK(h);
    CHECK_EQ(ctr_control_memory(0x10003, 0, 0, 0x1000, 3, &va), CTR_OK);
    ctr_write32(va, 0x1911);
    const uint32_t start[][8] = {
        {11, 0, 8, 100, 0},
        {12, 0, 8, 200, 1},
        {14, 0, 0x10006408, 0x8000, 0, 0x20000000, 0x20000001, 1},
    };
    sound_list(c, h, start, 3);
    CHECK_EQ(writes, 1);
    for (unsigned i = 0; i < 160; ++i) {
        int expected = i < 4 ? 101 + (int)(i / 2) : (i & 2) ? 198 : 197;
        CHECK_EQ(captured[2 * i], expected);
        CHECK_EQ(captured[2 * i + 1], 0);
    }
    const uint32_t pause[][8] = {{1, 0, 8, 0}};
    sound_list(c, h, pause, 1);
    const uint32_t resume[][8] = {{8, 0, 8, 0x800}, {9, 0, 8, 0x40000000}, {1, 0, 8, 1}};
    sound_list(c, h, resume, 3);
    CHECK_EQ(writes, 2);
    CHECK_EQ(captured[0], 0);
    CHECK_EQ(captured[1], 98);
    CHECK_EQ(captured[3], 99);
    const uint32_t stop[][8] = {{0, 0, 8, 0}, {0x300}};
    sound_list(c, h, stop, 2);
    CHECK_EQ(ctr_read32(CTR_SHARED_BASE + 0x2008), 0);
    CHECK_EQ(ctr_read32(CTR_SHARED_BASE + 0x200c), 0);
    call(c, h, (uint32_t[]){0x20000});
    rl_audio_set_backend(NULL);
}

TEST(csnd_psg_duty_with_pcm_while_dsp_plays)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    uint32_t h = 0, va;
    sound_client(c, &h);
    CHECK(h);
    CHECK_EQ(ctr_control_memory(0x10003, 0, 0, 0x1000, 3, &va), CTR_OK);
    ctr_write32(va, 0xff000201);
    const uint32_t start[][8] = {
        {15, 0, 0x08004008, 0x4000, 0, 3},
        {14, 0, 0x08004409, 0x80000000, 0, 0x20000000, 0x20000001, 1},
        {14, 0, 0x0800180a, 0x80000000, 0, 0x20000002, 0, 2},
        {0, 0, 10, 1},
    };
    sound_list(c, h, start, 4);
    CHECK_EQ(writes, 1);
    for (unsigned i = 0; i < 160; ++i) {
        CHECK_EQ(captured[2 * i], (i & 16) ? 16383 : -16383);
        CHECK_EQ(captured[2 * i + 1], i ? 512 : 0);
    }
    int16_t pair[] = {32, 64};
    CHECK(!ctr_dsp_output(pair, 1));
    CHECK_EQ(sink_opens, 2);
    CHECK_EQ(primary_frames, 160);
    CHECK_EQ(secondary_frames, 1);
    CHECK_EQ(captured[0], 32);
    CHECK_EQ(captured[1], 64);
    const uint32_t change[][8] = {{7, 0, 8, 0}, {0, 0, 9, 0}};
    sound_list(c, h, change, 2);
    ctr_csnd_tick(CTR_TICK_HZ * 160 / 32728 + 1);
    CHECK_EQ(writes, 3);
    CHECK_EQ(primary_frames, 320);
    CHECK_EQ(secondary_frames, 1);
    for (unsigned i = 0; i < 160; ++i) {
        CHECK_EQ(captured[2 * i], (i % 32 >= 28) ? 16383 : -16383);
        CHECK_EQ(captured[2 * i + 1], 0);
    }
    const uint32_t stop[][8] = {{0, 0, 8, 0}};
    sound_list(c, h, stop, 1);
    CHECK(!ctr_dsp_output(pair, 1));
    CHECK_EQ(secondary_frames, 2);
    call(c, h, (uint32_t[]){0x20000});
    ctr_dsp_close();
    rl_audio_set_backend(NULL);
}

TEST(csnd_plays_a_linked_channel_list_and_only_acknowledges_its_head)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    uint32_t h = service(c, "csnd:SND");
    CHECK(h);
    rl_audio_set_backend(&backend);
    uint32_t init[] = { 0x10140, 0x21D4, 0x2000, 0x2008, 0x2188, 0x2198 };
    uint32_t out[16];
    CHECK_EQ(request(c, h, init, 6, out), RL_OK);
    CHECK_EQ(out[1], CTR_OK);
    CHECK(ctr_handle_kind(ctr_self(c), out[3], CTR_K_MUTEX));
    ctr_memblock *block = ctr_handle_kind(ctr_self(c), out[4], CTR_K_MEMBLOCK);
    CHECK(block);
    uint32_t mem = CTR_SHARED_BASE;
    CHECK_EQ(ctr_memblock_map(block, mem, 3), CTR_OK);
    CHECK(call(c, h, (uint32_t[]){ 0x50000 }) & (1 << 8));
    uint32_t va;
    CHECK_EQ(ctr_control_memory(0x10003, 0, 0, 0x1000, 3, &va), CTR_OK);
    ctr_write32(va, 0xFF000200);
    ctr_write32(mem, 0xE0020);
    ctr_write32(mem + 8, 0x07FF5808);
    ctr_write32(mem + 12, 0x40008000);
    ctr_write32(mem + 20, 0x20000000);
    ctr_write32(mem + 28, 4);
    ctr_write32(mem + 32, 0x300FFFF);
    call(c, h, (uint32_t[]){ 0x30040, 0 });
    CHECK_EQ(ctr_read32(mem + 4), 1u);
    CHECK_EQ(ctr_read32(mem + 36), 0u);
    CHECK_EQ(writes, 1u);
    CHECK_EQ(captured[0], 512);
    CHECK_EQ(captured[1], 256);
    CHECK_EQ(captured[2], -256);
    CHECK_EQ(captured[3], -128);
    CHECK_EQ(captured[4], 0);
    call(c, h, (uint32_t[]){ 0x60000 });
    CHECK_EQ(ctr_memblock_unmap(block, mem), CTR_OK);
    call(c, h, (uint32_t[]){ 0x20000 });
    rl_audio_set_backend(NULL);
}
#ifdef CTR_DSP_PROBE
static uint32_t load_probe(rl_ctx *c, const uint8_t *bytes, uint32_t n)
{
    uint32_t h = service(c, "dsp::DSP");
    ctr_p.uploads = rl_3ds_uploads;
    if (!ctr_write(BUF, bytes, n) || call(c, h, (uint32_t[]){ 0x1100C2, n, 255, 255, (n << 4) | 10, BUF }) != 1)
        return 0;
    return h;
}

TEST(dsp_event_delivers_mask_after_direct_semaphore_clear)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_audio_set_backend(&backend);
    rl_ctx *c = caller();
    uint32_t h = load_probe(c, upload_8, sizeof upload_8);
    CHECK(h);
    uint32_t event = call(c, h, (uint32_t[]){ 0x160000 });
    call(c, h, (uint32_t[]){ 0x170040, 0x1000 });
    call(c, h, (uint32_t[]){ 0x70040, 0x4000 });
    CHECK_EQ(writes, 1u);
    CHECK_EQ(captured[0], 0x4000);
    CHECK_EQ(captured[1], 0);
    c->r[0] = event;
    CHECK_EQ(svc(c, 0x18), RL_OK);
    CHECK_EQ(writes, 2u);
    CHECK_EQ(captured[0], 0x1000);
    CHECK_EQ(captured[1], 0);
    call(c, h, (uint32_t[]){ 0x120000 });
    rl_audio_set_backend(NULL);
}

TEST(dsp_pipe_interrupt_accepts_both_notification_orders)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    uint32_t h = load_probe(c, upload_9, sizeof upload_9);
    CHECK(h);
    uint32_t events[6];
    for (unsigned i = 0; i < 6; ++i) {
        c->r[1] = CTR_RESET_STICKY;
        CHECK_EQ(svc(c, 0x17), RL_OK);
        events[i] = c->r[1];
        call(c, h, (uint32_t[]){ 0x150082, 2, i, 0, events[i] });
    }
    uint32_t out[16];
    CHECK_EQ(request(c, h, (uint32_t[]){ 0x150082, 2, 6, 0, events[0] }, 5, out), RL_OK);
    CHECK_EQ(out[1], 0xc860a7ff);
    for (unsigned i = 0; i < 2; ++i) {
        call(c, h, (uint32_t[]){ 0x70040, 0x4000 });
        irq_wait(c, events[2]);
    }
    CHECK_EQ(writes, 0u);
    call(c, h, (uint32_t[]){ 0x150082, 2, 2, 0, 0 });
    call(c, h, (uint32_t[]){ 0x150082, 2, 6, 0, events[2] });
    call(c, h, (uint32_t[]){ 0x120000 });
}

TEST(dsp_event_counters_use_only_programmed_pulses)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_audio_set_backend(&backend);
    rl_ctx *c = caller();
    uint32_t h = load_probe(c, upload_10, sizeof upload_10);
    CHECK(h);
    call(c, h, (uint32_t[]){ 0x70040, 0x4000 });
    CHECK_EQ(writes, 1u);
    CHECK_EQ(captured[0], 3);
    CHECK_EQ(captured[1], 30);
    call(c, h, (uint32_t[]){ 0x120000 });
    rl_audio_set_backend(NULL);
}

static void compare_frame(rl_ctx *c, const audio_client *client, const uint8_t *upload, uint32_t size)
{
    int16_t reference[320];
    memcpy(reference, captured, sizeof reference);
    memset(captured, 0, sizeof captured);
    call(c, client->dsp, (uint32_t[]){ 0x120000 });
    uint32_t h = load_probe(c, upload, size);
    CHECK(h);
    call(c, h, (uint32_t[]){ 0x150082, 2, 2, 0, client->irq });
    uint32_t event = call(c, h, (uint32_t[]){ 0x160000 });
    call(c, h, (uint32_t[]){ 0x170040, 0x2000 });
    c->r[0] = event;
    CHECK_EQ(svc(c, 0x18), RL_OK);
    CHECK_EQ(writes, 2u);
    CHECK(!memcmp(captured, reference, sizeof reference));
    irq_wait(c, client->irq);
    call(c, h, (uint32_t[]){ 0x120000 });
    rl_audio_set_backend(NULL);
}
TEST(dsp_lifted_frame_matches_mixer_for_signed_mono_at_unity_gain)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_audio_set_backend(&backend);
    rl_ctx *c = caller();
    audio_client client = { 0 };
    start(c, &client);
    CHECK(client.ready);
    uint32_t va;
    CHECK_EQ(ctr_control_memory(0x10003, 0, 0, 0x1000, 3, &va), CTR_OK);
    CHECK_EQ(va, CTR_LINEAR_BASE);
    for (unsigned i = 0; i < 80; ++i)
        ctr_write32(va + 4*i, ((0xffffu - i) << 16) | (i + 1));
    voice(client.vars[1], 0x20000000, 160, 5, 0x3f800000);
    ctr_write32(client.vars[1] + 8, 0x3f800000);
    frame(c, &client, 4);
    CHECK_EQ(writes, 1u);
    compare_frame(c, &client, upload_11, sizeof upload_11);
    for (int i = 2; i < 160; ++i) {
        int magnitude = i / 2;
        int expected = i & 1 ? -magnitude : magnitude;
        CHECK_EQ(captured[2*i], expected);
        CHECK_EQ(captured[2*i+1], expected);
    }
}

TEST(dsp_lifted_frame_matches_panned_pcm16_and_half_rate_pcm8_loops)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_audio_set_backend(&backend);
    rl_ctx *c = caller();
    audio_client client = { 0 };
    start(c, &client);
    CHECK(client.ready);
    uint32_t va;
    CHECK_EQ(ctr_control_memory(0x10003, 0, 0, 0x1000, 3, &va), CTR_OK);
    CHECK_EQ(va, CTR_LINEAR_BASE);
    ctr_write32(va, 0xfff00020);
    ctr_write32(va + 4, 0x80007fff);
    ctr_write32(va + 8, 0x81557fab);
    uint32_t v = client.vars[1];
    voice(v, 0x20000000, 4, 5, 0x3f800000);
    ctr_write32(v + 8, 0);
    ctr_write32(v + 188, 0x10002);
    voice(v + 192, 0x20000008, 2, 2, 0x3f000000);
    ctr_write32(v + 192 + 4, 0);
    ctr_write32(v + 192 + 8, 0x3f800000);
    ctr_write32(v + 192 + 188, 0x10002);
    frame(c, &client, 4);
    CHECK_EQ(writes, 1u);
    static const int16_t left[] = {32, -16, 32767, -32768};
    static const int16_t right[] = {32512, -32512};
    for (unsigned i = 0; i < 160; ++i) {
        CHECK_EQ(captured[2*i], i < 2 ? 0 : left[(i - 2) % 4]);
        CHECK_EQ(captured[2*i+1], i < 4 ? 0 : right[((i - 4) / 2) % 2]);
    }
    compare_frame(c, &client, upload_23, sizeof upload_23);
}


TEST(dsp_if_possible_requires_all_bytes_and_keeps_the_cursor)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    uint32_t h = load_probe(c, upload_6, sizeof upload_6), out[16];
    CHECK(h);
    ctr_write32(ctr_self(c)->tls + 0x180, (32u << 14) | 2);
    ctr_write32(ctr_self(c)->tls + 0x184, BUF + 0x800);
    ctr_write32(BUF + 0x800, 0xdeadbeef);
    CHECK_EQ(request(c, h, (uint32_t[]){ 0x1000c0, 2, 0, 6 }, 4, out), RL_OK);
    CHECK_EQ(out[0], 0x100082);
    CHECK_EQ(out[2], 0);
    CHECK_EQ(out[3], 2);
    CHECK_EQ(ctr_read32(BUF + 0x800), 0xdeadbeef);
    CHECK_EQ(call(c, h, (uint32_t[]){ 0xf0080, 2, 0 }), 4u);
    CHECK_EQ(request(c, h, (uint32_t[]){ 0xe00c0, 2, 0, 4 }, 4, out), RL_OK);
    CHECK_EQ(out[0], 0xe0042);
    CHECK_EQ(out[2], 0x10002);
    CHECK_EQ(ctr_read32(BUF + 0x800), 0xfedc0123);
    call(c, h, (uint32_t[]){ 0x120000 });
}

TEST(dsp_rejects_unexpected_descriptors_before_delivery)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    uint32_t h = load_probe(c, upload_6, sizeof upload_6), out[16];
    CHECK(h);
    CHECK_EQ(request(c, h, (uint32_t[]){ 0xf0082, 2, 0, 0x10002, BUF }, 5, out), RL_OK);
    CHECK_EQ(out[1], CTR_WRONG_ARG);
    CHECK_EQ(request(c, h, (uint32_t[]){ 0xd0082, 2, 4, 0x10002, BUF }, 5, out), RL_OK);
    CHECK_EQ(out[1], CTR_WRONG_ARG);
    CHECK_EQ(request(c, h, (uint32_t[]){ 0xd0082, 2, 4, 0x10402, 0 }, 5, out), RL_OK);
    CHECK_EQ(out[1], CTR_INVALID_ADDRESS);
    CHECK_EQ(request(c, h, (uint32_t[]){ 0x170042, 0x1000, 0x10002, BUF }, 4, out), RL_OK);
    CHECK_EQ(out[1], CTR_WRONG_ARG);
    CHECK_EQ(request(c, h, (uint32_t[]){ 0x70042, 0x1000, 0x10002, BUF }, 4, out), RL_OK);
    CHECK_EQ(out[1], CTR_WRONG_ARG);
    call(c, h, (uint32_t[]){ 0x120000 });
}

TEST(dsp_registration_before_load_remains_live)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    uint32_t h = service(c, "dsp::DSP"), out[16];
    c->r[1] = CTR_RESET_STICKY;
    CHECK_EQ(svc(c, 0x17), RL_OK);
    uint32_t event = c->r[1];
    CHECK_EQ(request(c, h, (uint32_t[]){ 0x150082, 2, 2, 0, event }, 5, out), RL_OK);
    CHECK_EQ(out[0], 0x150040);
    CHECK_EQ(out[1], CTR_OK);
    CHECK(load_probe(c, upload_9, sizeof upload_9));
    call(c, h, (uint32_t[]){ 0x70040, 0x4000 });
    ctr_event *e = ctr_handle_kind(ctr_self(c), event, CTR_K_EVENT);
    CHECK(e && e->signaled);
    call(c, h, (uint32_t[]){ 0x150082, 2, 2, 0, 0 });
    call(c, h, (uint32_t[]){ 0x120000 });
}

TEST(dsp_consumed_command_progresses_to_other_pipe_on_wait)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    uint32_t h = load_probe(c, upload_12, sizeof upload_12);
    CHECK(h);
    c->r[1] = CTR_RESET_STICKY;
    CHECK_EQ(svc(c, 0x17), RL_OK);
    uint32_t event = c->r[1];
    call(c, h, (uint32_t[]){ 0x150082, 2, 3, 0, event });
    call(c, h, (uint32_t[]){ 0xd0082, 2, 4, 0x10402, BUF });
    irq_wait(c, event);
    call(c, h, (uint32_t[]){ 0x120000 });
}

TEST(dsp_long_notification_flushes_the_last_pair)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_audio_set_backend(&backend);
    rl_ctx *c = caller();
    uint32_t h = load_probe(c, upload_13, sizeof upload_13);
    CHECK(h);
    call(c, h, (uint32_t[]){ 0x70040, 0x4000 });
    CHECK_EQ(writes, 2u);
    CHECK_EQ(captured[0], 1);
    CHECK_EQ(captured[1], 1);
    call(c, h, (uint32_t[]){ 0x120000 });
    rl_audio_set_backend(NULL);
}

TEST(dsp_failed_command_restores_wrapped_pipe_input)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    uint32_t h = load_probe(c, upload_14, sizeof upload_14), out[16];
    CHECK(h);
    ctr_write32(BUF + 0x800, 0xdeadbeef);
    CHECK(request(c, h, (uint32_t[]){ 0xd0082, 2, 4, 0x10402, BUF + 0x800 }, 5, out) != RL_OK);
    CHECK_EQ(ctr_read32(0x1ff400e6) & 65535, 0);
    CHECK_EQ(ctr_read32(0x1ff400e0) & 65535, 0);
    CHECK_EQ(ctr_read32(0x1ff40078) & 65535, 6);
}

TEST(dsp_failed_command_does_not_publish_a_read)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    uint32_t h = load_probe(c, upload_14, sizeof upload_14), out[16];
    CHECK(h);
    ctr_write32(ctr_self(c)->tls + 0x180, (32u << 14) | 2);
    ctr_write32(ctr_self(c)->tls + 0x184, BUF + 0x800);
    ctr_write32(BUF + 0x800, 0xdeadbeef);
    CHECK(request(c, h, (uint32_t[]){ 0x1000c0, 2, 0, 4 }, 4, out) != RL_OK);
    CHECK_EQ(ctr_read32(BUF + 0x800), 0xdeadbeef);
    CHECK_EQ(ctr_read32(0x1ff4006c) & 65535, 6);
}

TEST(dsp_reachable_trap_uses_mixer_but_an_extension_still_runs)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_audio_set_backend(&backend);
    rl_ctx *c = caller();
    uint32_t h = load_probe(c, upload_21, sizeof upload_21);
    CHECK(h);
    const rl_3ds_dsp *entry = ctr_dsp_identify(upload_21, sizeof upload_21);
    CHECK(entry && !entry->image && entry->reason && strstr(entry->reason, "teak.trap"));
    CHECK(entry && entry->reported && *entry->reported);
    ctr_write32(BUF + 0x800, 0);
    call(c, h, (uint32_t[]){ 0xd0082, 2, 4, 0x10402, BUF + 0x800 });
    c->r[1] = CTR_RESET_STICKY;
    CHECK_EQ(svc(c, 0x17), RL_OK);
    uint32_t event = c->r[1];
    call(c, h, (uint32_t[]){ 0x150082, 2, 2, 0, event });
    call(c, h, (uint32_t[]){ 0x70040, 0x4000 });
    irq_wait(c, event);
    CHECK_EQ(call(c, h, (uint32_t[]){ 0xf0080, 2, 0 }), 32u);
    CHECK_EQ(writes, 0u);
    call(c, h, (uint32_t[]){ 0x120000 });
    h = load_probe(c, upload_22, sizeof upload_22);
    CHECK(h);
    call(c, h, (uint32_t[]){ 0x70040, 0x4000 });
    CHECK_EQ(writes, 1u);
    CHECK_EQ(captured[0], 18);
    CHECK_EQ(captured[1], 52);
    call(c, h, (uint32_t[]){ 0x120000 });
    rl_audio_set_backend(NULL);
}

TEST(dsp_reached_aot_stop_is_distinct_from_its_extension)
{
    if (!T_FIXTURE(boot()))
        return;
    ctr_p.uploads = rl_3ds_uploads;
    const rl_3ds_dsp *reached = ctr_dsp_identify(upload_32, sizeof upload_32);
    const rl_3ds_dsp *operand = ctr_dsp_identify(upload_33, sizeof upload_33);
    CHECK(reached && reached->image && !reached->reason);
    CHECK(operand && operand->image && !operand->reason);
    uint16_t code[] = {0x0400, 0x0020, 0x57f0};
    rl_teak_cpu c = {.program = code, .program_words = 3, .immutable_program = true};
    CHECK(!rl_teak_step(&c, reached->image));
    CHECK_EQ(c.pc, 1);
    const char *reason = rl_teak_step(&c, reached->image);
    CHECK(reason && strcmp(reason, "teak.trap") == 0);
    c.stop = NULL;
    code[1] = 0;
    reason = rl_teak_step(&c, reached->image);
    CHECK(reason && strcmp(reason, "teak.image.changed") == 0);
    c.stop = NULL;
    rl_teak_program_write(&c, 0, 0);
    CHECK(c.stop && strcmp(c.stop, "teak.program.immutable") == 0);
    CHECK_EQ(code[0], 0x0400);
    c.stop = NULL;
    c.pc = 0;
    code[0] = 0x0037;
    code[1] = 0x0020;
    CHECK(!rl_teak_step(&c, operand->image));
    CHECK_EQ(c.pc, 2);
    CHECK(!rl_teak_step(&c, operand->image));
    CHECK_EQ(c.pc, 2);
    c.pc = 3;
    reason = rl_teak_step(&c, operand->image);
    CHECK(reason && strcmp(reason, "teak.image.missing") == 0);
}

static void refused_layout(const uint8_t *bytes, uint32_t n, const char *reason)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    uint32_t h = service(c, "dsp::DSP"), out[16];
    ctr_p.uploads = rl_3ds_uploads;
    const rl_3ds_dsp *entry = ctr_dsp_identify(bytes, n);
    CHECK(entry && entry->invalid && !entry->image && entry->reason);
    CHECK_EQ(strcmp(entry->reason, reason), 0);
    CHECK(ctr_write(BUF, bytes, n));
    CHECK(request(c, h, (uint32_t[]){ 0x1100C2, n, 255, 255, (n << 4) | 10, BUF }, 6, out) != RL_OK);
    CHECK(!*entry->reported);
}

TEST(dsp_overlap_with_a_data_segment_cannot_select_the_mixer)
{
    refused_layout(upload_25, sizeof upload_25, "DSP1 overlapping segments");
}

TEST(dsp_source_wrap_cannot_select_the_mixer)
{
    refused_layout(upload_24, sizeof upload_24, "DSP1 segment source bounds");
}

TEST(dsp_normal_build_runs_initialized_bidirectional_pipe)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_audio_set_backend(&backend);
    rl_ctx *c = caller();
    uint32_t h = load_probe(c, upload_29, sizeof upload_29);
    CHECK(h);
    CHECK_EQ(call(c, h, (uint32_t[]){0xf0080, 2, 0}), 4u);
    ctr_write32(ctr_self(c)->tls + 0x180, (32u << 14) | 2);
    ctr_write32(ctr_self(c)->tls + 0x184, BUF + 0x800);
    CHECK_EQ(call(c, h, (uint32_t[]){0x1000c0, 2, 0, 4}), 4u);
    CHECK_EQ(ctr_read32(BUF + 0x800), 0xabcd1234);
    CHECK_EQ(call(c, h, (uint32_t[]){0xf0080, 2, 0}), 0u);
    ctr_write32(BUF, 0x1234abcd);
    call(c, h, (uint32_t[]){0xd0082, 2, 4, 0x10402, BUF});
    CHECK_EQ(ctr_read32(0x1ff400c8), 0x1234abcd);
    call(c, h, (uint32_t[]){0x70040, 0x4000});
    CHECK_EQ(writes, 1u);
    for (unsigned i = 0; i < 320; ++i)
        CHECK_EQ(captured[i], i < 160 ? 18 : -12);
    call(c, h, (uint32_t[]){0x120000});
    rl_audio_set_backend(NULL);
}

TEST(dsp_lifted_and_mixer_pipe_table_replies_match)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_audio_set_backend(&backend);
    rl_ctx *c = caller();
    ctr_p.uploads = rl_3ds_uploads;
    const rl_3ds_dsp *image = ctr_dsp_identify(upload_30, sizeof upload_30);
    CHECK(image && image->image);
    uint8_t logged = 0;
    rl_3ds_dsp mixer[] = {*image, {0}};
    mixer[0].image = NULL;
    mixer[0].reported = &logged;
    uint32_t h = service(c, "dsp::DSP"), reply[2][16];
    uint8_t expected[32];
    for (unsigned pass = 0; pass < 2; ++pass) {
        ctr_p.uploads = pass ? rl_3ds_uploads : mixer;
        CHECK(ctr_write(BUF, upload_30, sizeof upload_30));
        uint32_t n = sizeof upload_30;
        CHECK_EQ(call(c, h, (uint32_t[]){0x1100c2, n, 255, 255, (n << 4) | 10, BUF}), 1);
        c->r[1] = CTR_RESET_STICKY;
        CHECK_EQ(svc(c, 0x17), RL_OK);
        uint32_t irq = c->r[1];
        call(c, h, (uint32_t[]){0x150082, 2, 2, 0, irq});
        ctr_write32(BUF + 0x600, 0);
        call(c, h, (uint32_t[]){0xd0082, 2, 4, 0x10402, BUF + 0x600});
        call(c, h, (uint32_t[]){0x70040, 0x4000});
        irq_wait(c, irq);
        CHECK_EQ(call(c, h, (uint32_t[]){0xf0080, 2, 0}), 32);
        for (unsigned i = 0; i < 2; ++i) {
            uint32_t out[16], len = i ? 30 : 2;
            ctr_write32(ctr_self(c)->tls + 0x180, (32u << 14) | 2);
            ctr_write32(ctr_self(c)->tls + 0x184, BUF + 0x700 + 2 * i);
            CHECK_EQ(request(c, h, (uint32_t[]){0x1000c0, 2, 0, len}, 4, out), RL_OK);
            CHECK_EQ(out[2], len);
            if (!pass)
                memcpy(reply[i], out, 5 * sizeof *out);
            else
                CHECK_EQ(memcmp(reply[i], out, 5 * sizeof *out), 0);
        }
        uint8_t bytes[32];
        CHECK(ctr_read(BUF + 0x700, bytes, sizeof bytes));
        if (!pass)
            memcpy(expected, bytes, sizeof bytes);
        else
            CHECK_EQ(memcmp(expected, bytes, sizeof bytes), 0);
        call(c, h, (uint32_t[]){0x70040, 0x4000});
        call(c, h, (uint32_t[]){0x120000});
        CHECK_EQ(ctr_handle_close(irq), CTR_OK);
    }
    CHECK_EQ(writes, 2);
    rl_audio_set_backend(NULL);
}

TEST(dsp_normal_build_runs_code_only_repeated_writes)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_audio_set_backend(&backend);
    rl_ctx *c = caller();
    uint32_t h = load_probe(c, upload_18, sizeof upload_18);
    CHECK(h);
    call(c, h, (uint32_t[]){ 0x70040, 0x4000 });
    CHECK_EQ(writes, 1u);
    for (unsigned i = 0; i < 320; ++i)
        CHECK_EQ(captured[i], i < 160 ? 18 : -12);
    call(c, h, (uint32_t[]){ 0x120000 });
    rl_audio_set_backend(NULL);
}

TEST(dsp_reply_flags_survive_polling_and_clear_independently)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_audio_set_backend(&backend);
    rl_ctx *c = caller();
    uint32_t h = load_probe(c, upload_28, sizeof upload_28);
    CHECK(h);
    for (unsigned i = 0; i < 3; ++i) {
        for (unsigned j = 0; j < 3; ++j)
            CHECK_EQ(call(c, h, (uint32_t[]){0x20040, j}), j >= i);
        CHECK_EQ(call(c, h, (uint32_t[]){0x20040, i}), 1);
        CHECK_EQ(call(c, h, (uint32_t[]){0x10040, i}), 11 + i);
    }
    call(c, h, (uint32_t[]){0x120000});
    h = load_probe(c, upload_28, sizeof upload_28);
    CHECK(h);
    call(c, h, (uint32_t[]){0x120000});
    for (unsigned i = 0; i < 3; ++i)
        CHECK_EQ(call(c, h, (uint32_t[]){0x20040, i}), 0);
    rl_audio_set_backend(NULL);
}

TEST(dsp_waits_for_consumption_and_delayed_replies)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_audio_set_backend(&backend);
    rl_ctx *c = caller();
    uint32_t h = load_probe(c, upload_28, sizeof upload_28);
    CHECK(h);
    for (unsigned i = 0; i < 3; ++i)
        CHECK_EQ(call(c, h, (uint32_t[]){0x10040, i}), 11 + i);
    call(c, h, (uint32_t[]){0x30080, 0, 0x1234});
    call(c, h, (uint32_t[]){0x30080, 0, 0x4567});
    call(c, h, (uint32_t[]){0x30080, 1, 0x89ab});
    CHECK_EQ(call(c, h, (uint32_t[]){0x10040, 2}), 0x89ab);
    CHECK_EQ(call(c, h, (uint32_t[]){0x10040, 0}), 0x1234);
    CHECK_EQ(call(c, h, (uint32_t[]){0x10040, 1}), 0x4567);
    call(c, h, (uint32_t[]){0x120000});
    rl_audio_set_backend(NULL);
}

TEST(dsp_direct_mailbox_echoes_a_command_and_sets_masked_bits)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_audio_set_backend(&backend);
    rl_ctx *c = caller();
    uint32_t h = load_probe(c, upload_27, sizeof upload_27);
    CHECK(h);
    CHECK_EQ(call(c, h, (uint32_t[]){ 0x40040, 1 }), 1);
    call(c, h, (uint32_t[]){ 0xA0040, 0x80 });
    call(c, h, (uint32_t[]){ 0x30080, 1, 0x1234 });
    CHECK_EQ(call(c, h, (uint32_t[]){ 0x40040, 1 }), 0);
    call(c, h, (uint32_t[]){ 0x70040, 1 });
    CHECK_EQ(writes, 2);
    CHECK_EQ(captured[0], 0x1234);
    CHECK_EQ(call(c, h, (uint32_t[]){ 0x40040, 1 }), 1);
    CHECK_EQ(call(c, h, (uint32_t[]){ 0x20040, 1 }), 1);
    CHECK_EQ(call(c, h, (uint32_t[]){ 0x10040, 1 }), 0x1234);
    CHECK_EQ(call(c, h, (uint32_t[]){ 0x20040, 1 }), 0);
    CHECK_EQ(call(c, h, (uint32_t[]){ 0x80000 }), 0x90);
    CHECK_EQ(call(c, h, (uint32_t[]){ 0xB0000 }), 1);
    call(c, h, (uint32_t[]){ 0x90040, 0x10 });
    CHECK_EQ(call(c, h, (uint32_t[]){ 0x80000 }), 0x80);
    CHECK_EQ(call(c, h, (uint32_t[]){ 0xB0000 }), 0);
    call(c, h, (uint32_t[]){ 0x120000 });
    CHECK_EQ(call(c, h, (uint32_t[]){ 0x80000 }), 0);
    rl_audio_set_backend(NULL);
}

TEST(dsp_normal_build_routes_event_counts_to_audio)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_audio_set_backend(&backend);
    rl_ctx *c = caller();
    uint32_t h = load_probe(c, upload_26, sizeof upload_26);
    CHECK(h);
    call(c, h, (uint32_t[]){ 0x70040, 0x4000 });
    CHECK_EQ(writes, 1u);
    for (unsigned i = 0; i < 320; ++i)
        CHECK_EQ(captured[i], i < 160 ? 3 : 31);
    call(c, h, (uint32_t[]){ 0x120000 });
    rl_audio_set_backend(NULL);
}

TEST(dsp_normal_build_writes_signed_pcm_immediates)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_audio_set_backend(&backend);
    rl_ctx *c = caller();
    uint32_t h = load_probe(c, upload_31, sizeof upload_31);
    CHECK(h);
    call(c, h, (uint32_t[]){ 0x70040, 0x4000 });
    CHECK_EQ(writes, 1u);
    for (unsigned i = 0; i < 128; ++i) {
        CHECK_EQ(captured[i], INT16_MIN);
        CHECK_EQ(captured[128 + i], INT16_MAX);
    }
    for (unsigned i = 256; i < 318; ++i)
        CHECK_EQ(captured[i], 0x41c0);
    CHECK_EQ(captured[318], -4096);
    CHECK_EQ(captured[319], 0x20);
    call(c, h, (uint32_t[]){ 0x120000 });
    rl_audio_set_backend(NULL);
}

TEST(dsp_direct_calls_return_to_the_notification)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_audio_set_backend(&backend);
    rl_ctx *c = caller();
    uint32_t h = load_probe(c, upload_19, sizeof upload_19);
    CHECK(h);
    call(c, h, (uint32_t[]){ 0x70040, 0x4000 });
    CHECK_EQ(writes, 1u);
    CHECK_EQ(captured[0], 18);
    CHECK_EQ(captured[319], -12);
    call(c, h, (uint32_t[]){ 0x120000 });
    rl_audio_set_backend(NULL);
}

TEST(dsp_interrupt_handler_enables_stereo_and_returns)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_audio_set_backend(&backend);
    rl_ctx *c = caller();
    uint32_t h = load_probe(c, upload_20, sizeof upload_20);
    CHECK(h);
    call(c, h, (uint32_t[]){ 0x70040, 0x4000 });
    CHECK_EQ(writes, 1u);
    CHECK_EQ(captured[0], 18);
    CHECK_EQ(captured[319], -12);
    call(c, h, (uint32_t[]){ 0x120000 });
    rl_audio_set_backend(NULL);
}

TEST(dsp_handshake_publishes_wrapping_pipe_rings)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    uint32_t base = 0x1ff40000;
    for (unsigned i = 0; i < 2; ++i) {
        uint32_t h = load_probe(c, i ? upload_7 : upload_6, i ? sizeof upload_7 : sizeof upload_6);
        CHECK_EQ(ctr_read32(base + 0x200), i ? 0 : 0xaaaa);
        CHECK_EQ(call(c, h, (uint32_t[]){ 0xf0080, 2, 0 }), 4u);
        ctr_write32(ctr_self(c)->tls + 0x180, (32u << 14) | 2);
        ctr_write32(ctr_self(c)->tls + 0x184, BUF + 0x800);
        CHECK_EQ(call(c, h, (uint32_t[]){ 0x1000c0, 2, 0, 4 }), 4u);
        CHECK_EQ(ctr_read32(BUF + 0x800), 0xfedc0123);
        CHECK_EQ(call(c, h, (uint32_t[]){ 0xf0080, 2, 0 }), 0u);
        ctr_write32(BUF + 0x800, 0x12345678);
        call(c, h, (uint32_t[]){ 0xd0082, 2, 4, 0x10402, BUF + 0x800 });
        CHECK_EQ(ctr_read32(base + 0xe6) & 65535, 0x5678);
        CHECK_EQ(ctr_read32(base + 0xe0) & 65535, 0x1234);
        call(c, h, (uint32_t[]){ 0xd0082, 2, 4, 0x10402, BUF + 0x800 });
        CHECK_EQ(ctr_read32(base + 4), 0x00050004);
        CHECK_EQ(ctr_read32(base + 0x78) & 65535, 0x8006);
        call(c, h, (uint32_t[]){ 0x120000 });
    }
}

TEST(dsp_ahbm_narrow_transfers_at_mapped_edges)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_audio_set_backend(&backend);
    rl_ctx *c = caller();
    uint32_t va;
    CHECK_EQ(ctr_control_memory(0x10003, 0, 0, 0x1000, 3, &va), CTR_OK);
    ctr_write32(va + 8, 0xdeadbeef);
    uint32_t h = load_probe(c, upload_15, sizeof upload_15);
    CHECK(h);
    CHECK_EQ(ctr_read32(va + 8), 0xdeadbe23);
    call(c, h, (uint32_t[]){ 0x120000 });
    CHECK_EQ(ctr_control_memory(0x10003, CTR_LINEAR_END - 0x1000, 0, 0x1000, 3, &va), CTR_OK);
    ctr_write32(CTR_LINEAR_END - 4, 0xfedc1234);
    h = load_probe(c, upload_16, sizeof upload_16);
    CHECK(h);
    CHECK_EQ((uint16_t)captured[0], 0xfedc);
    CHECK_EQ(captured[1], 0);
    call(c, h, (uint32_t[]){ 0x120000 });
    rl_audio_set_backend(NULL);
}

static void rejected_dma(const uint8_t *bytes, uint32_t n)
{
    rl_ctx *c = caller();
    uint32_t h = service(c, "dsp::DSP"), out[16];
    ctr_p.uploads = rl_3ds_uploads;
    CHECK(ctr_write(BUF, bytes, n));
    rl_audio_set_backend(&backend);
    CHECK(request(c, h, (uint32_t[]){ 0x1100C2, n, 255, 255, (n << 4) | 10, BUF }, 6, out) != RL_OK);
    CHECK_EQ(writes, 0u);
    rl_audio_set_backend(NULL);
}

TEST(dsp_dma_rejects_read_only_destination)
{
    if (!T_FIXTURE(boot()))
        return;
    uint32_t va;
    CHECK_EQ(ctr_control_memory(0x10003, 0, 0, 0x1000, 3, &va), CTR_OK);
    ctr_write32(va + 8, 0xdeadbeef);
    CHECK_EQ(ctr_control_memory(6, va, 0, 0x1000, 1, &va), CTR_OK);
    rejected_dma(upload_5, sizeof upload_5);
    CHECK_EQ(ctr_read32(va + 8), 0xdeadbeef);
}

TEST(dsp_dma_rejects_one_past_fcram)
{
    if (!T_FIXTURE(boot()))
        return;
    rejected_dma(upload_17, sizeof upload_17);
}

TEST(dsp_dma_writes_stereo_to_linear_memory_without_clobbering_neighbours)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_audio_set_backend(&backend);
    rl_ctx *c = caller();
    uint32_t h = service(c, "dsp::DSP"), va;
    CHECK_EQ(ctr_control_memory(0x10003, 0, 0, 0x1000, 3, &va), CTR_OK);
    ctr_write32(va + 4, 0x55555555);
    ctr_write32(va + 12, 0xaaaaaaaa);
    ctr_p.uploads = rl_3ds_uploads;
    uint32_t n = sizeof upload_5;
    CHECK(ctr_write(BUF, upload_5, n));
    CHECK_EQ(call(c, h, (uint32_t[]){ 0x1100C2, n, 255, 255, (n << 4) | 10, BUF }), 1u);
    CHECK_EQ(ctr_read32(va + 4), 0x55555555);
    CHECK_EQ(ctr_read32(va + 8), 0xfedc0123);
    CHECK_EQ(ctr_read32(va + 12), 0xaaaaaaaa);
    CHECK_EQ(writes, 1u);
    CHECK_EQ((uint16_t)captured[0], 0x0123);
    CHECK_EQ((uint16_t)captured[1], 0xfedc);
    call(c, h, (uint32_t[]){ 0x120000 });
    rl_audio_set_backend(NULL);
}

TEST(dsp_ahbm_short_burst_reads_committed_fcram_into_stereo)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_audio_set_backend(&backend);
    rl_ctx *c = caller();
    uint32_t h = service(c, "dsp::DSP"), va;
    CHECK_EQ(ctr_control_memory(0x10003, 0, 0, 0x1000, 3, &va), CTR_OK);
    CHECK_EQ(va, CTR_LINEAR_BASE);
    ctr_p.uploads = rl_3ds_uploads;
    uint32_t n = sizeof upload_4;
    CHECK(ctr_write(BUF, upload_4, n));
    for (unsigned i = 0; i < 2; ++i) {
        ctr_write32(va + 8, i ? 0x1234fffe : 0xabcd4321);
        CHECK_EQ(call(c, h, (uint32_t[]){ 0x1100C2, n, 255, 255, (n << 4) | 10, BUF }), 1u);
        CHECK_EQ(writes, i + 1);
        CHECK_EQ((uint16_t)captured[0], i ? 0xfffe : 0x4321);
        CHECK_EQ((uint16_t)captured[1], i ? 0x1234 : 0xabcd);
        call(c, h, (uint32_t[]){ 0x120000 });
    }
    rl_audio_set_backend(NULL);
}

TEST(dsp_lifted_components_write_distinct_pairs_and_keep_the_handshake_path)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_audio_set_backend(&backend);
    rl_ctx *c = caller();
    uint32_t h = service(c, "dsp::DSP");
    ctr_p.uploads = rl_3ds_uploads;
    const uint8_t *uploads[] = { upload_0, upload_1, upload_2, upload_3 };
    for (unsigned i = 0; i < 4; i++) {
        uint32_t n = i < 2 ? sizeof upload_0 : sizeof upload_2;
        CHECK(ctr_write(BUF, uploads[i], n));
        CHECK_EQ(call(c, h, (uint32_t[]){ 0x1100C2, n, 255, 255, (n << 4) | 10, BUF }), 1u);
        if (i < 2) {
            CHECK_EQ(writes, 0u);
        } else {
            CHECK_EQ(writes, i - 1);
            CHECK_EQ(captured[0], 18);
            CHECK_EQ(captured[1], i == 2 ? -12 : 52);
        }
        call(c, h, (uint32_t[]){ 0x120000 });
    }
    rl_audio_set_backend(NULL);
}
#endif
