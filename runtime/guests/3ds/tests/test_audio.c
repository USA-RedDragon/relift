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
}

static uint32_t call(rl_ctx *c, uint32_t dsp, const uint32_t *cmd)
{
    uint32_t out[16] = { 0 };
    if (request(c, dsp, cmd, 1 + ctr_ipc_normal(*cmd) + ctr_ipc_translate(*cmd), out) != RL_OK || out[1]) {
        t_fail(__FILE__, __LINE__, "audio IPC header failed", *cmd, out[1], 1);
        return 0;
    }
    return ctr_ipc_translate(out[0]) && ctr_ipc_normal(out[0]) == 1 ? out[3] : out[2];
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

static void start(rl_ctx *c, audio_client *a)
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
