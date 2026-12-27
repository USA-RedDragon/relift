/**
 * @file test_audio.c
 * @brief Authored IPC probes using libctru's command headers and kernel events.
 */
#include "ctr.h"
#include "runner.h"

#include <string.h>

#define TEXT 0x00100000u
#define BUF 0x00200000u

static uint8_t g_text[0x1000];

static const ctr_segment g_segs[] = {
    { TEXT, 0x1000, g_text, sizeof g_text, CTR_PERM_R | CTR_PERM_X },
    { BUF, 0x10000, NULL, 0, CTR_PERM_R | CTR_PERM_W },
};

static int svc(rl_ctx *c, uint32_t n) { return rl_3ds_svc(c, rl_mem_base(), n); }

static uint64_t entry(rl_ctx *c, uint8_t *mem)
{
    (void)c;
    (void)mem;
    return RL_OK;
}

static const rl_fn_entry g_fns[] = {
    { TEXT, 4, RL_FN_MAY_UNWIND, entry },
};

static bool boot(void)
{
    static const rl_guest_desc guest = { .name = "3ds-test", .page_size = CTR_PAGE, .address_bits = 32, .tick_hz = CTR_TICK_HZ };
    if (rl_core_init(&guest, rl_arm32_cpu()) != 0)
        return false;
    rl_units_reset();
    static rl_unit u;
    memset(&u, 0, sizeof u);
    u.abi_version = RL_ABI_VERSION;
    u.ctx_size = sizeof(rl_ctx);
    u.fn_count = 1;
    u.fns = g_fns;
    u.name = "3ds-test";
    const rl_unit *list[] = { &u };
    if (rl_units_register(list, 1) != 0)
        return false;
    ctr_process_init();
    ctr_services_install();
    if (ctr_mem_init(g_segs, 2, 0x10000) != 0)
        return false;
    rl_set_mem_base(ctr_p.vm.base);
    return true;
}

static rl_ctx *caller(void)
{
    ctr_thread *t = NULL;
    ctr_lock();
    uint32_t r = ctr_thread_create(TEXT, 0, CTR_STACK_TOP, 0x30, 0, &t);
    ctr_unlock();
    if (r != CTR_OK)
        return NULL;
    rl_thread_bind(t->rt);
    ctr_p.cores[0].holder = t;
    t->state = CTR_TS_RUNNING;
    return t->c;
}

/** @brief Sends n words on session h; the first 16 reply words in out. */
static int request(rl_ctx *c, uint32_t h, const uint32_t *words, uint32_t n, uint32_t *out)
{
    ctr_thread *t = ctr_self(c);
    for (uint32_t i = 0; i < n; i++)
        ctr_write32(ctr_cmdbuf(t) + 4u * i, words[i]);
    c->r[0] = h;
    int r = svc(c, 0x32);
    for (uint32_t i = 0; i < 16; i++)
        out[i] = ctr_read32(ctr_cmdbuf(t) + 4u * i);
    return r;
}

/** @brief A session to the service called name, through srv:. */
static uint32_t service(rl_ctx *c, const char *name)
{
    static const char port[] = "srv:";
    ctr_write(BUF + 0xFF00u, port, sizeof port);
    c->r[1] = BUF + 0xFF00u;
    if (svc(c, 0x2D) != RL_OK || c->r[0] != CTR_OK)
        return 0;
    uint32_t srv = c->r[1];
    uint32_t w[2] = { 0, 0 };
    size_t n = strlen(name);
    memcpy(w, name, n);
    uint32_t get[] = { 0x00050100u, w[0], w[1], (uint32_t)n, 0 };
    uint32_t out[16];
    if (request(c, srv, get, 5, out) != RL_OK || out[1] != CTR_OK)
        return 0;
    return out[3];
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
