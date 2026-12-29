/**
 * @file test_services.c
 * @brief The host services through srv: and svcSendSyncRequest as a
 * libctru program calls them: APT's start and close sequence and its shared
 * font, cfg, ptm, ndm,
 * ac, hid's shared memory and events, and fs:USER's archives and sessions.
 */
#include "ctr.h"
#include "services.h"
#include "srv_fs.h"
#include "save_journal.h"
#include "srv_hid.h"
#include "gsp.h"
#include "sysfont.h"

#include <relift/net.h>
#include <relift/settings.h>

#include <stdio.h>
#include "runner.h"

#include <stdlib.h>
#include <string.h>
#if !defined(_WIN32)
#include <sys/stat.h>
#include <unistd.h>
#include "stop_report.h"
#endif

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

static uint64_t entry_apt_registration(rl_ctx *c, uint8_t *mem);
static uint64_t entry_srv_notifications(rl_ctx *c, uint8_t *mem);
static uint64_t entry_apt_finalize(rl_ctx *c, uint8_t *mem);
static uint64_t entry_process_resources(rl_ctx *c, uint8_t *mem);
static uint64_t entry_cam_trim(rl_ctx *c, uint8_t *mem);
static uint64_t entry_fs_open_views(rl_ctx *c, uint8_t *mem);
static uint64_t entry_fs_product_missing(rl_ctx *c, uint8_t *mem);
static uint64_t entry_y2r_format(rl_ctx *c, uint8_t *mem);
static uint64_t entry_y2r_transfer(rl_ctx *c, uint8_t *mem);
static uint64_t entry_y2r_pixels(rl_ctx *c, uint8_t *mem);
static uint64_t entry_mvd_size(rl_ctx *c, uint8_t *mem);
static uint64_t entry_mvd_waiter(rl_ctx *c, uint8_t *mem);
static uint64_t entry_srv_dynamic(rl_ctx *c, uint8_t *mem);
static uint64_t entry_srv_dynamic_waiter(rl_ctx *c, uint8_t *mem);

static uint64_t entry_soc_blocking(rl_ctx *c, uint8_t *mem);
static uint64_t entry_soc_block_competing(rl_ctx *c, uint8_t *mem);

static uint64_t entry_soc_tcp_blocking(rl_ctx *c, uint8_t *mem);
static uint64_t entry_soc_tcp_worker(rl_ctx *c, uint8_t *mem);

static const rl_fn_entry g_fns[] = {
    { TEXT, 4, RL_FN_MAY_UNWIND, entry },
    { TEXT + 4, 4, RL_FN_MAY_UNWIND, entry_apt_registration },
    { TEXT + 8, 4, RL_FN_MAY_UNWIND, entry_srv_notifications },
    { TEXT + 12, 4, RL_FN_MAY_UNWIND, entry_apt_finalize },
    { TEXT + 16, 4, RL_FN_MAY_UNWIND, entry_cam_trim },
    { TEXT + 24, 4, RL_FN_MAY_UNWIND, entry_process_resources },
    { TEXT + 28, 4, RL_FN_MAY_UNWIND, entry_fs_open_views },
    { TEXT + 32, 4, RL_FN_MAY_UNWIND, entry_fs_product_missing },
    { TEXT + 36, 4, RL_FN_MAY_UNWIND, entry_y2r_format },
    { TEXT + 40, 4, RL_FN_MAY_UNWIND, entry_y2r_transfer },
    { TEXT + 44, 4, RL_FN_MAY_UNWIND, entry_y2r_pixels },
    { TEXT + 48, 4, RL_FN_MAY_UNWIND, entry_mvd_size },
    { TEXT + 52, 4, RL_FN_MAY_UNWIND, entry_mvd_waiter },
    { TEXT + 56, 4, RL_FN_MAY_UNWIND, entry_srv_dynamic },
    { TEXT + 60, 4, RL_FN_MAY_UNWIND, entry_srv_dynamic_waiter },
    { TEXT + 64, 4, RL_FN_MAY_UNWIND, entry_soc_blocking },
    { TEXT + 68, 4, RL_FN_MAY_UNWIND, entry_soc_block_competing },
    { TEXT + 72, 4, RL_FN_MAY_UNWIND, entry_soc_tcp_blocking },
    { TEXT + 76, 4, RL_FN_MAY_UNWIND, entry_soc_tcp_worker },
};

static bool boot_model(bool new_prod)
{
    static const rl_guest_desc guest = { .name = "3ds-test", .page_size = CTR_PAGE, .address_bits = 32, .tick_hz = CTR_TICK_HZ };
    if (rl_core_init(&guest, rl_arm32_cpu()) != 0)
        return false;
    rl_units_reset();
    static rl_unit u;
    memset(&u, 0, sizeof u);
    u.abi_version = RL_ABI_VERSION;
    u.ctx_size = sizeof(rl_ctx);
    u.fn_count = sizeof g_fns / sizeof g_fns[0];
    u.fns = g_fns;
    u.name = "3ds-test";
    const rl_unit *list[] = { &u };
    if (rl_units_register(list, 1) != 0)
        return false;
    rl_settings_set_game("fixture");
    if (new_prod)
        ctr_process_init_new_prod();
    else
        ctr_process_init();
    ctr_services_install();
    if (ctr_mem_init(g_segs, 2, 0x10000) != 0)
        return false;
    rl_set_mem_base(ctr_p.vm.base);
    return true;
}

static bool boot(void) { return boot_model(false); }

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
static int send_request(rl_ctx *c, uint32_t h, const uint32_t *words, uint32_t n)
{
    ctr_thread *t = ctr_self(c);
    for (uint32_t i = 0; i < n; i++)
        ctr_write32(ctr_cmdbuf(t) + 4u * i, words[i]);
    c->r[0] = h;
    return svc(c, 0x32);
}

static void read_reply(rl_ctx *c, uint32_t *out)
{
    uint32_t base = ctr_cmdbuf(ctr_self(c));
    for (uint32_t i = 0; i < 16; i++)
        out[i] = ctr_read32(base + 4u * i);
}

static int request(rl_ctx *c, uint32_t h, const uint32_t *words, uint32_t n, uint32_t *out)
{
    int r = send_request(c, h, words, n);
    read_reply(c, out);
    return r;
}

static int request_running(rl_ctx *c, uint32_t h, const uint32_t *words, uint32_t n, uint32_t *out)
{
    int r = send_request(c, h, words, n);
    if (r == RL_OK)
        read_reply(c, out);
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

/** @brief Sets t's receive static buffer index to size bytes at addr. */
static void receive_buffer(rl_ctx *c, uint32_t index, uint32_t addr, uint32_t size)
{
    ctr_thread *t = ctr_self(c);
    ctr_write32(t->tls + 0x180u + 8u * index, 0x2u | index << 10 | size << 14);
    ctr_write32(t->tls + 0x184u + 8u * index, addr);
}

static const uint32_t mvd_sizes[][4] = {
    { 2, 17, 29, 17 * 29 * 2 }, { 6, 23, 3000, 23 * 1920 * 2 },
    { 0x1006, UINT32_MAX, 19, 1920 * 19 * 4 },
    { 0x1006, 1921, UINT32_MAX, 1920 * 1920 * 4 }, { 2, 0, 9, 0 },
};

static uint64_t entry_mvd_waiter(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    uint32_t out[16], srv = c->r[0];
    const uint32_t get[] = { 0x00050100u, 0x3A64766Du, 0x00445453u, 7, 0 };
    ctr_write32(BUF + 0x64, 1);
    if (request_running(c, srv, get, 5, out) != RL_OK)
        return RL_PENDING;
    ctr_write32(BUF + 0x68, out[0]);
    ctr_write32(BUF + 0x6C, out[1]);
    if (out[0] == 0x00050042u && out[1] == CTR_OK) {
        c->r[0] = out[3];
        if (svc(c, 0x23) != RL_OK)
            return RL_PENDING;
    }
    return (uint64_t)svc(c, 0x09);
}

static uint64_t entry_mvd_size(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    const char port[] = "srv:";
    if (!ctr_write(BUF, port, sizeof port))
        return RL_OK;
    c->r[1] = BUF;
    if (svc(c, 0x2D) != RL_OK || c->r[0] != CTR_OK)
        return RL_PENDING;
    uint32_t out[16], srv = c->r[1];
    const uint32_t get[] = { 0x00050100u, 0x3A64766Du, 0x00445453u, 7, 1 };
    if (request_running(c, srv, get, 5, out) != RL_OK)
        return RL_PENDING;
    if (out[0] != 0x00050042u || out[1] != CTR_OK)
        return RL_OK;
    uint32_t mvd = out[3];
    if (request_running(c, srv, get, 5, out) != RL_OK)
        return RL_PENDING;
    ctr_write32(BUF + 0x10, out[0]);
    ctr_write32(BUF + 0x14, out[1]);
    for (uint32_t i = 0; i < sizeof mvd_sizes / sizeof mvd_sizes[0]; ++i) {
        uint32_t cmd[] = { 0x000400C0u, mvd_sizes[i][0], mvd_sizes[i][1], mvd_sizes[i][2] };
        if (request_running(c, mvd, cmd, 4, out) != RL_OK)
            return RL_PENDING;
        for (uint32_t j = 0; j < 3; ++j)
            ctr_write32(BUF + 0x18 + 12 * i + 4 * j, out[j]);
    }
    c->r[0] = 0x28;
    c->r[1] = TEXT + 52;
    c->r[2] = srv;
    c->r[3] = CTR_STACK_TOP - 0x4000u;
    c->r[4] = 0;
    if (svc(c, 0x08) != RL_OK || c->r[0] != CTR_OK)
        return (uint64_t)svc(c, 0x03);
    uint32_t waiter = c->r[1];
    ctr_write32(BUF + 0x70, ctr_read32(BUF + 0x64) == 1 && ctr_read32(BUF + 0x68) == 0);
    c->r[0] = mvd;
    if (svc(c, 0x23) != RL_OK || c->r[0] != CTR_OK)
        return RL_PENDING;
    c->r[0] = waiter;
    c->r[2] = 100000000;
    c->r[3] = 0;
    if (svc(c, 0x24) != RL_OK || c->r[0] != CTR_OK)
        return (uint64_t)svc(c, 0x03);
    if (request_running(c, srv, get, 5, out) != RL_OK)
        return RL_PENDING;
    ctr_write32(BUF + 0x54, out[0]);
    ctr_write32(BUF + 0x58, out[1]);
    if (ctr_read32(BUF + 0x5C)) {
        const uint32_t bad[] = { 0x000400C0u, 3, 19, 29 };
        if (request_running(c, out[3], bad, 4, out) != RL_OK)
            return RL_PENDING;
    }
    ctr_write32(BUF + 0x60, 0x4D564400u);
    return (uint64_t)svc(c, 0x03);
}

TEST(mvd_new_guest_computes_sizes_and_reopens_its_single_session)
{
    if (!T_FIXTURE(boot_model(true)))
        return;
    uint32_t code = UINT32_MAX;
    CHECK_EQ(ctr_run_main(TEXT + 48, 0x30, &code), 0);
    CHECK_EQ(code, 0u);
    CHECK_EQ(ctr_read32(BUF + 0x60), 0x4D564400u);
    CHECK_EQ(ctr_read32(BUF + 0x10), 0x00050042u);
    CHECK_EQ(ctr_read32(BUF + 0x14), 0xD0401834u);
    for (uint32_t i = 0; i < sizeof mvd_sizes / sizeof mvd_sizes[0]; ++i) {
        CHECK_EQ(ctr_read32(BUF + 0x18 + 12 * i), 0x00040080u);
        CHECK_EQ(ctr_read32(BUF + 0x1C + 12 * i), CTR_OK);
        CHECK_EQ(ctr_read32(BUF + 0x20 + 12 * i), mvd_sizes[i][3]);
    }
    CHECK_EQ(ctr_read32(BUF + 0x54), 0x00050042u);
    CHECK_EQ(ctr_read32(BUF + 0x58), CTR_OK);
    CHECK_EQ(ctr_read32(BUF + 0x70), 1u);
    CHECK_EQ(ctr_read32(BUF + 0x68), 0x00050042u);
    CHECK_EQ(ctr_read32(BUF + 0x6C), CTR_OK);
}

TEST(mvd_old_guest_cannot_discover_new_decoder)
{
    if (!T_FIXTURE(boot()))
        return;
    uint32_t code = UINT32_MAX;
    CHECK_EQ(ctr_run_main(TEXT + 48, 0x30, &code), 0);
    CHECK_EQ(code, 70u);
    CHECK_EQ(ctr_read32(BUF + 0x60), 0u);
}

TEST(mvd_new_guest_stops_at_unsupported_image_type)
{
    if (!T_FIXTURE(boot_model(true)))
        return;
    ctr_write32(BUF + 0x5C, 1);
    uint32_t code = UINT32_MAX;
    CHECK_EQ(ctr_run_main(TEXT + 48, 0x30, &code), 0);
    CHECK_EQ(code, 70u);
    CHECK_EQ(ctr_read32(BUF + 0x54), 0x00050042u);
    CHECK_EQ(ctr_read32(BUF + 0x60), 0u);
}

static const uint32_t srv_note_read[] = { 0x000B0000u };

static uint32_t srv_note_connect(rl_ctx *c)
{
    static const char port[] = "srv:";
    const uint32_t reg[] = { 0x00010002u, 0x20u, 0u };
    uint32_t out[16];
    ctr_write(BUF + 0xFF00u, port, sizeof port);
    c->r[1] = BUF + 0xFF00u;
    if (svc(c, 0x2D) != RL_OK || c->r[0] != CTR_OK)
        return 0;
    uint32_t h = c->r[1];
    if (request_running(c, h, reg, 3, out) != RL_OK || out[0] != 0x00010040u || out[1] != CTR_OK)
        return 0;
    return h;
}

static const uint32_t srv_dynamic_name = 0x6E796C72u;

static uint32_t srv_dynamic_close(rl_ctx *c, uint32_t handle)
{
    c->r[0] = handle;
    return svc(c, 0x23) == RL_OK ? c->r[0] : UINT32_MAX;
}

static uint64_t entry_srv_dynamic_waiter(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    uint32_t srv = srv_note_connect(c), out[16];
    if (ctr_p.exiting)
        return RL_PENDING;
    if (!srv)
        return (uint64_t)svc(c, 0x09);
    const uint32_t get[] = { 0x00050100u, srv_dynamic_name, 0, 4, 0 };
    ctr_write32(BUF + 0x30u, 1);
    if (request_running(c, srv, get, 5, out) != RL_OK)
        return RL_PENDING;
    ctr_write32(BUF + 0x34u, out[0]);
    ctr_write32(BUF + 0x38u, out[1]);
    if (out[1] == CTR_OK)
        ctr_write32(BUF + 0x3Cu, srv_dynamic_close(c, out[3]));
    return (uint64_t)svc(c, 0x09);
}

static uint64_t entry_srv_dynamic(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    uint32_t srv = srv_note_connect(c), out[16];
    if (ctr_p.exiting)
        return RL_PENDING;
    if (!srv)
        return (uint64_t)svc(c, 0x03);
    if (ctr_read32(BUF + 0x80u)) {
        c->r[2] = 0;
        c->r[3] = 1;
        if (svc(c, 0x47) != RL_OK)
            return RL_PENDING;
        if (c->r[0] != CTR_OK)
            return (uint64_t)svc(c, 0x03);
        uint32_t reg[] = { 0x000600C2u, srv_dynamic_name, 0, 4, 0, c->r[2] };
        uint32_t make[] = { 0x00080100u, srv_dynamic_name, 0, 4, 0 };
        uint32_t remove[] = { 0x000700C0u, srv_dynamic_name, 0, 4 };
        if (request_running(c, srv, reg, 6, out) != RL_OK)
            return RL_PENDING;
        ctr_write32(BUF, out[0]);
        ctr_write32(BUF + 4, out[1]);
        if (out[1] != CTR_OK)
            return (uint64_t)svc(c, 0x03);
        if (request_running(c, srv, reg, 6, out) != RL_OK)
            return RL_PENDING;
        ctr_write32(BUF + 8, out[1]);
        if (srv_dynamic_close(c, reg[5]) != CTR_OK)
            return (uint64_t)svc(c, 0x03);
        if (request_running(c, srv, make, 5, out) != RL_OK)
            return RL_PENDING;
        ctr_write32(BUF + 0x0Cu, out[0]);
        ctr_write32(BUF + 0x10u, out[1]);
        c->r[1] = out[3];
        if (svc(c, 0x48) != RL_OK)
            return RL_PENDING;
        ctr_write32(BUF + 0x14u, c->r[0]);
        if (request_running(c, srv, remove, 4, out) != RL_OK)
            return RL_PENDING;
        ctr_write32(BUF + 0x18u, out[0]);
        ctr_write32(BUF + 0x1Cu, out[1]);
        if (request_running(c, srv, make, 5, out) != RL_OK)
            return RL_PENDING;
        ctr_write32(BUF + 0x20u, out[1]);
    } else {
        const uint32_t reg[] = { 0x00030100u, srv_dynamic_name, 0, 4, 1 };
        const uint32_t get[] = { 0x00050100u, srv_dynamic_name, 0, 4, 1 };
        const uint32_t remove[] = { 0x000400C0u, srv_dynamic_name, 0, 4 };
        if (request_running(c, srv, reg, 5, out) != RL_OK)
            return RL_PENDING;
        ctr_write32(BUF, out[0]);
        ctr_write32(BUF + 4, out[1]);
        if (out[1] != CTR_OK || !out[3])
            return (uint64_t)svc(c, 0x03);
        if (request_running(c, srv, reg, 5, out) != RL_OK)
            return RL_PENDING;
        ctr_write32(BUF + 8, out[1]);
        if (request_running(c, srv, get, 5, out) != RL_OK)
            return RL_PENDING;
        ctr_write32(BUF + 0x0Cu, out[0]);
        ctr_write32(BUF + 0x10u, out[1]);
        if (out[1] != CTR_OK || !out[3])
            return (uint64_t)svc(c, 0x03);
        uint32_t client = out[3];
        if (request_running(c, srv, get, 5, out) != RL_OK)
            return RL_PENDING;
        ctr_write32(BUF + 0x14u, out[1]);
        c->r[0] = 0x28;
        c->r[1] = TEXT + 60;
        c->r[2] = 0;
        c->r[3] = CTR_STACK_TOP - 0x4000u;
        c->r[4] = 0;
        if (svc(c, 0x08) != RL_OK)
            return RL_PENDING;
        if (c->r[0] != CTR_OK)
            return (uint64_t)svc(c, 0x03);
        uint32_t worker = c->r[1];
        ctr_write32(BUF + 0x28u, ctr_read32(BUF + 0x30u) == 1 && ctr_read32(BUF + 0x34u) == 0);
        if (srv_dynamic_close(c, client) != CTR_OK)
            return (uint64_t)svc(c, 0x03);
        c->r[0] = worker;
        c->r[2] = 100000000;
        c->r[3] = 0;
        if (svc(c, 0x24) != RL_OK)
            return RL_PENDING;
        if (c->r[0] != CTR_OK)
            return (uint64_t)svc(c, 0x03);
        if (request_running(c, srv, remove, 4, out) != RL_OK)
            return RL_PENDING;
        ctr_write32(BUF + 0x18u, out[0]);
        ctr_write32(BUF + 0x1Cu, out[1]);
        if (request_running(c, srv, remove, 4, out) != RL_OK)
            return RL_PENDING;
        ctr_write32(BUF + 0x20u, out[1]);
    }
    ctr_write32(BUF + 0x24u, 0x53525621u);
    return (uint64_t)svc(c, 0x03);
}

TEST(srv_guest_registers_a_service_and_unblocks_a_second_client)
{
    if (!T_FIXTURE(boot()))
        return;
    uint32_t code = UINT32_MAX;
    CHECK_EQ(ctr_run_main(TEXT + 56, 0x30, &code), 0);
    CHECK_EQ(code, 0u);
    CHECK_EQ(ctr_read32(BUF + 0x24u), 0x53525621u);
    const uint32_t expected[] = { 0x00030042u, 0, 0xD9001BFCu, 0x00050042u, 0, 0xD0401834u, 0x00040040u, 0, 0xD8801BFAu };
    for (uint32_t i = 0; i < sizeof expected / sizeof expected[0]; ++i)
        CHECK_EQ(ctr_read32(BUF + 4 * i), expected[i]);
    CHECK_EQ(ctr_read32(BUF + 0x28u), 1u);
    CHECK_EQ(ctr_read32(BUF + 0x34u), 0x00050042u);
    CHECK_EQ(ctr_read32(BUF + 0x38u), CTR_OK);
    CHECK_EQ(ctr_read32(BUF + 0x3Cu), CTR_OK);
}

TEST(srv_guest_registers_and_removes_a_shared_client_port)
{
    if (!T_FIXTURE(boot()))
        return;
    ctr_write32(BUF + 0x80u, 1);
    uint32_t code = UINT32_MAX;
    CHECK_EQ(ctr_run_main(TEXT + 56, 0x30, &code), 0);
    CHECK_EQ(code, 0u);
    CHECK_EQ(ctr_read32(BUF + 0x24u), 0x53525621u);
    const uint32_t expected[] = { 0x00060040u, 0, 0xD9001BFCu, 0x00080042u, 0, 0, 0x00070040u, 0, 0xD8801BFAu };
    for (uint32_t i = 0; i < sizeof expected / sizeof expected[0]; ++i)
        CHECK_EQ(ctr_read32(BUF + 4 * i), expected[i]);
}

static uint32_t srv_note_enable(rl_ctx *c, uint32_t h)
{
    const uint32_t enable[] = { 0x00020000u };
    uint32_t out[16];
    if (request_running(c, h, enable, 1, out) != RL_OK || out[0] != 0x00020042u ||
        out[1] != CTR_OK || out[2] != 0)
        return 0;
    return out[3];
}

static uint32_t srv_note_poll(rl_ctx *c, uint32_t sem)
{
    c->r[0] = sem;
    c->r[2] = c->r[3] = 0;
    return svc(c, 0x24) == RL_OK ? (uint32_t)c->r[0] : UINT32_MAX;
}

static void srv_note_subscriptions(rl_ctx *c, uint32_t a, uint32_t b)
{
    uint32_t out[16];
    uint32_t sub[] = { 0x00090040u, 0xC000u };
    CHECK_EQ(request_running(c, a, sub, 2, out), RL_OK);
    CHECK_EQ(out[0], 0x00090040u);
    CHECK_EQ(out[1], 0xD8806404u);
    CHECK(srv_note_enable(c, a) != 0);
    for (unsigned i = 0; i < 17; i++) {
        sub[1] = 0xC000u + i;
        CHECK_EQ(request_running(c, a, sub, 2, out), RL_OK);
        CHECK_EQ(out[0], 0x00090040u);
        CHECK_EQ(out[1], CTR_OK);
    }
    CHECK_EQ(request_running(c, b, sub, 2, out), RL_OK);
    CHECK_EQ(out[1], 0xD9006403u);
    sub[1] = 0xC100u;
    CHECK_EQ(request_running(c, b, sub, 2, out), RL_OK);
    CHECK_EQ(out[1], 0xD9006405u);
    const uint32_t unsub[] = { 0x000A0040u, 0xC000u };
    CHECK_EQ(request_running(c, b, unsub, 2, out), RL_OK);
    CHECK_EQ(out[0], 0x000A0040u);
    CHECK_EQ(out[1], CTR_OK);
    CHECK_EQ(request_running(c, a, unsub, 2, out), RL_OK);
    CHECK_EQ(out[1], 0xD8806404u);
    CHECK_EQ(request_running(c, b, sub, 2, out), RL_OK);
    CHECK_EQ(out[1], CTR_OK);
}

static void srv_note_queue(rl_ctx *c, uint32_t a, uint32_t b)
{
    const uint32_t sem1 = srv_note_enable(c, a), sem2 = srv_note_enable(c, b);
    CHECK(sem1 && sem2 && sem1 != sem2);
    c->r[0] = sem1;
    CHECK_EQ(svc(c, 0x23), RL_OK);
    CHECK_EQ(c->r[0], CTR_OK);
    CHECK_EQ(srv_note_poll(c, sem2), CTR_TIMEOUT);
    uint32_t out[16];
    CHECK_EQ(request_running(c, b, srv_note_read, 1, out), RL_OK);
    CHECK_EQ(out[0], 0x000B0080u);
    CHECK_EQ(out[1], 0xD8806404u);
    const uint32_t sub0[] = { 0x00090040u, 0xC000u }, sub1[] = { 0x00090040u, 0xC001u };
    CHECK_EQ(request_running(c, a, sub0, 2, out), RL_OK);
    CHECK_EQ(out[1], CTR_OK);
    CHECK_EQ(request_running(c, a, sub1, 2, out), RL_OK);
    CHECK_EQ(out[1], CTR_OK);
    uint32_t publish[] = { 0x000C0080u, 0xC000u, 1u };
    for (unsigned i = 0; i < 2; i++) {
        CHECK_EQ(request_running(c, b, publish, 3, out), RL_OK);
        CHECK_EQ(out[0], 0x000C0040u);
        CHECK_EQ(out[1], CTR_OK);
    }
    for (unsigned i = 1; i < 16; i++) {
        publish[1] = 0xC000u + (i & 1u);
        publish[2] = 0u;
        CHECK_EQ(request_running(c, b, publish, 3, out), RL_OK);
        CHECK_EQ(out[1], CTR_OK);
    }
    CHECK_EQ(request_running(c, b, publish, 3, out), RL_OK);
    CHECK_EQ(out[1], 0xD8606408u);
    publish[2] = 2u;
    CHECK_EQ(request_running(c, b, publish, 3, out), RL_OK);
    CHECK_EQ(out[1], CTR_OK);
    const uint32_t unsub[] = { 0x000A0040u, 0xC000u };
    CHECK_EQ(request_running(c, a, unsub, 2, out), RL_OK);
    CHECK_EQ(out[1], CTR_OK);
    for (unsigned i = 0; i < 16; i++) {
        CHECK_EQ(srv_note_poll(c, sem2), CTR_OK);
        CHECK_EQ(request_running(c, b, srv_note_read, 1, out), RL_OK);
        CHECK_EQ(out[0], 0x000B0080u);
        CHECK_EQ(out[1], CTR_OK);
        CHECK_EQ(out[2], 0xC000u + (i & 1u));
    }
    CHECK_EQ(srv_note_poll(c, sem2), CTR_TIMEOUT);
    publish[1] = 0xC000u;
    CHECK_EQ(request_running(c, b, publish, 3, out), RL_OK);
    CHECK_EQ(out[1], CTR_OK);
    CHECK_EQ(srv_note_poll(c, sem2), CTR_TIMEOUT);
    CHECK_EQ(request_running(c, b, srv_note_read, 1, out), RL_OK);
    CHECK_EQ(out[1], 0xD8806404u);
}

static void srv_note_subscriber_list(rl_ctx *c, uint32_t a, uint32_t b)
{
    uint32_t out[16];
    const uint32_t pub[] = { 0x000D0040u, 0xC000u };
    CHECK_EQ(request_running(c, b, pub, 2, out), RL_OK);
    CHECK_EQ(out[0], 0x000D0F80u);
    CHECK_EQ(out[1], CTR_OK);
    CHECK_EQ(out[2], 0u);
    const uint32_t sem = srv_note_enable(c, a);
    CHECK(sem);
    const uint32_t sub[] = { 0x00090040u, 0xC000u };
    CHECK_EQ(request_running(c, a, sub, 2, out), RL_OK);
    CHECK_EQ(out[1], CTR_OK);
    c->r[1] = CTR_CUR_PROCESS;
    CHECK_EQ(svc(c, 0x35), RL_OK);
    CHECK_EQ(c->r[0], CTR_OK);
    const uint32_t pid = c->r[1];
    CHECK_EQ(request_running(c, b, pub, 2, out), RL_OK);
    CHECK_EQ(out[0], 0x000D0F80u);
    CHECK_EQ(out[1], CTR_OK);
    CHECK_EQ(out[2], 1u);
    CHECK_EQ(out[3], pid);
    CHECK_EQ(srv_note_poll(c, sem), CTR_OK);
    CHECK_EQ(request_running(c, a, srv_note_read, 1, out), RL_OK);
    CHECK_EQ(out[1], CTR_OK);
    CHECK_EQ(out[2], 0xC000u);
    CHECK_EQ(srv_note_poll(c, sem), CTR_TIMEOUT);
    for (unsigned i = 0; i < 16; i++) {
        CHECK_EQ(request_running(c, b, pub, 2, out), RL_OK);
        CHECK_EQ(out[1], CTR_OK);
        CHECK_EQ(out[2], 1u);
        CHECK_EQ(out[3], pid);
    }
    CHECK_EQ(request_running(c, b, pub, 2, out), RL_OK);
    CHECK_EQ(out[0], 0x000D0F80u);
    CHECK_EQ(out[1], 0xD8606408u);
}

static void srv_note_no_subscriber(rl_ctx *c, uint32_t h)
{
    const uint32_t publish[] = { 0x000C0080u, 0xC000u, 0u };
    uint32_t out[16];
    CHECK_EQ(request_running(c, h, publish, 3, out), RL_OK);
    CHECK_EQ(out[0], 0x000C0040u);
    CHECK_EQ(out[1], CTR_OK);
}

static void srv_note_unsubscribe_missing(rl_ctx *c, uint32_t h)
{
    const uint32_t unsubscribe[] = { 0x000A0040u, 0xC000u };
    uint32_t out[16];
    CHECK(srv_note_enable(c, h) != 0);
    CHECK_EQ(request_running(c, h, unsubscribe, 2, out), RL_OK);
    CHECK_EQ(out[0], 0x000A0040u);
    CHECK_EQ(out[1], 0xD8806404u);
}

static void srv_note_handle_exhaustion(rl_ctx *c, uint32_t h)
{
    uint32_t out[16];
    const uint32_t enable[] = { 0x00020000u }, subscribe[] = { 0x00090040u, 0xC000u };
    const uint32_t max_slots = 0x8000u;
    ctr_obj **filled = calloc(max_slots, sizeof *filled);
    CHECK(filled);
    ctr_lock();
    ctr_obj **old = ctr_p.handles;
    uint32_t cap = ctr_p.handle_cap;
    for (uint32_t i = 1; i < max_slots; i++)
        filled[i] = i < cap && old[i] ? old[i] : &ctr_p.o;
    ctr_p.handles = filled;
    ctr_p.handle_cap = max_slots;
    ctr_unlock();
    int status = request_running(c, h, enable, 1, out);
    ctr_lock();
    ctr_p.handles = old;
    ctr_p.handle_cap = cap;
    ctr_unlock();
    free(filled);
    CHECK_EQ(status, RL_OK);
    CHECK_EQ(out[0], 0x00020042u);
    CHECK_EQ(out[1], CTR_OUT_OF_HANDLES);
    CHECK_EQ(out[3], 0u);
    CHECK_EQ(request_running(c, h, subscribe, 2, out), RL_OK);
    CHECK_EQ(out[1], 0xD8806404u);
    CHECK(srv_note_enable(c, h));
    CHECK_EQ(request_running(c, h, subscribe, 2, out), RL_OK);
    CHECK_EQ(out[1], CTR_OK);
}

static uint64_t entry_srv_notifications(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    uint32_t a = srv_note_connect(c), b = a ? srv_note_connect(c) : 0;
    if (!b) {
        t_fail(__FILE__, __LINE__, "two registered srv: sessions", 0, 0, 0);
    } else {
        switch (ctr_read32(BUF)) {
        case 0: srv_note_subscriptions(c, a, b); break;
        case 1: srv_note_queue(c, a, b); break;
        case 2: srv_note_subscriber_list(c, a, b); break;
        case 3: srv_note_no_subscriber(c, a); break;
        case 4: srv_note_unsubscribe_missing(c, a); break;
        case 5: srv_note_handle_exhaustion(c, a); break;
        }
    }
    return ctr_p.exiting ? RL_PENDING : (uint64_t)svc(c, 0x03);
}

static void run_srv_notification_probe(uint32_t scenario)
{
    if (!T_FIXTURE(boot()))
        return;
    ctr_write32(BUF, scenario);
    uint32_t code = UINT32_MAX;
    CHECK_EQ(ctr_run_main(TEXT + 8, 0x30, &code), 0);
    CHECK_EQ(code, 0);
}

TEST(srv_subscriptions_are_process_scoped_and_bounded) { run_srv_notification_probe(0); }
TEST(srv_notifications_are_fifo_and_signal_the_shared_semaphore) { run_srv_notification_probe(1); }
TEST(srv_publish_and_get_subscriber_returns_the_delivered_pid) { run_srv_notification_probe(2); }
TEST(srv_publish_to_no_subscriber_succeeds) { run_srv_notification_probe(3); }
TEST(srv_unsubscribing_a_missing_notification_reports_not_found) { run_srv_notification_probe(4); }
TEST(srv_first_enable_is_atomic_if_no_handle_can_be_returned) { run_srv_notification_probe(5); }

static void cam_trim_round_trip(rl_ctx *c, uint32_t a, uint32_t b)
{
    uint32_t out[16];
    uint32_t is_on[] = { 0x000F0040u, 1u };
    const uint32_t both_on[] = { 0x000E0080u, 3u, 1u };
    const uint32_t first_off[] = { 0x000E0080u, 1u, 0u };
    for (unsigned phase = 0; phase < 3; phase++) {
        if (phase) {
            CHECK_EQ(request_running(c, a, phase == 1 ? both_on : first_off, 3, out), RL_OK);
            CHECK_EQ(out[0], 0x000E0040u);
            CHECK_EQ(out[1], CTR_OK);
        }
        for (unsigned port = 1; port <= 2; port++) {
            is_on[1] = port;
            CHECK_EQ(request_running(c, b, is_on, 2, out), RL_OK);
            CHECK_EQ(out[0], 0x000F0080u);
            CHECK_EQ(out[1], CTR_OK);
            CHECK_EQ(out[2], phase && (phase == 1 || port == 2));
        }
    }
}

static void cam_trim_rectangle(rl_ctx *c, uint32_t a, uint32_t b)
{
    uint32_t out[16];
    const uint32_t set[] = { 0x00100140u, 3u, UINT32_C(0xFFFFFFFE), 7u, 119u, 105u };
    const uint32_t center[] = { 0x00120140u, 2u, 101u, 65u, 640u, 480u };
    const uint32_t expected[][4] = { { 0xFFFEu, 7u, 119u, 105u }, { 269u, 207u, 370u, 272u } };
    CHECK_EQ(request_running(c, a, set, 6, out), RL_OK);
    CHECK_EQ(out[0], 0x00100040u);
    CHECK_EQ(out[1], CTR_OK);
    CHECK_EQ(request_running(c, a, center, 6, out), RL_OK);
    CHECK_EQ(out[0], 0x00120040u);
    CHECK_EQ(out[1], CTR_OK);
    for (unsigned port = 1; port <= 2; port++) {
        const uint32_t get[] = { 0x00110040u, port };
        CHECK_EQ(request_running(c, b, get, 2, out), RL_OK);
        CHECK_EQ(out[0], 0x00110140u);
        CHECK_EQ(out[1], CTR_OK);
        for (unsigned i = 0; i < 4; i++)
            CHECK_EQ(out[2 + i], expected[port - 1][i]);
    }
}

static void cam_trim_selectors(rl_ctx *c, uint32_t h)
{
    uint32_t out[16];
    const uint32_t invalid[][6] = {
        { 0x000E0080u, 4u, 1u }, { 0x000F0040u, 3u },
        { 0x00100140u, 4u, 10u, 20u, 30u, 40u }, { 0x00110040u, 0u },
        { 0x00120140u, 4u, 101u, 65u, 640u, 480u },
    };
    const uint32_t length[] = { 3u, 2u, 6u, 2u, 6u };
    const uint32_t reply[] = { 0x000E0040u, 0x000F0080u, 0x00100040u, 0x00110140u, 0x00120040u };
    for (unsigned i = 0; i < sizeof invalid / sizeof invalid[0]; i++) {
        CHECK_EQ(request_running(c, h, invalid[i], length[i], out), RL_OK);
        CHECK_EQ(out[0], reply[i]);
        CHECK_EQ(out[1], 0xE0E053EDu);
    }
    const uint32_t empty[] = { 0x000E0080u, 0u, 1u }, read_first[] = { 0x000F0040u, 1u };
    CHECK_EQ(request_running(c, h, empty, 3, out), RL_OK);
    CHECK_EQ(out[1], CTR_OK);
    CHECK_EQ(request_running(c, h, read_first, 2, out), RL_OK);
    CHECK_EQ(out[1], CTR_OK);
    CHECK_EQ(out[2], 0u);
}

static bool cam_driver_call(rl_ctx *c, uint32_t session, uint32_t header)
{
    uint32_t out[16];
    int status = request_running(c, session, &header, 1, out);
    if (status != RL_OK) {
        t_fail(__FILE__, __LINE__, "camera driver SVC status", status, RL_OK, 1);
        return false;
    }
    if (out[0] != (header | 0x40u) || out[1] != CTR_OK) {
        t_fail(__FILE__, __LINE__, "camera driver IPC reply", out[0], header | 0x40u, 1);
        return false;
    }
    return true;
}

static void cam_driver_reopen(rl_ctx *c, uint32_t a, uint32_t b)
{
    uint32_t out[16];
    const uint32_t trim[] = { 0x000E0080u, 3u, 1u };
    const uint32_t rect[] = { 0x00100140u, 3u, 8u, 12u, 24u, 32u };
    CHECK_EQ(request_running(c, a, trim, 3, out), RL_OK);
    CHECK_EQ(out[1], CTR_OK);
    CHECK_EQ(request_running(c, a, rect, 6, out), RL_OK);
    CHECK_EQ(out[1], CTR_OK);
    CHECK(cam_driver_call(c, a, 0x003A0000u));
    c->r[0] = a;
    CHECK_EQ(svc(c, 0x23), RL_OK);
    CHECK_EQ(c->r[0], CTR_OK);
    uint32_t fresh = service(c, "cam:u");
    CHECK(fresh);
    CHECK(cam_driver_call(c, fresh, 0x00390000u));
    for (uint32_t port = 1; port <= 2; port++) {
        const uint32_t enabled[] = { 0x000F0040u, port };
        const uint32_t bounds[] = { 0x00110040u, port };
        CHECK_EQ(request_running(c, b, enabled, 2, out), RL_OK);
        CHECK_EQ(out[1], CTR_OK);
        CHECK_EQ(out[2], 0u);
        CHECK_EQ(request_running(c, b, bounds, 2, out), RL_OK);
        CHECK_EQ(out[1], CTR_OK);
        for (unsigned i = 2; i <= 5; i++)
            CHECK_EQ(out[i], 0u);
    }
    CHECK(cam_driver_call(c, fresh, 0x003A0000u));
}

static uint64_t entry_cam_trim(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    uint32_t a = service(c, "cam:u"), b = a ? service(c, "cam:u") : 0;
    if (!b) {
        t_fail(__FILE__, __LINE__, "two cam:u sessions", 0, 0, 0);
    } else if (cam_driver_call(c, a, 0x00390000u)) {
        switch (ctr_read32(BUF)) {
        case 5: cam_driver_reopen(c, a, b); break;
        case 0: cam_trim_round_trip(c, a, b); break;
        case 1: cam_trim_rectangle(c, a, b); break;
        case 2: cam_trim_selectors(c, a); break;
        case 3: {
            const uint32_t unresolved[] = { 0x00120140u, 1u, UINT32_C(0xFFFFFFFF), 65u, 640u, 480u };
            if (send_request(c, a, unresolved, 6) != RL_PENDING)
                t_fail(__FILE__, __LINE__, "negative camera dimension stops by name", 0, 0, 0);
            break;
        }
        case 4: {
            const uint32_t capture[] = { 0x00010040u, 1u };
            if (send_request(c, a, capture, 2) != RL_PENDING)
                t_fail(__FILE__, __LINE__, "unsupported camera capture stops by name", 0, 0, 0);
            break;
        }
        }
    }
    return ctr_p.exiting ? RL_PENDING : (uint64_t)svc(c, 0x03);
}

static void run_cam_trim_probe(uint32_t scenario)
{
    if (!T_FIXTURE(boot()))
        return;
    ctr_write32(BUF, scenario);
    uint32_t code = UINT32_MAX;
    CHECK_EQ(ctr_run_main(TEXT + 16, 0x30, &code), 0);
    CHECK_EQ(code, scenario == 3 || scenario == 4 ? RL_EXIT_SOFTWARE : 0u);
}

TEST(cam_trimming_switches_are_independent_per_port) { run_cam_trim_probe(0); }
TEST(cam_trimming_rectangles_preserve_signed_fields_and_center_odd_sizes) { run_cam_trim_probe(1); }
TEST(cam_trimming_validates_set_and_single_port_selectors) { run_cam_trim_probe(2); }
TEST(cam_trimming_does_not_guess_negative_center_dimensions) { run_cam_trim_probe(3); }
TEST(cam_trimming_does_not_open_a_capture_source) { run_cam_trim_probe(4); }
TEST(cam_trimming_reinitialization_resets_both_ports_across_sessions) { run_cam_trim_probe(5); }

static void cam_first_context_setter(uint32_t id, uint32_t value)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    uint32_t cam = service(c, "cam:u"), out[16];
    CHECK(cam != 0);
    const uint32_t init[] = { 0x00390000u }, finish[] = { 0x003A0000u };
    CHECK_EQ(request(c, cam, init, 1, out), RL_OK);
    CHECK_EQ(out[1], CTR_OK);
    uint32_t cmd[] = { id << 16 | 0xC0u, 5u, value, 1u };
    CHECK_EQ(request(c, cam, cmd, 4, out), RL_OK);
    CHECK_EQ(out[0], id << 16 | 0x40u);
    CHECK_EQ(out[1], CTR_OK);
    cmd[1] = 2;
    cmd[2] = 0;
    cmd[3] = 2;
    CHECK_EQ(request(c, cam, cmd, 4, out), RL_OK);
    CHECK_EQ(out[1], CTR_OK);
    cmd[1] = 8;
    CHECK_EQ(request(c, cam, cmd, 4, out), RL_OK);
    CHECK_EQ(out[1], 0xE0E053EDu);
    cmd[1] = 1;
    cmd[3] = 4;
    CHECK_EQ(request(c, cam, cmd, 4, out), RL_OK);
    CHECK_EQ(out[1], 0xE0E053EDu);
    CHECK_EQ(request(c, cam, finish, 1, out), RL_OK);
    CHECK_EQ(out[1], CTR_OK);
}

TEST(cam_startup_sets_the_example_size) { cam_first_context_setter(0x001Fu, 7u); }
TEST(cam_startup_sets_the_example_format) { cam_first_context_setter(0x0025u, 1u); }

static ctr_obj *teardown_watch[4];

static void open_process_resources(rl_ctx *c)
{
    uint32_t cfg = service(c, "cfg:u");
    CHECK(cfg);
    c->r[1] = cfg;
    CHECK_EQ(svc(c, 0x27), RL_OK);
    CHECK_EQ(c->r[0], CTR_OK);
    uint32_t duplicate = c->r[1];
    CHECK(duplicate && duplicate != cfg);
    CHECK_EQ(svc(c, 0x49), RL_OK);
    CHECK_EQ(c->r[0], CTR_OK);
    uint32_t server = c->r[1], client = c->r[2];
    c->r[1] = CTR_CUR_PROCESS;
    CHECK_EQ(svc(c, 0x27), RL_OK);
    CHECK_EQ(c->r[0], CTR_OK);
    uint32_t handles[] = { cfg, server, client, c->r[1] };
    ctr_lock();
    for (unsigned i = 0; i < sizeof handles / sizeof handles[0]; i++) {
        teardown_watch[i] = ctr_handle_get(ctr_self(c), handles[i]);
        if (teardown_watch[i])
            ctr_obj_ref(teardown_watch[i]);
    }
    ctr_unlock();
}

static uint64_t entry_process_resources(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    open_process_resources(c);
    if (ctr_p.exiting)
        return RL_PENDING;
    if (ctr_read32(BUF)) {
        const uint32_t req[] = { 0x00FF0000u };
        return (uint64_t)send_request(c, service(c, "cam:u"), req, 1);
    }
    return (uint64_t)svc(c, 0x03);
}

static void run_process_teardown(unsigned software_stop)
{
    if (!T_FIXTURE(boot()))
        return;
    memset(teardown_watch, 0, sizeof teardown_watch);
    ctr_write32(BUF, software_stop);
    uint32_t code = UINT32_MAX;
    CHECK_EQ(ctr_run_main(TEXT + 24, 0x30, &code), 0);
    CHECK_EQ(code, software_stop ? RL_EXIT_SOFTWARE : 0);
    ctr_lock();
    CHECK_EQ(ctr_p.handle_count, 0u);
    bool ready = teardown_watch[0] && teardown_watch[1] && teardown_watch[2] && teardown_watch[3];
    if (ready) {
        CHECK_EQ(teardown_watch[0]->refs, 1u);
        CHECK_EQ(teardown_watch[1]->refs, 1u);
        CHECK_EQ(teardown_watch[2]->refs, 1u);
        CHECK_EQ(teardown_watch[3]->refs, 2u);
        CHECK(((ctr_guest_session *)teardown_watch[1])->peer == NULL);
        CHECK(((ctr_guest_session *)teardown_watch[2])->peer == NULL);
    }
    for (unsigned i = 0; i < sizeof teardown_watch / sizeof teardown_watch[0]; i++)
        ctr_obj_unref(teardown_watch[i]);
    ctr_unlock();
    CHECK(ready);
}

TEST(process_exit_releases_session_and_handle_references) { run_process_teardown(0); }
TEST(process_exit_releases_session_and_handle_references_at_a_named_stop) { run_process_teardown(1); }

static uint64_t entry_fs_product_missing(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    uint32_t fs = service(c, "fs:USER");
    if (!fs)
        return ctr_p.exiting ? RL_PENDING : (uint64_t)svc(c, 0x03);
    c->r[1] = CTR_CUR_PROCESS;
    if (svc(c, 0x35) != RL_OK || c->r[0] != CTR_OK)
        return ctr_p.exiting ? RL_PENDING : (uint64_t)svc(c, 0x03);
    const uint32_t cmd[] = { 0x082E0040u, c->r[1] };
    int status = send_request(c, fs, cmd, 2);
    return status == RL_OK ? (uint64_t)svc(c, 0x03) : (uint64_t)status;
}

#if !defined(_WIN32)
static void run_fs_product_missing(void)
{
    uint32_t code = UINT32_MAX;
    if (!boot() || ctr_run_main(TEXT + 32, 0x30, &code) != 0)
        _Exit(98);
    _Exit((int)code);
}

TEST(fs_product_identity_names_missing_metadata)
{
    check_stop_report(run_fs_product_missing, "3ds", "NCCH product metadata is unavailable");
}
#endif

TEST(fs_card_slot_is_empty_in_the_launch_profile)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    CHECK(c);
    uint32_t fs = service(c, "fs:USER");
    CHECK(fs != 0);
    uint32_t out[16];
    const uint32_t init[] = { 0x08010002u, 0x20u, 0 };
    CHECK_EQ(request(c, fs, init, 3, out), RL_OK);
    CHECK_EQ(out[1], CTR_OK);
    ctr_write32(ctr_cmdbuf(ctr_self(c)) + 8, UINT32_MAX);
    const uint32_t query[] = { 0x08210000u };
    CHECK_EQ(request(c, fs, query, 1, out), RL_OK);
    CHECK_EQ(out[0], 0x08210080u);
    CHECK_EQ(out[1], CTR_OK);
    CHECK_EQ(out[2], 0u);
}

TEST(apt_reports_old_3ds_as_the_target_platform)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    CHECK(c);
    const char *names[] = { "APT:U", "APT:A", "APT:S" };
    const uint32_t query[] = { 0x01010000u };
    for (unsigned i = 0; i < sizeof names / sizeof names[0]; i++) {
        uint32_t apt = service(c, names[i]);
        CHECK(apt != 0);
        ctr_write32(ctr_cmdbuf(ctr_self(c)) + 8, UINT32_MAX);
        uint32_t out[16];
        CHECK_EQ(request(c, apt, query, 1, out), RL_OK);
        CHECK_EQ(out[0], 0x01010080u);
        CHECK_EQ(out[1], CTR_OK);
        CHECK_EQ(out[2], 0u);
    }
}

TEST(apt_starts_wakes_and_closes_the_application)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    CHECK(c);
    uint32_t apt = service(c, "APT:S");
    CHECK(apt != 0);
    uint32_t out[16];
    uint32_t lock[] = { 0x00010040u, 0 };
    CHECK_EQ(request(c, apt, lock, 2, out), RL_OK);
    CHECK_EQ(out[0], 0x000100C2u);
    CHECK_EQ(out[1], CTR_OK);
    CHECK(ctr_handle_kind(ctr_self(c), out[5], CTR_K_MUTEX) != NULL);
    uint32_t init[] = { 0x00020080u, 0x300, 0 };
    CHECK_EQ(request(c, apt, init, 3, out), RL_OK);
    CHECK_EQ(out[1], CTR_OK);
    ctr_event *notify = ctr_handle_kind(ctr_self(c), out[3], CTR_K_EVENT);
    ctr_event *resume = ctr_handle_kind(ctr_self(c), out[4], CTR_K_EVENT);
    CHECK(notify && resume);
    CHECK(resume && !resume->signaled);
    uint32_t en[] = { 0x00030040u, 0 };
    CHECK_EQ(request(c, apt, en, 2, out), RL_OK);
    CHECK_EQ(out[1], CTR_OK);
    CHECK(resume && resume->signaled);
    receive_buffer(c, 0, BUF, 0x1000);
    uint32_t glance[] = { 0x000E0080u, 0x300, 0x1000 };
    CHECK_EQ(request(c, apt, glance, 3, out), RL_OK);
    CHECK_EQ(out[1], CTR_OK);
    CHECK_EQ(out[2], 0x101u);
    CHECK_EQ(out[3], 1u);
    CHECK_EQ(out[6], 0u);
    CHECK_EQ(out[7] & 0xFu, 0x2u);
    uint32_t recv[] = { 0x000D0080u, 0x300, 0x1000 };
    CHECK_EQ(request(c, apt, recv, 3, out), RL_OK);
    CHECK_EQ(out[0], 0x000D0104u);
    CHECK_EQ(out[3], 1u);
    CHECK_EQ(request(c, apt, recv, 3, out), RL_OK);
    CHECK(out[1] != CTR_OK);
    uint32_t util[] = { 0x004B00C2u, 7, 4, 1, 0x2u | 1u << 10 | 4u << 14, BUF + 0x100u };
    receive_buffer(c, 0, BUF + 0x200u, 1);
    CHECK_EQ(request(c, apt, util, 6, out), RL_OK);
    CHECK_EQ(out[1], CTR_OK);
    CHECK_EQ(out[2], 0u);
    uint32_t n3ds[] = { 0x01020000u };
    CHECK_EQ(request(c, apt, n3ds, 1, out), RL_OK);
    CHECK_EQ(out[1], CTR_OK);
    CHECK_EQ(out[2], 0u);
    uint32_t setlim[] = { 0x004F0080u, 1, 30 };
    CHECK_EQ(request(c, apt, setlim, 3, out), RL_OK);
    CHECK_EQ(out[1], CTR_OK);
    uint32_t getlim[] = { 0x00500040u, 1 };
    CHECK_EQ(request(c, apt, getlim, 2, out), RL_OK);
    CHECK_EQ(out[2], 30u);
    uint32_t prep[] = { 0x00220040u, 1 };
    CHECK_EQ(request(c, apt, prep, 2, out), RL_OK);
    CHECK_EQ(out[1], CTR_OK);
    uint32_t close[] = { 0x00270044u, 0, 0x0u, 0, 0x2u, 0 };
    CHECK_EQ(request(c, apt, close, 6, out), RL_PENDING);
    CHECK(ctr_p.exiting);
    CHECK_EQ(ctr_p.exit_code, 0u);
}

static uint32_t rd(uint32_t a) { return ctr_read32(a); }

static uint16_t rd16(uint32_t a)
{
    uint16_t v = 0;
    ctr_read(a, &v, 2);
    return v;
}

TEST(apt_shares_relifts_own_font_at_its_fixed_address)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    CHECK(c);
    const char *names[] = { "APT:U", "APT:A", "APT:S" };
    uint32_t handle = 0;
    for (unsigned n = 0; n < 3; n++) {
        uint32_t apt = service(c, names[n]);
        CHECK(apt != 0);
        uint32_t get[] = { 0x00440000u }, out[16];
        CHECK_EQ(request(c, apt, get, 1, out), RL_OK);
        CHECK_EQ(out[0], 0x00440082u);
        CHECK_EQ(out[1], CTR_OK);
        CHECK_EQ(out[2], CTR_SHARED_FONT);
        CHECK(out[4] != 0);
        handle = out[4];
    }
    c->r[0] = handle;
    c->r[1] = 0;
    c->r[2] = CTR_PERM_R;
    c->r[3] = CTR_PERM_DONTCARE;
    CHECK_EQ(svc(c, 0x1F), RL_OK);
    CHECK_EQ(c->r[0], CTR_OK);
    c->r[0] = handle;
    c->r[1] = 0;
    c->r[2] = CTR_PERM_R;
    c->r[3] = CTR_PERM_DONTCARE;
    CHECK_EQ(svc(c, 0x1F), RL_OK);
    CHECK_EQ(c->r[0], CTR_INVALID_ADDRESS_STATE);
    uint32_t b = CTR_SHARED_FONT, f = b + 0x80u;
    CHECK_EQ(rd(b), 2u);
    CHECK_EQ(rd(b + 4), 1u);
    CHECK_EQ(rd(b + 8), ctr_sysfont_size);
    char magic[4];
    CHECK(ctr_read(f, magic, 4));
    CHECK(memcmp(magic, "CFNU", 4) == 0);
    CHECK_EQ(rd16(f + 4), 0xFEFFu);
    CHECK_EQ(rd(f + 12), ctr_sysfont_size);
    uint32_t tglp = rd(f + 0x24), cwdh = rd(f + 0x28), cmap = rd(f + 0x2C);
    CHECK(tglp > f && tglp < f + ctr_sysfont_size);
    CHECK(ctr_read(tglp - 8, magic, 4));
    CHECK(memcmp(magic, "TGLP", 4) == 0);
    CHECK(ctr_read(cwdh - 8, magic, 4));
    CHECK(memcmp(magic, "CWDH", 4) == 0);
    uint32_t sheet = rd(tglp + 0x14);
    CHECK_EQ(sheet % 0x80u, 0u);
    CHECK_EQ(ctr_gsp_to_phys(sheet), 0x20000000u + (sheet - CTR_LINEAR_BASE));
    CHECK_EQ(rd16(tglp + 10), 0xBu);
    unsigned maps = 0;
    for (uint32_t m = cmap; m; m = rd(m + 8)) {
        CHECK(ctr_read(m - 8, magic, 4));
        CHECK(memcmp(magic, "CMAP", 4) == 0);
        if (++maps > 8)
            break;
    }
    CHECK_EQ(maps, 3u);
    CHECK_EQ(rd16(cmap), 0x20u);
    CHECK_EQ(rd16(cmap + 2), 0x7Eu);
    CHECK(!ctr_write(f, "X", 1));
}

static uint8_t g_user_font[17408];

TEST(apt_serves_the_users_font_when_the_project_names_one)
{
    if (!T_FIXTURE(ctr_sysfont_size <= sizeof g_user_font))
        return;
    memcpy(g_user_font, ctr_sysfont, ctr_sysfont_size);
    g_user_font[0x14 + 8 + 1] = 33;
    rl_3ds_font font = { g_user_font, ctr_sysfont_size, ctr_sysfont_pointers, ctr_sysfont_pointer_count, 3 };
    static uint8_t block[0x332000];
    ctr_shared_font_use(&font);
    ctr_shared_font_fill(block, CTR_SHARED_FONT);
    CHECK_EQ(block[4], 3u);
    CHECK(memcmp(block + 0x80, "CFNU", 4) == 0);
    CHECK_EQ(block[0x80 + 0x14 + 8 + 1], 33u);
    uint32_t tglp;
    memcpy(&tglp, block + 0x80 + 0x24, 4);
    CHECK(tglp > CTR_SHARED_FONT + 0x80u && tglp < CTR_SHARED_FONT + 0x80u + ctr_sysfont_size);
    CHECK(memcmp(block + (tglp - CTR_SHARED_FONT) - 8, "TGLP", 4) == 0);
    ctr_shared_font_use(NULL);
    ctr_shared_font_fill(block, CTR_SHARED_FONT);
    CHECK_EQ(block[4], 1u);
    CHECK_EQ(block[0x80 + 0x14 + 8 + 1], ctr_sysfont[0x14 + 8 + 1]);
    rl_3ds_font tiny = { g_user_font, 8, NULL, 0, 3 };
    ctr_shared_font_use(&tiny);
    ctr_shared_font_fill(block, CTR_SHARED_FONT);
    CHECK_EQ(block[4], 1u);
    ctr_shared_font_use(NULL);
}

static void check_apt_registration_reply(rl_ctx *c, uint32_t header, uint32_t n, const uint32_t *values)
{
    uint32_t user = service(c, "APT:U"), system = service(c, "APT:S");
    CHECK(user != 0 && system != 0);
    const uint32_t query[] = { header, 0x300u };
    const uint32_t home_ids[] = { 0x100u, 0x101u, 0x103u };
    const uint32_t unknown[] = { 0x00090040u, 0x200u };
    const uint32_t lifecycle[][3] = {
        { 0x00020080u, 0x300u, 0u },
        { 0x00030040u, 0u },
        { 0x00040040u, 0x300u },
    };
    uint32_t out[16];
    for (unsigned phase = 0; phase < 4; phase++) {
        if (phase) {
            uint32_t cmd = lifecycle[phase - 1][0];
            CHECK_EQ(request_running(c, user, lifecycle[phase - 1], phase == 1 ? 3 : 2, out), RL_OK);
            CHECK_EQ(out[0], (cmd & 0xFFFF0000u) | (phase == 1 ? 0x43u : 0x40u));
            CHECK_EQ(out[1], CTR_OK);
        }
        ctr_write32(ctr_cmdbuf(ctr_self(c)) + 8u, UINT32_MAX);
        CHECK_EQ(request_running(c, system, query, n, out), RL_OK);
        CHECK_EQ(out[0], (header & 0xFFFF0000u) | 0x80u);
        CHECK_EQ(out[1], CTR_OK);
        CHECK_EQ(out[2], values[phase]);
        if (header == 0x00090040u) {
            for (unsigned i = 0; i < sizeof home_ids / sizeof home_ids[0]; i++) {
                const uint32_t home[] = { 0x00090040u, home_ids[i] };
                CHECK_EQ(request_running(c, system, home, 2, out), RL_OK);
                CHECK_EQ(out[0], 0x00090080u);
                CHECK_EQ(out[1], CTR_OK);
                CHECK_EQ(out[2], 1u);
            }
            CHECK_EQ(request_running(c, system, unknown, 2, out), RL_OK);
            CHECK_EQ(out[0], 0x00090080u);
            CHECK_EQ(out[1], CTR_OK);
            CHECK_EQ(out[2], 0u);
        }
    }
}

static uint64_t entry_apt_registration(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    uint32_t values[4];
    for (unsigned i = 0; i < 4; i++)
        values[i] = ctr_read32(BUF + 8u + i * 4u);
    check_apt_registration_reply(c, ctr_read32(BUF), ctr_read32(BUF + 4u), values);
    return ctr_p.exiting ? RL_PENDING : (uint64_t)svc(c, 0x03);
}

static void run_apt_registration_probe(uint32_t header, uint32_t n, const uint32_t *values)
{
    if (!T_FIXTURE(boot()))
        return;
    ctr_write32(BUF, header);
    ctr_write32(BUF + 4u, n);
    for (unsigned i = 0; i < 4; i++)
        ctr_write32(BUF + 8u + i * 4u, values[i]);
    uint32_t code = UINT32_MAX;
    CHECK_EQ(ctr_run_main(TEXT + 4, 0x30, &code), 0);
    CHECK_EQ(code, 0);
}

TEST(apt_registration_follows_enable_and_finalize)
{
    const uint32_t values[] = { 0, 0, 1, 0 };
    run_apt_registration_probe(0x00090040u, 2, values);
}

TEST(apt_count_includes_home_menu_and_the_enabled_application)
{
    const uint32_t values[] = { 1, 1, 2, 1 };
    run_apt_registration_probe(0x00080000u, 1, values);
}

TEST(apt_reports_old_3ds_running_modes_across_registration)
{
    const uint32_t values[] = { 3, 3, 1, 0 };
    run_apt_registration_probe(0x01030000u, 1, values);
}

static void apt_finalize_probe(rl_ctx *c)
{
    const uint32_t init[] = { 0x00020080u, 0x300u, 0u }, en[] = { 0x00030040u, 0u };
    const uint32_t fini[] = { 0x00040040u, 0x300u }, man[] = { 0x00050040u, 0u };
    const uint32_t glance[] = { 0x000E0080u, 0x300u, 16u };
    uint32_t h = service(c, "APT:U"), out[16];
    CHECK(h);
    CHECK_EQ(request_running(c, h, init, 3, out), RL_OK);
    CHECK_EQ(out[0], 0x00020043u);
    CHECK_EQ(out[1], CTR_OK);
    const uint32_t notify = out[3], resume = out[4];
    CHECK(notify && resume);
    CHECK_EQ(request_running(c, h, en, 2, out), RL_OK);
    CHECK_EQ(out[1], CTR_OK);
    CHECK_EQ(request_running(c, h, fini, 2, out), RL_OK);
    CHECK_EQ(out[1], CTR_OK);
    switch (ctr_read32(BUF)) {
    case 0: {
        CHECK_EQ(srv_note_poll(c, notify), CTR_TIMEOUT);
        CHECK_EQ(srv_note_poll(c, resume), CTR_OK);
        ctr_event *n = ctr_handle_kind(ctr_self(c), notify, CTR_K_EVENT);
        ctr_event *r = ctr_handle_kind(ctr_self(c), resume, CTR_K_EVENT);
        CHECK(n && r);
        CHECK_EQ(n->o.refs, 1u);
        CHECK_EQ(r->o.refs, 1u);
        c->r[0] = notify;
        CHECK_EQ(svc(c, 0x23), RL_OK);
        CHECK_EQ(c->r[0], CTR_OK);
        c->r[0] = resume;
        CHECK_EQ(svc(c, 0x23), RL_OK);
        CHECK_EQ(c->r[0], CTR_OK);
        break;
    }
    case 1:
        CHECK_EQ(request_running(c, h, init, 3, out), RL_PENDING);
        break;
    case 2:
        receive_buffer(c, 0, BUF + 8u, 16u);
        CHECK_EQ(request_running(c, h, glance, 3, out), RL_PENDING);
        break;
    case 3:
        CHECK_EQ(request_running(c, h, man, 2, out), RL_OK);
        CHECK_EQ(out[0], 0x00050140u);
        CHECK_EQ(out[1], CTR_OK);
        CHECK_EQ(out[2], 2u);
        CHECK_EQ(out[3], 0u);
        CHECK_EQ(out[4], 0x101u);
        CHECK_EQ(out[5], 0x101u);
        break;
    }
}

static uint64_t entry_apt_finalize(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    apt_finalize_probe(c);
    return ctr_p.exiting ? RL_PENDING : (uint64_t)svc(c, 0x03);
}

static void run_apt_finalize_probe(uint32_t scenario, uint32_t expected_exit)
{
    if (!T_FIXTURE(boot()))
        return;
    ctr_write32(BUF, scenario);
    uint32_t code = UINT32_MAX;
    CHECK_EQ(ctr_run_main(TEXT + 12, 0x30, &code), 0);
    CHECK_EQ(code, expected_exit);
}

TEST(apt_finalize_releases_owners_but_keeps_copied_events) { run_apt_finalize_probe(0, 0); }
TEST(apt_finalize_does_not_guess_reinitialize_semantics) { run_apt_finalize_probe(1, RL_EXIT_SOFTWARE); }
TEST(apt_finalize_does_not_deliver_a_stale_wakeup) { run_apt_finalize_probe(2, RL_EXIT_SOFTWARE); }
TEST(apt_finalize_leaves_home_menu_as_active_applet) { run_apt_finalize_probe(3, 0); }

TEST(apt_stops_at_a_home_menu_jump)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    uint32_t apt = service(c, "APT:U");
    CHECK(apt != 0);
    uint32_t jump[] = { 0x002B0000u };
    CHECK_EQ(send_request(c, apt, jump, 1), RL_PENDING);
    CHECK_EQ(ctr_p.exit_code, RL_EXIT_SOFTWARE);
}

TEST(cfg_country_code_table_round_trips_and_rejects_gaps)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    uint32_t cfg = service(c, "cfg:u"), out[16], count = 0;
    CHECK(cfg != 0);
    for (uint32_t id = 0; id <= 0xBB; id++) {
        uint32_t code[] = { 0x00090040u, id };
        CHECK_EQ(request(c, cfg, code, 2, out), RL_OK);
        if (out[1] != CTR_OK) {
            CHECK_EQ(out[0], 0x00090080u);
            CHECK_EQ(out[1], 0xD90103FAu);
            CHECK(id != 1 && id != 49 && id != 186);
            continue;
        }
        CHECK(id != 0 && id != 7 && id != 0xBB);
        CHECK_EQ(out[0], 0x00090080u);
        if (id == 1)
            CHECK_EQ(out[2], 'J' | 'P' << 8);
        if (id == 49)
            CHECK_EQ(out[2], 'U' | 'S' << 8);
        if (id == 186)
            CHECK_EQ(out[2], 'B' | 'M' << 8);
        uint32_t lookup[] = { 0x000A0040u, out[2] };
        CHECK_EQ(request(c, cfg, lookup, 2, out), RL_OK);
        CHECK_EQ(out[0], 0x000A0080u);
        CHECK_EQ(out[1], CTR_OK);
        CHECK_EQ(out[2], id);
        count++;
    }
    CHECK_EQ(count, 133u);
}

TEST(cfg_country_code_id_returns_not_found_and_ff)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    uint32_t cfg = service(c, "cfg:u"), out[16];
    CHECK(cfg != 0);
    const uint32_t inputs[] = { 0x00005A5Au, 0, 0xABCD5355u };
    const uint32_t results[] = { 0xD90103FAu, 0xD90103FAu, 0 };
    const uint32_t ids[] = { 0xFF, 0xFF, 49 };
    for (unsigned i = 0; i < sizeof inputs / sizeof inputs[0]; i++) {
        uint32_t req[] = { 0x000A0040u, inputs[i] };
        CHECK_EQ(request(c, cfg, req, 2, out), RL_OK);
        CHECK_EQ(out[0], 0x000A0080u);
        CHECK_EQ(out[1], results[i]);
        CHECK_EQ(out[2], ids[i]);
    }
}

TEST(cfg_translates_country_info_in_both_directions)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    uint32_t cfg = service(c, "cfg:u"), out[16];
    CHECK(cfg != 0);
    const uint32_t codes[][2] = {
        { 0x6E030000u, 0x6E040000u },
        { 0x6E040000u, 0x6E050000u },
        { 0x6E050000u, 0x6E060000u },
        { 0x6E060000u, 0x6E070000u },
        { 0x6E070000u, 0x6E030000u },
        { 0x31030000u, 0x31030000u },
        { 0x6E030001u, 0x6E030001u },
    };
    for (unsigned i = 0; i < sizeof codes / sizeof codes[0]; i++) {
        for (uint32_t direction = 0; direction <= 1; direction++) {
            uint32_t req[] = { 0x00080080u, codes[i][1u - direction], 0xABCD1200u | direction };
            CHECK_EQ(request(c, cfg, req, 3, out), RL_OK);
            CHECK_EQ(out[0], 0x00080080u);
            CHECK_EQ(out[1], 0u);
            CHECK_EQ(out[2], codes[i][direction]);
        }
    }
    uint32_t req[] = { 0x00080080u, 0x6E030000u, 2 };
    CHECK_EQ(request(c, cfg, req, 3, out), RL_OK);
    CHECK_EQ(out[0], 0x00080080u);
    CHECK_EQ(out[1], 0u);
    CHECK_EQ(out[2], 0x6E030000u);
}

static void cfg_rejects_packet(const uint32_t *req, uint32_t n)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    CHECK(c);
    uint32_t cfg = service(c, "cfg:i"), out[16];
    CHECK(cfg != 0);
    CHECK(ctr_write(BUF, "X", 1));
    CHECK_EQ(request(c, cfg, req, n, out), RL_PENDING);
    CHECK_EQ(ctr_p.exit_code, RL_EXIT_SOFTWARE);
    for (uint32_t i = 0; i < n; i++)
        CHECK_EQ(out[i], req[i]);
    CHECK_EQ(ctr_read32(BUF) & 0xFFu, 'X');
}

TEST(cfg_translate_country_info_rejects_unexpected_translate_word)
{
    const uint32_t req[] = { 0x00080081u, 0x6E030000u, 1, 0xCu };
    cfg_rejects_packet(req, 4);
}

TEST(cfg_country_code_string_rejects_short_packet)
{
    const uint32_t req[] = { 0x00090001u, 0xCu, 49 };
    cfg_rejects_packet(req, 3);
}

TEST(cfg_country_code_id_rejects_unexpected_translate_word)
{
    const uint32_t req[] = { 0x000A0041u, 'U' | 'S' << 8, 0xCu };
    cfg_rejects_packet(req, 3);
}

TEST(cfg_get_config_info_blk2_rejects_short_packet)
{
    const uint32_t req[] = { 0x00010080u, 1, 0x000A0002u, 0x1Cu, BUF };
    cfg_rejects_packet(req, 5);
}

TEST(cfg_get_config_info_system_rejects_extra_normal_word)
{
    const uint32_t req[] = { 0x040100C2u, 1, 0x000A0002u, 0, 0x1Cu, BUF };
    cfg_rejects_packet(req, 6);
}

TEST(cfg_get_config_info_internal_rejects_extra_translate_words)
{
    const uint32_t req[] = { 0x08010084u, 1, 0x000A0002u, 0x1Cu, BUF, 0, 0 };
    cfg_rejects_packet(req, 7);
}

TEST(cfg_block_does_not_write_through_input_mapping)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    CHECK(c);
    uint32_t cfg = service(c, "cfg:u"), out[16];
    CHECK(cfg != 0);
    CHECK(ctr_write(BUF, "X", 1));
    const uint32_t req[] = { 0x00010082u, 1, 0x000A0002u, 0x1Au, BUF };
    CHECK_EQ(request(c, cfg, req, 5, out), RL_OK);
    CHECK_EQ(c->r[0], CTR_OK);
    CHECK_EQ(out[0], 0x00010040u);
    CHECK_EQ(out[1], CTR_INVALID_ADDRESS);
    CHECK_EQ(ctr_read32(BUF) & 0xFFu, 'X');
}

TEST(cfg_answers_the_blocks_libctru_reads)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    uint32_t cfg = service(c, "cfg:i");
    CHECK(cfg != 0);
    uint32_t out[16];
    uint32_t lang[] = { 0x00010082u, 1, 0x000A0002u, 0xCu | 1u << 4, BUF };
    ctr_write32(BUF, 0xFFFFFFFFu);
    CHECK_EQ(request(c, cfg, lang, 5, out), RL_OK);
    CHECK_EQ(out[1], CTR_OK);
    CHECK_EQ(ctr_read32(BUF) & 0xFFu, 1u);
    uint32_t name[] = { 0x00010082u, 0x1C, 0x000A0000u, 0xCu | 0x1Cu << 4, BUF };
    CHECK_EQ(request(c, cfg, name, 5, out), RL_OK);
    CHECK_EQ(ctr_read32(BUF) & 0xFFFFu, 'r');
    uint32_t region[] = { 0x00020000u };
    CHECK_EQ(request(c, cfg, region, 1, out), RL_OK);
    CHECK_EQ(out[2], 1u);
    uint32_t model[] = { 0x00050000u };
    CHECK_EQ(request(c, cfg, model, 1, out), RL_OK);
    CHECK_EQ(out[2], 0u);
    uint32_t odd[] = { 0x00010082u, 4, 0x00990000u, 0xCu | 4u << 4, BUF };
    CHECK_EQ(request(c, cfg, odd, 5, out), RL_PENDING);
    CHECK_EQ(ctr_p.exit_code, RL_EXIT_SOFTWARE);
}

TEST(uds_versioned_session_starts_disconnected_and_releases_the_shared_buffer)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    uint32_t uds = service(c, "nwm::UDS"), out[16], h;
    CHECK(uds != 0);
    CHECK_EQ(ctr_memblock_create(BUF, CTR_PAGE, 0, 3, &h), CTR_OK);
    ctr_memblock *block = ctr_handle_kind(ctr_self(c), h, CTR_K_MEMBLOCK);
    CHECK(block != NULL);
    uint32_t refs = block->o.refs;
    uint32_t init[15] = { 0x001B0302u, CTR_PAGE, [12] = 0x400, [14] = h };
    uint32_t status[] = { 0x000B0000u }, channel[] = { 0x001A0000u }, end[] = { 0x00030000u };
    for (unsigned i = 0; i < 2; i++) {
        CHECK_EQ(request(c, uds, init, 15, out), RL_OK);
        CHECK_EQ(out[0], 0x001B0042u);
        CHECK_EQ(out[1], CTR_OK);
        CHECK_EQ(out[2], 0u);
        CHECK_EQ(block->o.refs, refs + 1);
        uint32_t event = out[3];
        ctr_event *ev = ctr_handle_kind(ctr_self(c), event, CTR_K_EVENT);
        CHECK(ev && !ev->signaled);
        CHECK_EQ(request(c, uds, status, 1, out), RL_OK);
        CHECK_EQ(out[0], 0x000B0340u);
        CHECK_EQ(out[1], CTR_OK);
        CHECK_EQ(out[2], 3u);
        for (unsigned j = 3; j < 14; j++)
            CHECK_EQ(out[j], 0u);
        CHECK_EQ(request(c, uds, channel, 1, out), RL_OK);
        CHECK_EQ(out[0], 0x001A0080u);
        CHECK_EQ(out[1], CTR_OK);
        CHECK_EQ(out[2], 0u);
        CHECK(!ev->signaled);
        if (!i) {
            CHECK_EQ(request(c, uds, end, 1, out), RL_OK);
            CHECK_EQ(out[1], CTR_OK);
        } else {
            CHECK_EQ(ctr_handle_close(uds), CTR_OK);
        }
        CHECK_EQ(block->o.refs, refs);
        CHECK_EQ(ctr_handle_close(event), CTR_OK);
    }
    CHECK_EQ(ctr_handle_close(h), CTR_OK);
}

TEST(sslc_empty_chain_handles_have_session_lifetimes)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    uint32_t ssl = service(c, "ssl:C"), out[16];
    CHECK(ssl != 0);
    uint32_t init[] = { 0x00010002u, 0x20, 0 };
    uint32_t make[] = { 0x00030000u };
    CHECK_EQ(request(c, ssl, init, 3, out), RL_OK);
    CHECK_EQ(out[0], 0x00010040u);
    CHECK_EQ(out[1], CTR_OK);
    CHECK_EQ(request(c, ssl, make, 1, out), RL_OK);
    CHECK_EQ(out[0], 0x00030080u);
    CHECK_EQ(out[1], CTR_OK);
    uint32_t destroy[] = { 0x00040040u, out[2] };
    CHECK_EQ(request(c, ssl, make, 1, out), RL_OK);
    CHECK_EQ(out[1], CTR_OK);
    uint32_t other = out[2];
    CHECK(other != destroy[1]);
    CHECK_EQ(request(c, ssl, destroy, 2, out), RL_OK);
    CHECK_EQ(out[0], 0x00040040u);
    CHECK_EQ(out[1], CTR_OK);
    CHECK_EQ(request(c, ssl, destroy, 2, out), RL_OK);
    CHECK_EQ(out[1], 0xD8A0B836u);
    CHECK_EQ(ctr_handle_close(ssl), CTR_OK);
    ssl = service(c, "ssl:C");
    CHECK(ssl != 0);
    CHECK_EQ(request(c, ssl, init, 3, out), RL_OK);
    CHECK_EQ(out[1], CTR_OK);
    destroy[1] = other;
    CHECK_EQ(request(c, ssl, destroy, 2, out), RL_OK);
    CHECK_EQ(out[1], 0xD8A0B836u);
    uint32_t context[] = { 0x000200C2u, 1, 0, 0, 0xA, 0 };
    CHECK_EQ(request(c, ssl, context, 6, out), RL_PENDING);
}

static void y2r_format_round_trip(rl_ctx *c)
{
    static const uint8_t count[] = { 5, 4, 4, 2 };
    uint32_t i = ctr_read32(BUF);
    uint32_t set = 1u + 2u * i, get = set + 1u;
    uint32_t y2r = service(c, "y2r:u"), out[16];
    CHECK(y2r != 0);
    for (uint32_t n = 0; n < count[i]; n++) {
        uint32_t value = (n + 1u) % count[i];
        const uint32_t write[] = { (set << 16) | 0x40u, value };
        const uint32_t read[] = { get << 16 };
        CHECK_EQ(request_running(c, y2r, write, 2, out), RL_OK);
        CHECK_EQ(out[0], (set << 16) | 0x40u);
        CHECK_EQ(out[1], CTR_OK);
        CHECK_EQ(request_running(c, y2r, read, 1, out), RL_OK);
        CHECK_EQ(out[0], (get << 16) | 0x80u);
        CHECK_EQ(out[1], CTR_OK);
        CHECK_EQ(out[2], value);
    }
}

static uint64_t entry_y2r_format(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    y2r_format_round_trip(c);
    return ctr_p.exiting ? RL_PENDING : (uint64_t)svc(c, 0x03);
}

static void run_y2r_format(uint32_t which)
{
    if (!T_FIXTURE(boot()))
        return;
    ctr_write32(BUF, which);
    uint32_t code = UINT32_MAX;
    CHECK_EQ(ctr_run_main(TEXT + 36, 0x30, &code), 0);
    CHECK_EQ(code, 0);
}

TEST(y2r_format_input_enum_round_trip) { run_y2r_format(0); }
TEST(y2r_format_output_enum_round_trip) { run_y2r_format(1); }
TEST(y2r_format_rotation_enum_round_trip) { run_y2r_format(2); }
TEST(y2r_format_block_alignment_enum_round_trip) { run_y2r_format(3); }

static void y2r_transfer_round_trip(rl_ctx *c)
{
    static const uint32_t sets[] = { 0x001A0040u, 0x001C0040u, 0x00220040u };
    static const uint32_t values[][2] = { { 1024, 24 }, { 9, 16 }, { 0xFF, 0xA5 } };
    static const uint32_t transfers[] = { 0x00100102u, 0x00110102u, 0x00120102u, 0x00130102u, 0x00180102u };
    const uint32_t which = ctr_read32(BUF);
    uint32_t y2r = service(c, "y2r:u"), out[16];
    CHECK(y2r != 0);
    if (which < 3) {
        const uint32_t get[] = { (sets[which] & 0xFFFF0000u) + 0x10000u };
        for (unsigned i = 0; i < 2; i++) {
            const uint32_t set[] = { sets[which], values[which][i] };
            CHECK_EQ(request_running(c, y2r, set, 2, out), RL_OK);
            CHECK_EQ(out[0], set[0]);
            CHECK_EQ(out[1], CTR_OK);
            CHECK_EQ(request_running(c, y2r, get, 1, out), RL_OK);
            CHECK_EQ(out[0], get[0] | 0x80u);
            CHECK_EQ(out[1], CTR_OK);
            CHECK_EQ(out[2], set[1]);
        }
    } else {
        const uint32_t set[] = { transfers[which - 3], BUF + 0x400u, 128, 16, 8, 0, CTR_CUR_PROCESS };
        CHECK_EQ(request_running(c, y2r, set, 7, out), RL_OK);
        CHECK_EQ(out[0], (set[0] & 0xFFFF0000u) | 0x40u);
        CHECK_EQ(out[1], CTR_OK);
    }
}

static uint64_t entry_y2r_transfer(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    y2r_transfer_round_trip(c);
    return ctr_p.exiting ? RL_PENDING : (uint64_t)svc(c, 0x03);
}

static void run_y2r_transfer(uint32_t which)
{
    if (!T_FIXTURE(boot()))
        return;
    ctr_write32(BUF, which);
    uint32_t code = UINT32_MAX;
    CHECK_EQ(ctr_run_main(TEXT + 40, 0x30, &code), 0);
    CHECK_EQ(code, 0);
}

TEST(y2r_transfer_width_register_round_trips) { run_y2r_transfer(0); }
TEST(y2r_transfer_lines_register_round_trips) { run_y2r_transfer(1); }
TEST(y2r_transfer_alpha_register_round_trips) { run_y2r_transfer(2); }
TEST(y2r_transfer_accepts_planar_y_descriptor) { run_y2r_transfer(3); }
TEST(y2r_transfer_accepts_planar_u_descriptor) { run_y2r_transfer(4); }
TEST(y2r_transfer_accepts_planar_v_descriptor) { run_y2r_transfer(5); }
TEST(y2r_transfer_accepts_packed_yuv_descriptor) { run_y2r_transfer(6); }
TEST(y2r_transfer_accepts_rgb_destination_descriptor) { run_y2r_transfer(7); }

static bool y2r_pixel_request(rl_ctx *c, uint32_t service_handle, const uint32_t *cmd, uint32_t words)
{
    uint32_t out[16];
    return request_running(c, service_handle, cmd, words, out) == RL_OK &&
           out[0] == ((cmd[0] & 0xFFFF0000u) | 0x40u) && out[1] == CTR_OK;
}

static uint8_t y2r_oracle_y(unsigned x, unsigned y) { return (uint8_t)(9u + 11u * x + 7u * y); }
static uint8_t y2r_oracle_u(unsigned x, unsigned y) { return (uint8_t)(12u + 3u * x + 5u * y); }
static uint8_t y2r_oracle_v(unsigned x, unsigned y) { return (uint8_t)(200u - 11u * x - 4u * y); }

static uint8_t y2r_oracle_clamp(int component)
{
    return (uint8_t)(component < 0 ? 0 : component > 255 ? 255 : component);
}

static unsigned y2r_oracle_slot(unsigned x, unsigned y, unsigned height, unsigned rotation, unsigned blocks)
{
    unsigned row = y % 8u;
    unsigned tile = x / 8u;
    unsigned remaining = height - (y - row);
    unsigned strip_rows = remaining < 8u ? remaining : 8u;
    unsigned u = x % 8u, v = row;
    if (rotation == 1) {
        u = strip_rows - 1u - row;
        v = x % 8u;
    } else if (rotation == 2) {
        u = 7u - x % 8u;
        v = strip_rows - 1u - row;
        tile = 1u - tile;
    } else if (rotation == 3) {
        u = row;
        v = 7u - x % 8u;
        tile = 1u - tile;
    }
    if (!blocks)
        return y / 8u * 128u + ((rotation & 1u) ? (tile * 8u + v) * strip_rows + u : v * 16u + tile * 8u + u);
    unsigned morton = 0;
    for (unsigned i = 0; i < 3; i++) {
        morton |= ((u >> i) & 1u) << (i * 2u);
        morton |= ((v >> i) & 1u) << (i * 2u + 1u);
    }
    return y / 8u * 128u + tile * 64u + morton;
}

static uint32_t y2r_encoder(unsigned format, uint8_t alpha, uint8_t r, uint8_t g, uint8_t b)
{
    switch (format) {
    case 0: return alpha | (uint32_t)b << 8 | (uint32_t)g << 16 | (uint32_t)r << 24;
    case 1: return b | (uint32_t)g << 8 | (uint32_t)r << 16;
    case 2: return ((uint32_t)r / 8u << 11) | ((uint32_t)g / 8u << 6) | ((uint32_t)b / 8u << 1) | (uint32_t)(alpha >= 128u);
    default: return ((uint32_t)r / 8u << 11) | ((uint32_t)g / 4u << 5) | ((uint32_t)b / 8u);
    }
}

static void y2r_pixel_matrix(rl_ctx *c)
{
    unsigned height = ctr_read32(BUF);
    uint8_t alpha = height % 2u ? 0x7Fu : 0x80u;
    const uint32_t shape[][2] = { { 0x001A0040u, 16u }, { 0x001C0040u, height }, { 0x00220040u, alpha } };
    static const uint32_t coeffs[] = { 0x001E0100u, 0x01000100u, 0x01000100u, 0xFC000100u, 0xFE000800u };
    static const uint8_t sizes[] = { 4, 3, 2, 2 };
    uint32_t svc_y2r = service(c, "y2r:u");
    CHECK(svc_y2r != 0);
    uint8_t planes[3][768], packed[768];
    uint8_t got[2048], expected[2048];
    for (unsigned i = 0; i < sizeof shape / sizeof shape[0]; i++)
        CHECK(y2r_pixel_request(c, svc_y2r, shape[i], 2));
    CHECK(y2r_pixel_request(c, svc_y2r, coeffs, 5));
    for (unsigned input = 0; input < 5; input++) {
        unsigned component_bytes = input == 2 || input == 3 ? 2u : 1u;
        if ((input & 1u) && height % 2u)
            continue;
        unsigned chroma_height = (input & 1u) ? height / 2u : height;
        memset(planes, 0xDF, sizeof planes);
        for (unsigned y = 0; y < height; y++) {
            for (unsigned x = 0; x < 16; x++) {
                unsigned p = 16u * y + x;
                planes[0][component_bytes * p] = y2r_oracle_y(x, y);
                packed[p * 2u] = y2r_oracle_y(x, y);
                packed[p * 2u + 1u] = (x & 1u) ? y2r_oracle_v(x / 2u, y) : y2r_oracle_u(x / 2u, y);
            }
        }
        for (unsigned y = 0; y < chroma_height; y++) {
            for (unsigned x = 0; x < 8; x++) {
                unsigned p = component_bytes * (8u * y + x);
                planes[1][p] = y2r_oracle_u(x, y);
                planes[2][p] = y2r_oracle_v(x, y);
            }
        }
        for (unsigned output = 0; output < 4; output++) {
            for (unsigned rotation = 0; rotation < 4; rotation++) {
                for (unsigned blocks = 0; blocks < 2; blocks++) {
                    if ((height % 8u && blocks) || ((height & 1u) && (rotation & 1u)))
                        continue;
                    uint32_t selectors[][2] = { { 0x00010040u, input }, { 0x00030040u, output },
                                               { 0x00050040u, rotation }, { 0x00070040u, blocks } };
                    for (unsigned i = 0; i < 4; i++)
                        CHECK(y2r_pixel_request(c, svc_y2r, selectors[i], 2));
                    if (input == 4) {
                        for (unsigned at = 0; at < height * 32u; at += 8u)
                            CHECK(ctr_write(BUF + 0x1000u + at / 8u * 11u, packed + at, 8u));
                        uint32_t batch[] = { 0x00130102u, BUF + 0x1000u, height * 32u, 8u, 3u, 0, CTR_CUR_PROCESS };
                        CHECK(y2r_pixel_request(c, svc_y2r, batch, 7));
                    } else {
                        for (unsigned p = 0; p < 3; p++) {
                            unsigned width = component_bytes * (p == 0 ? 16u : 8u);
                            unsigned rows = p == 0 ? height : chroma_height;
                            unsigned unit = component_bytes * (p == 1 ? 2u : 4u);
                            unsigned gap = p + 2u;
                            uint32_t addr = BUF + 0x1000u + p * 0x1000u;
                            for (unsigned at = 0; at < rows * width; at += unit)
                                CHECK(ctr_write(addr + at / unit * (unit + gap), planes[p] + at, unit));
                            uint32_t plane[] = { 0x00100102u + (p << 16), addr, width * rows,
                                                 unit, gap, 0, CTR_CUR_PROCESS };
                            CHECK(y2r_pixel_request(c, svc_y2r, plane, 7));
                        }
                    }
                    unsigned size = sizes[output];
                    unsigned unit = size * 8u;
                    uint32_t dst[] = { 0x00180102u, BUF + 0x4000u, size * height * 16u, unit, 5u, 0, CTR_CUR_PROCESS };
                    const uint32_t start[] = { 0x00260000u };
                    CHECK(y2r_pixel_request(c, svc_y2r, dst, 7));
                    memset(got, 0xA7, sizeof got);
                    CHECK(ctr_write(BUF + 0x4000u, got, sizeof got));
                    CHECK(y2r_pixel_request(c, svc_y2r, start, 1));
                    CHECK(ctr_read(BUF + 0x4000u, got, sizeof got));
                    memset(expected, 0xA7, sizeof expected);
                    for (unsigned y = 0; y < height; y++) {
                        for (unsigned x = 0; x < 16; x++) {
                            int luma = y2r_oracle_y(x, y);
                            int u = y2r_oracle_u(x / 2u, (input & 1u) ? y / 2u : y);
                            int v = y2r_oracle_v(x / 2u, (input & 1u) ? y / 2u : y);
                            uint32_t color = y2r_encoder(output, alpha, y2r_oracle_clamp(luma + v - 32),
                                                        y2r_oracle_clamp(luma - v - u + 64),
                                                        y2r_oracle_clamp(luma + u - 16));
                            unsigned pos = y2r_oracle_slot(x, y, height, rotation, blocks) * size;
                            for (unsigned b = 0; b < size; b++)
                                expected[pos / unit * (unit + 5u) + pos % unit + b] = (uint8_t)(color >> (8u * b));
                        }
                    }
                    CHECK(memcmp(got, expected, sizeof got) == 0);
                }
            }
        }
    }
}

static uint64_t entry_y2r_pixels(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    y2r_pixel_matrix(c);
    return ctr_p.exiting ? RL_PENDING : (uint64_t)svc(c, 0x03);
}

static void run_y2r_pixel_matrix(unsigned height)
{
    if (!T_FIXTURE(boot()))
        return;
    ctr_write32(BUF, height);
    uint32_t code = UINT32_MAX;
    CHECK_EQ(ctr_run_main(TEXT + 44, 0x30, &code), 0);
    CHECK_EQ(code, 0);
}

TEST(y2r_pixel_matrix_from_integer_coefficient_oracle) { run_y2r_pixel_matrix(16); }
TEST(y2r_pixel_matrix_three_full_strips_with_subline_dma_units) { run_y2r_pixel_matrix(24); }
TEST(y2r_pixel_matrix_two_line_linear_tail) { run_y2r_pixel_matrix(18); }
TEST(y2r_pixel_matrix_six_line_linear_tail) { run_y2r_pixel_matrix(22); }
TEST(y2r_pixel_matrix_odd_yuv422_linear_tail) { run_y2r_pixel_matrix(17); }

static void y2r_reply(const uint32_t *out, uint32_t header, uint32_t result, const uint32_t *coefficients)
{
    CHECK_EQ(out[0], header);
    CHECK_EQ(out[1], result);
    if (coefficients)
        for (unsigned i = 0; i < 4; i++)
            CHECK_EQ(out[2 + i], coefficients[i]);
}

TEST(y2r_raw_coefficients_round_trip_across_sessions)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    CHECK(c);
    uint32_t y2r = service(c, "y2r:u"), out[16];
    CHECK(y2r != 0);
    const uint32_t get[] = { 0x001F0000u }, zero[4] = { 0 };
    CHECK_EQ(request(c, y2r, get, 1, out), RL_OK);
    y2r_reply(out, 0x001F0140u, 0, zero);

    const uint32_t set[] = { 0x001E0100u, 0x01807F02u, 0xAB230145u, 0xFFEC819Au, 0x8000F30Du };
    CHECK_EQ(request(c, y2r, set, 5, out), RL_OK);
    y2r_reply(out, 0x001E0040u, 0, NULL);
    c->r[0] = y2r;
    CHECK_EQ(svc(c, 0x23), RL_OK);
    CHECK_EQ(c->r[0], CTR_OK);
    uint32_t reopened = service(c, "y2r:u");
    CHECK(reopened != 0 && reopened != y2r);
    CHECK_EQ(request(c, reopened, get, 1, out), RL_OK);
    y2r_reply(out, 0x001F0140u, 0, set + 1);
    uint8_t raw[16];
    const uint8_t expected[] = {
        0x02, 0x7F, 0x80, 0x01, 0x45, 0x01, 0x23, 0xAB, 0x9A, 0x81, 0xEC, 0xFF, 0x0D, 0xF3, 0x00, 0x80,
    };
    CHECK(ctr_read(ctr_cmdbuf(ctr_self(c)) + 8, raw, sizeof raw));
    CHECK_EQ(memcmp(raw, expected, sizeof raw), 0);
}

TEST(y2r_preset_lookup_is_read_only_and_selection_updates_active_bank)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    CHECK(c);
    uint32_t y2r = service(c, "y2r:u"), out[16];
    CHECK(y2r != 0);
    const uint32_t preset[][4] = {
        { 0x01660100u, 0x005800B6u, 0xE99101C5u, 0xE3A510EEu },
        { 0x01930100u, 0x002F0077u, 0xE6CD01DBu, 0xE2AF0A7Cu },
        { 0x0198012Au, 0x006400D0u, 0xE4220204u, 0xDD6510F2u },
        { 0x01CA012Au, 0x00360088u, 0xE0FC021Cu, 0xDBDF099Cu },
    };
    const uint32_t get[] = { 0x001F0000u }, zero[4] = { 0 };
    const uint32_t *active = zero;
    for (uint32_t i = 0; i < 4; i++) {
        const uint32_t lookup[] = { 0x00210040u, i }, select[] = { 0x00200040u, i };
        CHECK_EQ(request(c, y2r, lookup, 2, out), RL_OK);
        y2r_reply(out, 0x00210140u, 0, preset[i]);
        CHECK_EQ(request(c, y2r, get, 1, out), RL_OK);
        y2r_reply(out, 0x001F0140u, 0, active);
        CHECK_EQ(request(c, y2r, select, 2, out), RL_OK);
        y2r_reply(out, 0x00200040u, 0, NULL);
        CHECK_EQ(request(c, y2r, get, 1, out), RL_OK);
        active = preset[i];
        y2r_reply(out, 0x001F0140u, 0, active);
    }
}

TEST(y2r_invalid_presets_do_not_change_active_coefficients)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    CHECK(c);
    uint32_t y2r = service(c, "y2r:u"), out[16];
    CHECK(y2r != 0);
    const uint32_t set[] = { 0x001E0100u, 1, 2, 3, 4 }, get[] = { 0x001F0000u };
    CHECK_EQ(request(c, y2r, set, 5, out), RL_OK);
    y2r_reply(out, 0x001E0040u, 0, NULL);
    const uint32_t bad_lookup[] = { 4, 0xFFu, 0x100u, 0x80000003u, UINT32_MAX };
    for (unsigned i = 0; i < sizeof bad_lookup / sizeof bad_lookup[0]; i++) {
        const uint32_t lookup[] = { 0x00210040u, bad_lookup[i] };
        ctr_write32(ctr_cmdbuf(ctr_self(c)) + 8, 0xA9BCDEF0u);
        CHECK_EQ(request(c, y2r, lookup, 2, out), RL_OK);
        y2r_reply(out, 0x00210040u, 0xE0E053EDu, NULL);
        CHECK_EQ(out[2], 0xA9BCDEF0u);
        CHECK_EQ(request(c, y2r, get, 1, out), RL_OK);
        y2r_reply(out, 0x001F0140u, 0, set + 1);
    }
    const uint32_t bad_select[] = { 4, 0xFFu };
    for (unsigned i = 0; i < sizeof bad_select / sizeof bad_select[0]; i++) {
        const uint32_t select[] = { 0x00200040u, bad_select[i] };
        CHECK_EQ(request(c, y2r, select, 2, out), RL_OK);
        y2r_reply(out, 0x00200040u, 0xE0E053EDu, NULL);
        CHECK_EQ(request(c, y2r, get, 1, out), RL_OK);
        y2r_reply(out, 0x001F0140u, 0, set + 1);
    }
}

TEST(y2r_standard_setter_stops_on_unsourced_upper_bits)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    CHECK(c);
    uint32_t y2r = service(c, "y2r:u"), out[16];
    CHECK(y2r != 0);
    const uint32_t select[] = { 0x00200040u, 0x100u };
    CHECK_EQ(request(c, y2r, select, 2, out), RL_PENDING);
}

TEST(boss_caller_sessions_report_missing_tasks_without_creating_them)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    uint32_t user = service(c, "boss:U"), out[16];
    CHECK(user != 0);
    uint32_t priv = service(c, "boss:P");
    CHECK(priv != 0);
    uint32_t init[] = { 0x00010082u, 123, 0, 0x20, 0 };
    CHECK_EQ(request(c, user, init, 5, out), RL_OK);
    CHECK_EQ(out[0], 0x00010040u);
    CHECK_EQ(out[1], CTR_OK);
    ctr_write(BUF, "job", 4);
    uint32_t cancel[] = { 0x001E0042u, 4, 0x4A, BUF };
    CHECK_EQ(request(c, user, cancel, 4, out), RL_OK);
    CHECK_EQ(out[0], 0x001E0042u);
    CHECK_EQ(out[1], 0xC8A0F833u);
    CHECK_EQ(out[2], 0x4Au);
    CHECK_EQ(out[3], BUF);
    init[0] = 0x04010082u;
    init[1] = 0;
    CHECK_EQ(request(c, priv, init, 5, out), RL_OK);
    CHECK_EQ(out[0], 0x04010040u);
    CHECK_EQ(out[1], CTR_OK);
    uint32_t state[] = { 0x00200082u, 4, 0, 0x4A, BUF };
    CHECK_EQ(request(c, priv, state, 5, out), RL_OK);
    CHECK_EQ(out[0], 0x00200102u);
    CHECK_EQ(out[1], 0xC8A0F833u);
    CHECK_EQ(out[5], 0x4Au);
    CHECK_EQ(out[6], BUF);
    init[1] = 123;
    CHECK_EQ(request(c, priv, init, 5, out), RL_PENDING);
}

TEST(boss_cleanup_reports_absent_data_and_tasks)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    uint32_t user = service(c, "boss:U"), out[16];
    CHECK(user != 0);
    uint32_t init[] = { 0x00010082u, 0, 0, 0x20, 0 };
    CHECK_EQ(request(c, user, init, 5, out), RL_OK);
    CHECK_EQ(out[1], CTR_OK);
    uint32_t remove[] = { 0x00260040u, 123 };
    CHECK_EQ(request(c, user, remove, 2, out), RL_OK);
    CHECK_EQ(out[0], 0x00260040u);
    CHECK_EQ(out[1], 0xC8A0F843u);
    ctr_write(BUF, "job", 4);
    uint32_t unregister[] = { 0x000C0082u, 4, 0, 0x4A, BUF };
    CHECK_EQ(request(c, user, unregister, 5, out), RL_OK);
    CHECK_EQ(out[0], 0x000C0042u);
    CHECK_EQ(out[1], 0xC8A0F833u);
    CHECK_EQ(out[2], 0x4Au);
    CHECK_EQ(out[3], BUF);
    uint32_t other = service(c, "boss:U");
    CHECK(other != 0);
    CHECK_EQ(request(c, other, remove, 2, out), RL_PENDING);
}

TEST(boss_lookups_return_missing_ids_in_an_empty_store)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    uint32_t user = service(c, "boss:U"), out[16];
    CHECK(user != 0);
    uint32_t init[] = { 0x00010082u, 0, 0, 0x20, 0 };
    CHECK_EQ(request(c, user, init, 5, out), RL_OK);
    CHECK_EQ(out[1], CTR_OK);
    ctr_write(BUF, "job", 4);
    static const struct {
        uint32_t cmd[7], reply, result;
    } cases[] = {
        { { 0x00190042u, 4, 0x4A, BUF }, 0x00190082u, 0xC8A0F833u },
        { { 0x001A0042u, 4, 0x4A, BUF }, 0x001A0082u, 0xC8A0F833u },
        { { 0x001B0042u, 4, 0x4A, BUF }, 0x001B0082u, 0xC8A0F833u },
        { { 0x00210042u, 4, 0x4A, BUF }, 0x00210102u, 0xC8A0F833u },
        { { 0x00220042u, 4, 0x4A, BUF }, 0x00220102u, 0xC8A0F833u },
        { { 0x002300C2u, 4, 1, 7, 0x4A, BUF }, 0x00230082u, 0xC8A0F833u },
        { { 0x00240082u, 4, 7, 0x4A, BUF }, 0x00240082u, 0xC8A0F833u },
        { { 0x00250082u, 4, 7, 0x4A, BUF }, 0x00250042u, 0xC8A0F833u },
        { { 0x00340042u, 4, 0x4A, BUF }, 0x00340082u, 0xC8A0F833u },
        { { 0x002700C2u, 42, 0, 8, 0x8C, BUF + 8 }, 0x00270042u, 0xC8A0F843u },
        { { 0x00280102u, 42, 0, 0, 8, 0x8C, BUF + 8 }, 0x002800C2u, 0xC8A0F843u },
        { { 0x002A0040u, 42 }, 0x002A0080u, 0xC8A0F843u },
        { { 0x002C0040u, 42 }, 0x002C0080u, 0xC8A0F843u },
        { { 0x002D0040u, 42 }, 0x002D00C0u, 0xC8A0F843u },
    };
    ctr_write32(BUF + 8, 0x12345678u);
    ctr_write32(BUF + 12, 0xABCDEF12u);
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        const uint32_t *cmd = cases[i].cmd;
        uint32_t n = ctr_ipc_normal(cmd[0]), x = ctr_ipc_translate(cmd[0]);
        CHECK_EQ(request(c, user, cmd, 1 + n + x, out), RL_OK);
        CHECK_EQ(out[0], cases[i].reply);
        CHECK_EQ(out[1], cases[i].result);
        if (x) {
            uint32_t pos = 1 + ctr_ipc_normal(out[0]);
            CHECK_EQ(out[pos], cmd[n + 1]);
            CHECK_EQ(out[pos + 1], cmd[n + 2]);
        }
        CHECK_EQ(ctr_read32(BUF + 8), 0x12345678u);
        CHECK_EQ(ctr_read32(BUF + 12), 0xABCDEF12u);
    }
}

TEST(soc_nonblocking_flags_belong_to_each_open_socket)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    uint32_t soc = service(c, "soc:U"), out[16], h;
    CHECK(soc != 0);
    CHECK_EQ(ctr_memblock_create(BUF, CTR_PAGE, 0, 3, &h), CTR_OK);
    uint32_t init[] = { 0x00010044u, CTR_PAGE, 0x20, 0, 0, h };
    uint32_t open[] = { 0x000200C2u, 2, 1, 0, 0x20, 0 };
    CHECK_EQ(request(c, soc, init, 6, out), RL_OK);
    CHECK_EQ(out[1], CTR_OK);
    CHECK_EQ(request(c, soc, open, 6, out), RL_OK);
    uint32_t fd = out[2];
    uint32_t get[] = { 0x001300C2u, fd, 3, 0, 0x20, 0 };
    uint32_t set[] = { 0x001300C2u, fd, 4, 4, 0x20, 0 };
    CHECK_EQ(request(c, soc, get, 6, out), RL_OK);
    CHECK_EQ(out[0], 0x00130080u);
    CHECK_EQ(out[1], CTR_OK);
    CHECK_EQ(out[2], 0u);
    CHECK_EQ(request(c, soc, set, 6, out), RL_OK);
    CHECK_EQ(out[0], 0x00130080u);
    CHECK_EQ(out[1], CTR_OK);
    CHECK_EQ(out[2], 0u);
    CHECK_EQ(request(c, soc, open, 6, out), RL_OK);
    get[1] = out[2];
    CHECK_EQ(request(c, soc, get, 6, out), RL_OK);
    CHECK_EQ(out[2], 0u);
    get[1] = fd;
    CHECK_EQ(request(c, soc, get, 6, out), RL_OK);
    CHECK_EQ(out[2], 4u);
    uint32_t close[] = { 0x000B0042u, fd, 0x20, 0 };
    CHECK_EQ(request(c, soc, close, 4, out), RL_OK);
    CHECK_EQ(request(c, soc, get, 6, out), RL_OK);
    CHECK_EQ(out[2], (uint32_t)-8);
    CHECK_EQ(request(c, soc, open, 6, out), RL_OK);
    CHECK_EQ(out[2], fd);
    CHECK_EQ(request(c, soc, get, 6, out), RL_OK);
    CHECK_EQ(out[2], 0u);
    set[3] = 8;
    CHECK_EQ(request(c, soc, set, 6, out), RL_PENDING);
}

TEST(soc_offline_descriptors_close_and_reset_with_the_buffer)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    uint32_t soc = service(c, "soc:U"), out[16], h;
    CHECK(soc != 0);
    CHECK_EQ(ctr_memblock_create(BUF, CTR_PAGE, 0, 3, &h), CTR_OK);
    uint32_t init[] = { 0x00010044u, CTR_PAGE, 0x20, 0, 0, h };
    uint32_t open[] = { 0x000200C2u, 2, 1, 0, 0x20, 0 };
    CHECK_EQ(request(c, soc, init, 6, out), RL_OK);
    CHECK_EQ(out[1], CTR_OK);
    CHECK_EQ(request(c, soc, open, 6, out), RL_OK);
    CHECK_EQ(out[0], 0x00020080u);
    CHECK_EQ(out[1], CTR_OK);
    uint32_t first = out[2];
    CHECK((int32_t)first >= 0);
    open[2] = 2;
    CHECK_EQ(request(c, soc, open, 6, out), RL_OK);
    CHECK_EQ(out[1], CTR_OK);
    CHECK(out[2] != first && (int32_t)out[2] >= 0);
    uint32_t close[] = { 0x000B0042u, out[2], 0x20, 0 };
    uint8_t addr[] = { 8, 2, 0, 80, 192, 0, 2, 1 };
    ctr_write(BUF, addr, sizeof addr);
    uint32_t connect[] = { 0x00060084u, first, 16, 0x20, 0, 0x20002, BUF };
    CHECK_EQ(request(c, soc, connect, 7, out), RL_OK);
    CHECK_EQ(out[0], 0x00060080u);
    CHECK_EQ(out[1], CTR_OK);
    CHECK_EQ(out[2], (uint32_t)-38);
    CHECK_EQ(request(c, soc, close, 4, out), RL_OK);
    CHECK_EQ(out[0], 0x000B0080u);
    CHECK_EQ(out[1], CTR_OK);
    CHECK_EQ(out[2], 0u);
    CHECK_EQ(request(c, soc, close, 4, out), RL_OK);
    CHECK_EQ(out[2], (uint32_t)-8);
    uint32_t shutdown[] = { 0x00190000u };
    CHECK_EQ(request(c, soc, shutdown, 1, out), RL_OK);
    CHECK_EQ(out[1], CTR_OK);
    CHECK_EQ(request(c, soc, init, 6, out), RL_OK);
    CHECK_EQ(out[1], CTR_OK);
    close[1] = first;
    CHECK_EQ(request(c, soc, close, 4, out), RL_OK);
    CHECK_EQ(out[2], (uint32_t)-8);
    open[1] = 23;
    CHECK_EQ(request(c, soc, open, 6, out), RL_PENDING);
}

static uint32_t soc_open_fixture(rl_ctx *c, uint32_t soc, bool stream)
{
    uint32_t out[16], args[] = { 0x000200C2u, 2, stream ? 1u : 2u, 0, 0x20, 0 };
    if (request(c, soc, args, 6, out) != RL_OK || out[0] != 0x00020080u || out[1] || (int32_t)out[2] <= 0)
        return 0;
    return out[2];
}

static bool soc_init_fixture(rl_ctx *c, uint32_t soc)
{
    uint32_t block, out[16];
    if (!soc || ctr_memblock_create(BUF, CTR_PAGE, 0, 3, &block) != CTR_OK)
        return false;
    const uint32_t init[] = { 0x00010044u, CTR_PAGE, 0x20, 0, 0, block };
    return request(c, soc, init, 6, out) == RL_OK && out[1] == CTR_OK && ctr_handle_close(block) == CTR_OK;
}

TEST(soc_nonblocking_guest_connect_reaches_host_loopback)
{
    if (!T_FIXTURE(boot()))
        return;
    const uint32_t loopback = 0x7F000001u;
    rl_net_sock *server = rl_net_tcp_listen(loopback, 0, 1);
    CHECK(server != NULL);
    uint16_t port = 0;
    CHECK(rl_net_local(server, NULL, &port) && port);
    rl_ctx *c = caller();
    uint32_t soc = service(c, "soc:U"), out[16];
    CHECK(soc_init_fixture(c, soc));
    uint32_t fd = soc_open_fixture(c, soc, true);
    CHECK(fd != 0);
    const uint32_t nonblock[] = { 0x001300C2u, fd, 4, 4, 0x20, 0 };
    CHECK_EQ(request(c, soc, nonblock, 6, out), RL_OK);
    CHECK_EQ(out[2], 0u);
    const uint8_t addr[] = { 8, 2, (uint8_t)(port >> 8), (uint8_t)port, 127, 0, 0, 1 };
    CHECK(ctr_write(BUF + CTR_PAGE, addr, sizeof addr));
    const uint32_t connect[] = { 0x00060084u, fd, 8, 0x20, 0, 0x20002, BUF + CTR_PAGE };
    CHECK_EQ(request(c, soc, connect, 7, out), RL_OK);
    CHECK_EQ(out[0], 0x00060080u);
    CHECK_EQ(out[1], CTR_OK);
    CHECK(out[2] == 0 || (int32_t)out[2] == -26);
    const uint8_t events[] = { RL_NET_IN };
    uint8_t got[1];
    CHECK_EQ(rl_net_poll(&server, events, got, 1, 500), 1);
    uint32_t peer_ip = 0;
    uint16_t peer_port = 0;
    rl_net_sock *peer = rl_net_tcp_accept(server, &peer_ip, &peer_port);
    CHECK(peer != NULL && peer_ip == loopback && peer_port != 0);
    receive_buffer(c, 0, BUF + CTR_PAGE + 32, 28);
    const uint32_t getpeer[] = { 0x00180082u, fd, 28, 0x20, 0 };
    CHECK_EQ(request(c, soc, getpeer, 5, out), RL_OK);
    CHECK_EQ(out[1], CTR_OK);
    CHECK_EQ(out[2], 0u);
    uint8_t actual[8];
    CHECK(ctr_read(BUF + CTR_PAGE + 32, actual, sizeof actual));
    CHECK(memcmp(actual, addr, sizeof addr) == 0);
    CHECK_EQ(ctr_handle_close(soc), CTR_OK);
    CHECK_EQ(rl_net_poll(&peer, events, got, 1, 500), 1);
    CHECK_EQ(rl_net_recv(peer, actual, sizeof actual), 0);
    rl_net_close(peer);
    rl_net_close(server);
}

TEST(soc_guest_listens_accepts_and_reports_loopback)
{
    if (!T_FIXTURE(boot()))
        return;
    const uint32_t loopback = 0x7F000001u;
    rl_ctx *c = caller();
    uint32_t soc = service(c, "soc:U"), out[16];
    CHECK(soc_init_fixture(c, soc));
    uint32_t fd = soc_open_fixture(c, soc, true);
    CHECK(fd != 0);
    const uint8_t addr[] = { 8, 2, 0, 0, 127, 0, 0, 1 };
    CHECK(ctr_write(BUF + CTR_PAGE, addr, sizeof addr));
    const uint32_t bind[] = { 0x00050084u, fd, 8, 0x20, 0, 0x20002, BUF + CTR_PAGE };
    CHECK_EQ(request(c, soc, bind, 7, out), RL_OK);
    CHECK_EQ(out[0], 0x00050080u);
    CHECK_EQ(out[1], CTR_OK);
    CHECK_EQ(out[2], 0u);
    receive_buffer(c, 0, BUF + CTR_PAGE + 32, 28);
    const uint32_t name[] = { 0x00170082u, fd, 28, 0x20, 0 };
    CHECK_EQ(request(c, soc, name, 5, out), RL_OK);
    CHECK_EQ(out[1], CTR_OK);
    CHECK_EQ(out[2], 0u);
    uint8_t actual[8];
    CHECK(ctr_read(BUF + CTR_PAGE + 32, actual, sizeof actual));
    CHECK_EQ(actual[0], 8);
    CHECK_EQ(actual[1], 2);
    CHECK(memcmp(actual + 4, addr + 4, 4) == 0);
    uint16_t port = (uint16_t)((uint16_t)actual[2] << 8 | actual[3]);
    CHECK(port != 0);
    const uint32_t listen[] = { 0x00030082u, fd, 1, 0x20, 0 };
    CHECK_EQ(request(c, soc, listen, 5, out), RL_OK);
    CHECK_EQ(out[0], 0x00030080u);
    CHECK_EQ(out[1], CTR_OK);
    CHECK_EQ(out[2], 0u);
    const uint32_t nonblock[] = { 0x001300C2u, fd, 4, 4, 0x20, 0 };
    CHECK_EQ(request(c, soc, nonblock, 6, out), RL_OK);
    CHECK_EQ(out[2], 0u);
    const uint32_t accept[] = { 0x00040082u, fd, 28, 0x20, 0 };
    CHECK_EQ(request(c, soc, accept, 5, out), RL_OK);
    CHECK_EQ(out[1], CTR_OK);
    CHECK_EQ((int32_t)out[2], -6);
    rl_net_sock *client = rl_net_tcp_connect(loopback, loopback, port);
    CHECK(client != NULL);
    const uint8_t events[] = { RL_NET_OUT };
    uint8_t got[1];
    CHECK_EQ(rl_net_poll(&client, events, got, 1, 500), 1);
    CHECK_EQ(rl_net_error(client), 0);
    CHECK_EQ(request(c, soc, accept, 5, out), RL_OK);
    CHECK_EQ(out[1], CTR_OK);
    CHECK((int32_t)out[2] > 0 && out[2] != fd);
    CHECK(ctr_read(BUF + CTR_PAGE + 32, actual, sizeof actual));
    CHECK_EQ(actual[0], 8);
    CHECK_EQ(actual[1], 2);
    CHECK(memcmp(actual + 4, addr + 4, 4) == 0);
    CHECK_EQ(ctr_handle_close(soc), CTR_OK);
    const uint8_t close_events[] = { RL_NET_IN };
    CHECK_EQ(rl_net_poll(&client, close_events, got, 1, 500), 1);
    CHECK_EQ(rl_net_recv(client, actual, sizeof actual), 0);
    rl_net_close(client);
}

TEST(soc_refuses_wildcard_bind)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    uint32_t soc = service(c, "soc:U"), out[16];
    CHECK(soc_init_fixture(c, soc));
    uint32_t fd = soc_open_fixture(c, soc, true);
    CHECK(fd != 0);
    const uint8_t addr[] = { 8, 2, 0, 0, 0, 0, 0, 0 };
    CHECK(ctr_write(BUF + CTR_PAGE, addr, sizeof addr));
    const uint32_t bind[] = { 0x00050084u, fd, 8, 0x20, 0, 0x20002, BUF + CTR_PAGE };
    CHECK_EQ(request(c, soc, bind, 7, out), RL_PENDING);
}

static rl_net_sock *soc_stream_fixture(rl_ctx *c, uint32_t soc, rl_net_sock *server, uint32_t *fd)
{
    uint16_t port = 0;
    if (!soc_init_fixture(c, soc) || !rl_net_local(server, NULL, &port) || !port)
        return NULL;
    *fd = soc_open_fixture(c, soc, true);
    uint32_t out[16];
    const uint32_t nonblock[] = { 0x001300C2u, *fd, 4, 4, 0x20, 0 };
    if (!*fd || request(c, soc, nonblock, 6, out) != RL_OK || out[1] || out[2])
        return NULL;
    const uint8_t addr[] = { 8, 2, (uint8_t)(port >> 8), (uint8_t)port, 127, 0, 0, 1 };
    if (!ctr_write(BUF + CTR_PAGE, addr, sizeof addr))
        return NULL;
    const uint32_t connect[] = { 0x00060084u, *fd, 8, 0x20, 0, 0x20002, BUF + CTR_PAGE };
    if (request(c, soc, connect, 7, out) != RL_OK || out[1] || (out[2] && (int32_t)out[2] != -26))
        return NULL;
    const uint8_t events[] = { RL_NET_IN };
    uint8_t got[1];
    return rl_net_poll(&server, events, got, 1, 500) == 1 ? rl_net_tcp_accept(server, NULL, NULL) : NULL;
}

static int soc_stream_read(rl_ctx *c, uint32_t soc, uint32_t fd, uint32_t len, uint32_t flags, uint32_t *out)
{
    const uint32_t payload = BUF + 2 * CTR_PAGE, addr = BUF + CTR_PAGE;
    bool mapped = len >= 0x2000;
    receive_buffer(c, 0, mapped ? addr : payload, mapped ? 0 : len);
    if (!mapped)
        receive_buffer(c, 1, addr, 0);
    const uint32_t pkt[] = { mapped ? 0x00070104u : 0x00080102u, fd, len, flags, 0, 0x20, 0,
                             len << 4 | 12u, payload };
    return request(c, soc, pkt, mapped ? 9 : 7, out);
}

static int soc_stream_write(rl_ctx *c, uint32_t soc, uint32_t fd, uint32_t len, uint32_t *out)
{
    const uint32_t payload = BUF + 2 * CTR_PAGE, addr = BUF + CTR_PAGE;
    bool mapped = len >= 0x2000;
    const uint32_t bytes = mapped ? len << 4 | 10u : len << 14 | 0x802u;
    const uint32_t pkt[] = { mapped ? 0x00090106u : 0x000A0106u, fd, len, 0, 0, 0x20, 0,
        mapped ? 0x402u : bytes, mapped ? addr : payload, mapped ? bytes : 0x402u, mapped ? payload : addr };
    return request(c, soc, pkt, 11, out);
}

static void soc_stream_io(bool reset, bool backpressure)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_net_sock *server = rl_net_tcp_listen(0x7F000001u, 0, 1);
    CHECK(server != NULL);
    rl_ctx *c = caller();
    uint32_t soc = service(c, "soc:U"), fd = 0, out[16];
    rl_net_sock *peer = soc_stream_fixture(c, soc, server, &fd);
    CHECK(peer != NULL);
    rl_net_close(server);
    const uint8_t expected[] = { 1, 2, 3, 4, 5, 6 };
    uint8_t buffer[0x2000] = {0};
    const uint8_t events[] = { RL_NET_IN };
    uint8_t got[1];
    const uint32_t payload = BUF + 2 * CTR_PAGE;
    if (backpressure) {
        CHECK(ctr_write(payload, buffer, sizeof buffer));
        bool short_write = false, would_block = false;
        for (unsigned i = 0; i < 4096 && !would_block; i++) {
            CHECK_EQ(soc_stream_write(c, soc, fd, sizeof buffer, out), RL_OK);
            CHECK_EQ(out[1], CTR_OK);
            int32_t count = (int32_t)out[2];
            would_block = count == -6;
            CHECK(would_block || (count > 0 && (uint32_t)count <= sizeof buffer));
            short_write |= count > 0 && (uint32_t)count < sizeof buffer;
        }
        CHECK(short_write);
        CHECK(would_block);
    } else {
        CHECK(ctr_write(payload, expected, sizeof expected));
        CHECK_EQ(soc_stream_write(c, soc, fd, sizeof expected, out), RL_OK);
        CHECK_EQ(out[1], CTR_OK);
        CHECK_EQ(out[2], sizeof expected);
        CHECK_EQ(rl_net_poll(&peer, events, got, 1, 500), 1);
        if (!reset) {
            CHECK_EQ(rl_net_recv(peer, buffer, 2), 2);
            CHECK_EQ(rl_net_recv(peer, buffer + 2, 4), 4);
            CHECK(memcmp(buffer, expected, sizeof expected) == 0);
            CHECK_EQ(rl_net_send(peer, expected, 3), 3);
            CHECK_EQ(soc_stream_read(c, soc, fd, 2, 2, out), RL_OK);
            CHECK_EQ(out[2], 2u);
            CHECK(ctr_read(payload, buffer, 2));
            CHECK(memcmp(buffer, expected, 2) == 0);
            CHECK_EQ(soc_stream_read(c, soc, fd, 2, 0, out), RL_OK);
            CHECK_EQ(out[2], 2u);
            CHECK(ctr_read(payload, buffer, 2));
            CHECK(memcmp(buffer, expected, 2) == 0);
            CHECK_EQ(soc_stream_read(c, soc, fd, 8, 4, out), RL_OK);
            CHECK_EQ(out[2], 1u);
            CHECK_EQ(out[3], 1u);
            CHECK(ctr_read(payload, buffer, 1));
            CHECK_EQ(buffer[0], expected[2]);
        }
        rl_net_close(peer);
        peer = NULL;
        int32_t count = -6;
        for (unsigned i = 0; i < 64 && count == -6; i++) {
            CHECK_EQ(soc_stream_read(c, soc, fd, sizeof buffer, 0, out), RL_OK);
            CHECK_EQ(out[1], CTR_OK);
            count = (int32_t)out[2];
        }
        CHECK_EQ(count, reset ? -15 : 0);
    }
    rl_net_close(peer);
    CHECK_EQ(ctr_handle_close(soc), CTR_OK);
}

TEST(soc_stream_peek_short_read_and_eof) { soc_stream_io(false, false); }
TEST(soc_stream_reports_connection_reset) { soc_stream_io(true, false); }
TEST(soc_stream_reports_a_short_send_under_backpressure) { soc_stream_io(false, true); }

static uint32_t soc_bound_udp_fixture(rl_ctx *c, uint32_t soc, uint16_t *port)
{
    uint32_t fd = soc_open_fixture(c, soc, false), out[16];
    const uint32_t address = BUF + CTR_PAGE;
    const uint8_t addr[] = { 8, 2, 0, 0, 127, 0, 0, 1 };
    if (!fd || !ctr_write(address, addr, sizeof addr))
        return 0;
    const uint32_t bind[] = { 0x00050084u, fd, 8, 0x20, 0, 0x20002, address };
    if (request(c, soc, bind, 7, out) != RL_OK || out[1] || out[2])
        return 0;
    receive_buffer(c, 0, address, 28);
    const uint32_t name[] = { 0x00170082u, fd, 28, 0x20, 0 };
    uint8_t got[8];
    if (request(c, soc, name, 5, out) != RL_OK || out[1] || out[2] || !ctr_read(address, got, sizeof got))
        return 0;
    *port = (uint16_t)((uint16_t)got[2] << 8 | got[3]);
    const uint32_t nonblock[] = { 0x001300C2u, fd, 4, 4, 0x20, 0 };
    if (!*port || request(c, soc, nonblock, 6, out) != RL_OK || out[1] || out[2])
        return 0;
    return fd;
}

static void soc_udp_transfer(bool mapped, bool reading)
{
    if (!T_FIXTURE(boot()))
        return;
    const uint32_t loopback = 0x7F000001u, address = BUF + CTR_PAGE, payload = BUF + 2 * CTR_PAGE;
    rl_net_sock *server = rl_net_udp(loopback, 0);
    CHECK(server != NULL);
    uint16_t server_port = 0, guest_port = 0;
    CHECK(rl_net_local(server, NULL, &server_port) && server_port);
    rl_ctx *c = caller();
    uint32_t soc = service(c, "soc:U"), out[16];
    CHECK(soc_init_fixture(c, soc));
    uint32_t fd = soc_bound_udp_fixture(c, soc, &guest_port);
    CHECK(fd != 0);
    uint8_t bytes[0x2000], actual[sizeof bytes];
    const uint32_t len = mapped ? (uint32_t)sizeof bytes : 57u;
    for (uint32_t i = 0; i < len; i++)
        bytes[i] = (uint8_t)(31u * i + 27u);
    const uint8_t addr[] = { 8, 2, (uint8_t)(server_port >> 8), (uint8_t)server_port, 127, 0, 0, 1 };
    if (reading) {
        CHECK_EQ(rl_net_sendto(server, bytes, len, loopback, guest_port), len);
        receive_buffer(c, 0, mapped ? address : payload, mapped ? 28 : len);
        if (!mapped)
            receive_buffer(c, 1, address, 28);
        const uint32_t cmd[] = { mapped ? 0x00070104u : 0x00080102u, fd, len, 0, 28, 0x20, 0,
                                 len << 4 | 12u, payload };
        CHECK_EQ(request(c, soc, cmd, mapped ? 9 : 7, out), RL_OK);
        CHECK_EQ(out[1], CTR_OK);
        CHECK_EQ(out[2], len);
        if (!mapped)
            CHECK_EQ(out[3], len);
        CHECK(ctr_read(payload, actual, len));
        CHECK(memcmp(actual, bytes, len) == 0);
        CHECK(ctr_read(address, actual, sizeof addr));
        CHECK(memcmp(actual, addr, sizeof addr) == 0);
    } else {
        CHECK(ctr_write(address, addr, sizeof addr));
        CHECK(ctr_write(payload, bytes, len));
        const uint32_t dest = 8u << 14 | 1u << 10 | 2u;
        const uint32_t cmd[] = { mapped ? 0x00090106u : 0x000A0106u, fd, len, 0, 8, 0x20, 0,
                                 mapped ? dest : len << 14 | 2u << 10 | 2u, mapped ? address : payload,
                                 mapped ? len << 4 | 10u : dest, mapped ? payload : address };
        CHECK_EQ(request(c, soc, cmd, 11, out), RL_OK);
        CHECK_EQ(out[1], CTR_OK);
        CHECK_EQ(out[2], len);
        const uint8_t events[] = { RL_NET_IN };
        uint8_t got[1];
        CHECK_EQ(rl_net_poll(&server, events, got, 1, 500), 1);
        uint32_t ip = 0;
        uint16_t port = 0;
        CHECK_EQ(rl_net_recvfrom(server, actual, sizeof actual, &ip, &port), len);
        CHECK_EQ(ip, loopback);
        CHECK_EQ(port, guest_port);
        CHECK(memcmp(actual, bytes, len) == 0);
    }
    CHECK_EQ(ctr_handle_close(soc), CTR_OK);
    rl_net_close(server);
}

TEST(soc_loopback_receive_static) { soc_udp_transfer(false, true); }
TEST(soc_loopback_receive_mapped) { soc_udp_transfer(true, true); }
TEST(soc_loopback_send_static) { soc_udp_transfer(false, false); }
TEST(soc_loopback_send_mapped) { soc_udp_transfer(true, false); }

static void soc_unbound_udp_send(bool deny)
{
    if (!T_FIXTURE(boot()))
        return;
    const uint32_t loopback = 0x7F000001u, address = BUF + CTR_PAGE, payload = address + 32;
    rl_net_sock *server = rl_net_udp(loopback, 0);
    CHECK(server != NULL);
    uint16_t port = 0;
    CHECK(rl_net_local(server, NULL, &port) && port);
    rl_ctx *c = caller();
    uint32_t soc = service(c, "soc:U"), out[16];
    CHECK(soc_init_fixture(c, soc));
    uint32_t fd = soc_open_fixture(c, soc, false);
    CHECK(fd != 0);
    const uint32_t nonblock[] = { 0x001300C2u, fd, 4, 4, 0x20, 0 };
    CHECK_EQ(request(c, soc, nonblock, 6, out), RL_OK);
    CHECK_EQ(out[2], 0u);
    const uint8_t addr[] = { 8, 2, (uint8_t)(port >> 8), (uint8_t)port, deny ? 0 : 127, 0, 0, deny ? 0 : 1 };
    CHECK(ctr_write(address, addr, sizeof addr));
    const uint8_t byte = 0xA6;
    CHECK(ctr_write(payload, &byte, 1));
    const uint32_t cmd[] = { 0x000A0106u, fd, 1, 0, 8, 0x20, 0, 0x4802, payload, 0x20402, address };
    int result = request(c, soc, cmd, 11, out);
    const uint8_t events[] = { RL_NET_IN };
    uint8_t got[1];
    if (deny) {
        CHECK_EQ(result, RL_PENDING);
        CHECK_EQ(rl_net_poll(&server, events, got, 1, 0), 0);
    } else {
        CHECK_EQ(result, RL_OK);
        CHECK_EQ(out[1], CTR_OK);
        CHECK_EQ(out[2], 1u);
        CHECK_EQ(rl_net_poll(&server, events, got, 1, 500), 1);
        uint8_t received = 0;
        CHECK_EQ(rl_net_recvfrom(server, &received, 1, NULL, &port), 1);
        CHECK_EQ(received, byte);
        receive_buffer(c, 0, address, 28);
        const uint32_t name[] = { 0x00170082u, fd, 28, 0x20, 0 };
        CHECK_EQ(request(c, soc, name, 5, out), RL_OK);
        CHECK_EQ(out[1], CTR_OK);
        CHECK_EQ(out[2], 0u);
        uint8_t local[8];
        CHECK(ctr_read(address, local, sizeof local));
        const uint8_t expected[] = { 8, 2, (uint8_t)(port >> 8), (uint8_t)port, 127, 0, 0, 1 };
        CHECK(memcmp(local, expected, sizeof expected) == 0);
        CHECK_EQ(ctr_handle_close(soc), CTR_OK);
    }
    rl_net_close(server);
}

TEST(soc_unbound_udp_send_binds_to_loopback) { soc_unbound_udp_send(false); }
TEST(soc_unbound_udp_refuses_wildcard_destination) { soc_unbound_udp_send(true); }

static rl_net_sock *soc_block_peer;

static uint64_t entry_soc_block_competing(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    uint32_t mode = ctr_read32(BUF), soc = ctr_read32(BUF + 4), fd = ctr_read32(BUF + 8);
    if (ctr_read32(BUF + 16) != 0x350CB10Cu)
        return (uint64_t)svc(c, 0x09);
    ctr_write32(BUF + 20, 0xC0A0CA11u);
    if (mode == 2)
        return (uint64_t)svc(c, 0x03);
    if (mode == 1) {
        uint32_t out[16];
        const uint32_t close[] = { 0x000B0042u, fd, 0x20, 0 };
        if (request_running(c, soc, close, 4, out) == RL_OK && out[1] == CTR_OK && out[2] == 0)
            ctr_write32(BUF + 24, 0xC105ED00u);
    } else {
        uint16_t port = (uint16_t)ctr_read32(BUF + 12);
        const uint8_t message[] = { 0x31, 0x72, 0x53, 0x44, 0x05 };
        if (rl_net_sendto(soc_block_peer, message, sizeof message, 0x7F000001u, port) == (long)sizeof message)
            ctr_write32(BUF + 24, 0x57A70200u);
    }
    return (uint64_t)svc(c, 0x09);
}

static uint64_t entry_soc_blocking(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    uint32_t soc = service(c, "soc:U"), out[16];
    if (!soc_init_fixture(c, soc))
        return (uint64_t)svc(c, 0x03);
    uint16_t port = 0;
    uint32_t fd = soc_bound_udp_fixture(c, soc, &port);
    if (!fd)
        return (uint64_t)svc(c, 0x03);
    const uint32_t blocking[] = { 0x001300C2u, fd, 4, 0, 0x20, 0 };
    if (request_running(c, soc, blocking, 6, out) != RL_OK || out[1] || out[2])
        return (uint64_t)svc(c, 0x03);
    ctr_write32(BUF + 4, soc);
    ctr_write32(BUF + 8, fd);
    ctr_write32(BUF + 12, port);
    c->r[0] = 0x38;
    c->r[1] = TEXT + 68;
    c->r[2] = 0;
    c->r[3] = CTR_STACK_TOP - 0x4000u;
    c->r[4] = 0;
    if (svc(c, 0x08) != RL_OK || c->r[0] != CTR_OK)
        return (uint64_t)svc(c, 0x03);
    uint32_t payload = BUF + CTR_PAGE + 64, address = payload + 32;
    receive_buffer(c, 0, payload, 8);
    receive_buffer(c, 1, address, 28);
    ctr_write32(BUF + 16, 0x350CB10Cu);
    const uint32_t recv[] = { 0x00080102u, fd, 8, 0, 28, 0x20, 0 };
    if (request_running(c, soc, recv, 7, out) != RL_OK)
        return RL_PENDING;
    if (out[1] == CTR_OK && out[2] == 5 && out[3] == 5)
        ctr_write32(BUF + 28, 0x5ACCE550u);
    return (uint64_t)svc(c, 0x03);
}

static void soc_wait_on_same_core(uint32_t mode)
{
    if (!T_FIXTURE(boot()))
        return;
    soc_block_peer = rl_net_udp(0x7F000001u, 0);
    CHECK(soc_block_peer != NULL);
    ctr_write32(BUF, mode);
    uint32_t code = UINT32_MAX;
    int result = ctr_run_main(TEXT + 64, 0x30, &code);
    rl_net_close(soc_block_peer);
    soc_block_peer = NULL;
    CHECK_EQ(result, 0);
    CHECK_EQ(ctr_read32(BUF + 16), 0x350CB10Cu);
    CHECK_EQ(ctr_read32(BUF + 20), 0xC0A0CA11u);
    if (mode == 2) {
        CHECK_EQ(code, 0u);
        CHECK_EQ(ctr_read32(BUF + 28), 0u);
    } else if (mode == 1) {
        CHECK_EQ(code, 70u);
        CHECK_EQ(ctr_read32(BUF + 24), 0xC105ED00u);
        CHECK_EQ(ctr_read32(BUF + 28), 0u);
    } else {
        CHECK_EQ(code, 0u);
        CHECK_EQ(ctr_read32(BUF + 24), 0x57A70200u);
        CHECK_EQ(ctr_read32(BUF + 28), 0x5ACCE550u);
        uint8_t bytes[5];
        CHECK(ctr_read(BUF + CTR_PAGE + 64, bytes, sizeof bytes));
        const uint8_t expected[] = { 0x31, 0x72, 0x53, 0x44, 0x05 };
        CHECK(memcmp(bytes, expected, sizeof bytes) == 0);
    }
}

TEST(soc_blocking_receive_yields_to_same_core) { soc_wait_on_same_core(0); }
TEST(soc_blocking_receive_cancels_on_descriptor_close) { soc_wait_on_same_core(1); }
TEST(soc_blocking_receive_cancels_on_process_exit) { soc_wait_on_same_core(2); }

static rl_net_sock *soc_tcp_peer;

static uint64_t entry_soc_tcp_worker(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    uint32_t mode = ctr_read32(BUF), soc = ctr_read32(BUF + 4), fd = ctr_read32(BUF + 8);
    if (ctr_read32(BUF + 16) != 0x5EA7C001u)
        return (uint64_t)svc(c, 0x09);
    ctr_write32(BUF + 20, 0xABCDEF01u);
    if (mode == 3)
        return (uint64_t)svc(c, 0x03);
    if (mode == 2) {
        uint32_t out[16];
        const uint32_t close[] = { 0x000B0042u, fd, 0x20, 0 };
        if (request_running(c, soc, close, 4, out) == RL_OK && out[1] == CTR_OK && out[2] == 0)
            ctr_write32(BUF + 24, 1);
    } else if (mode == 1) {
        const uint32_t ip = 0x7F000001u;
        soc_tcp_peer = rl_net_tcp_connect(ip, ip, (uint16_t)ctr_read32(BUF + 12));
        if (soc_tcp_peer)
            ctr_write32(BUF + 24, 1);
    } else if (mode == 4) {
        uint8_t buf[8192];
        size_t total = 0, required = ctr_read32(BUF + 12);
        const uint8_t events[] = { RL_NET_IN };
        uint8_t got[1];
        while (total < required && rl_net_poll(&soc_tcp_peer, events, got, 1, 100) == 1) {
            long count = rl_net_recv(soc_tcp_peer, buf, sizeof buf);
            if (count <= 0)
                break;
            total += (size_t)count;
        }
        if (total >= required)
            ctr_write32(BUF + 24, 1);
    } else {
        const uint8_t bytes[] = { 0x15, 0x36, 0x89 };
        if (rl_net_send(soc_tcp_peer, bytes, sizeof bytes) == (long)sizeof bytes)
            ctr_write32(BUF + 24, 1);
    }
    return (uint64_t)svc(c, 0x09);
}

static uint64_t entry_soc_tcp_blocking(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    uint32_t mode = ctr_read32(BUF), soc = service(c, "soc:U"), fd = 0, out[16];
    const uint32_t address = BUF + CTR_PAGE;
    if (mode == 1) {
        if (!soc_init_fixture(c, soc))
            return (uint64_t)svc(c, 0x03);
        fd = soc_open_fixture(c, soc, true);
        const uint8_t addr[] = {8, 2, 0, 0, 127, 0, 0, 1};
        const uint32_t bind[] = {0x00050084u, fd, 8, 0x20, 0, 0x20002, address};
        const uint32_t listen[] = {0x00030082u, fd, 4, 0x20, 0};
        const uint32_t name[] = {0x00170082u, fd, 28, 0x20, 0};
        uint8_t native[8];
        if (!fd || !ctr_write(address, addr, sizeof addr) || request_running(c,soc,bind,7,out) || out[1] || out[2] ||
            request_running(c,soc,listen,5,out) || out[1] || out[2])
            return (uint64_t)svc(c, 0x03);
        receive_buffer(c, 0, address, 28);
        if (request_running(c,soc,name,5,out) || out[1] || out[2] || !ctr_read(address,native,sizeof native))
            return (uint64_t)svc(c, 0x03);
        ctr_write32(BUF + 12, (uint32_t)native[2] << 8 | native[3]);
    } else {
        rl_net_sock *server = rl_net_tcp_listen(0x7F000001u, 0, 1);
        if (!server)
            return (uint64_t)svc(c, 0x03);
        soc_tcp_peer = soc_stream_fixture(c, soc, server, &fd);
        rl_net_close(server);
        if (!soc_tcp_peer)
            return (uint64_t)svc(c, 0x03);
        if (mode == 4) {
            const uint8_t fill[8192] = {0};
            uint32_t total = 0;
            if (!ctr_write(BUF + 2 * CTR_PAGE, fill, sizeof fill))
                return (uint64_t)svc(c, 0x03);
            for (unsigned i = 0; i < 4096; i++) {
                if (soc_stream_write(c, soc, fd, sizeof fill, out) || out[1])
                    return (uint64_t)svc(c, 0x03);
                if ((int32_t)out[2] == -6)
                    break;
                if (!(out[2] && out[2] <= sizeof fill))
                    return (uint64_t)svc(c, 0x03);
                total += out[2];
            }
            if ((int32_t)out[2] != -6)
                return (uint64_t)svc(c, 0x03);
            ctr_write32(BUF + 12, total);
        }
        const uint32_t blocking[] = {0x001300C2u, fd, 4, 0, 0x20, 0};
        if (request_running(c,soc,blocking,6,out) || out[1] || out[2])
            return (uint64_t)svc(c, 0x03);
    }
    ctr_write32(BUF + 4, soc);
    ctr_write32(BUF + 8, fd);
    c->r[0] = 0x38;
    c->r[1] = TEXT + 76;
    c->r[2] = 0;
    c->r[3] = CTR_STACK_TOP - 0x4000u;
    c->r[4] = 0;
    if (svc(c, 0x08) != RL_OK || c->r[0] != CTR_OK)
        return (uint64_t)svc(c, 0x03);
    ctr_write32(BUF + 16, 0x5EA7C001u);
    int status;
    if (mode == 1) {
        const uint32_t accept[] = {0x00040082u, fd, 28, 0x20, 0};
        status = request_running(c, soc, accept, 5, out);
    } else if (mode == 4) {
        status = soc_stream_write(c, soc, fd, 8192, out);
    } else {
        status = soc_stream_read(c, soc, fd, 4, 0, out);
    }
    if (status == RL_OK && out[1] == CTR_OK && (int32_t)out[2] > 0)
        ctr_write32(BUF + 28, out[2]);
    return status == RL_OK ? (uint64_t)svc(c, 0x03) : (uint64_t)status;
}

static void soc_tcp_block_case(uint32_t mode)
{
    if (!T_FIXTURE(boot()))
        return;
    ctr_write32(BUF, mode);
    uint32_t code = UINT32_MAX;
    int status = ctr_run_main(TEXT + 72, 0x30, &code);
    rl_net_close(soc_tcp_peer);
    soc_tcp_peer = NULL;
    CHECK_EQ(status, 0);
    CHECK_EQ(ctr_read32(BUF + 16), 0x5EA7C001u);
    CHECK_EQ(ctr_read32(BUF + 20), 0xABCDEF01u);
    if (mode == 2) {
        CHECK_EQ(code, 70u);
        CHECK_EQ(ctr_read32(BUF + 24), 1u);
        CHECK_EQ(ctr_read32(BUF + 28), 0u);
    } else if (mode == 3) {
        CHECK_EQ(code, 0u);
        CHECK_EQ(ctr_read32(BUF + 28), 0u);
    } else {
        CHECK_EQ(code, 0u);
        CHECK_EQ(ctr_read32(BUF + 24), 1u);
        CHECK(ctr_read32(BUF + 28) > 0);
        if (!mode) {
            const uint8_t wanted[] = {0x15, 0x36, 0x89};
            uint8_t got[3];
            CHECK_EQ(ctr_read32(BUF + 28), 3u);
            CHECK(ctr_read(BUF + 2 * CTR_PAGE, got, sizeof got));
            CHECK(memcmp(got, wanted, sizeof got) == 0);
        }
    }
}

TEST(soc_tcp_blocking_recv_yields_to_same_core) { soc_tcp_block_case(0); }
TEST(soc_tcp_blocking_accept_yields_to_same_core) { soc_tcp_block_case(1); }
TEST(soc_tcp_blocking_recv_cancels_on_close) { soc_tcp_block_case(2); }
TEST(soc_tcp_blocking_recv_cancels_on_exit) { soc_tcp_block_case(3); }
TEST(soc_tcp_blocking_send_completes_after_peer_drain) { soc_tcp_block_case(4); }

TEST(soc_tcp_blocking_connect_reaches_host_listener)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_net_sock *server = rl_net_tcp_listen(0x7F000001u, 0, 1);
    CHECK(server != NULL);
    uint16_t port = 0;
    CHECK(rl_net_local(server, NULL, &port) && port);
    rl_ctx *c = caller();
    uint32_t soc = service(c, "soc:U"), out[16];
    CHECK(soc_init_fixture(c, soc));
    uint32_t fd = soc_open_fixture(c, soc, true);
    CHECK(fd != 0);
    const uint8_t addr[] = {8, 2, (uint8_t)(port >> 8), (uint8_t)port, 127, 0, 0, 1};
    CHECK(ctr_write(BUF + CTR_PAGE, addr, sizeof addr));
    const uint32_t connect[] = {0x00060084u, fd, 8, 0x20, 0, 0x20002, BUF + CTR_PAGE};
    CHECK_EQ(request(c, soc, connect, 7, out), RL_OK);
    CHECK_EQ(out[1], CTR_OK);
    CHECK_EQ(out[2], 0u);
    rl_net_sock *peer = rl_net_tcp_accept(server, NULL, NULL);
    CHECK(peer != NULL);
    rl_net_close(peer);
    rl_net_close(server);
    CHECK_EQ(ctr_handle_close(soc), CTR_OK);
}

static void soc_tcp_poll_shutdown(bool shutdown)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_net_sock *server = rl_net_tcp_listen(0x7F000001u, 0, 1);
    CHECK(server != NULL);
    rl_ctx *c = caller();
    uint32_t soc = service(c, "soc:U"), fd = 0, out[16];
    rl_net_sock *peer = soc_stream_fixture(c, soc, server, &fd);
    CHECK(peer != NULL);
    rl_net_close(server);
    const uint8_t data[] = {0x15, 0x36, 0xE9};
    if (shutdown) {
        const uint32_t cmd[] = {0x000C0082u, fd, 1, 0x20, 0};
        CHECK_EQ(request(c, soc, cmd, 5, out), RL_OK);
        CHECK_EQ(out[0], 0x000C0080u);
        CHECK_EQ(out[1], CTR_OK);
        CHECK_EQ(out[2], 0u);
        const uint8_t events[] = {RL_NET_IN};
        uint8_t ready[1], one = 0;
        CHECK_EQ(rl_net_poll(&peer, events, ready, 1, 500), 1);
        CHECK_EQ(rl_net_recv(peer, &one, 1), 0);
        CHECK_EQ(rl_net_send(peer, data, sizeof data), sizeof data);
        CHECK_EQ(soc_stream_read(c, soc, fd, 4, 0, out), RL_OK);
        CHECK_EQ(out[2], sizeof data);
        uint8_t got[3];
        CHECK(ctr_read(BUF + 2 * CTR_PAGE, got, sizeof got));
        CHECK(memcmp(got, data, sizeof data) == 0);
    } else {
        const uint32_t input = BUF + 3 * CTR_PAGE, output = input + 16;
        ctr_write32(input, fd);
        ctr_write32(input + 4, 1);
        ctr_write32(input + 8, 0);
        ctr_write32(output + 12, 0xD15EA5E);
        receive_buffer(c, 0, output, 12);
        uint32_t poll[] = {0x00140084u, 1, 20, 0x20, 0, 12u << 14 | 10u << 10 | 2u, input};
        uint64_t start = rl_clock_ns();
        CHECK_EQ(request(c, soc, poll, 7, out), RL_OK);
        CHECK_EQ(out[1], CTR_OK);
        CHECK_EQ(out[2], 0u);
        CHECK(rl_clock_ns() - start >= 10000000u);
        CHECK_EQ(ctr_read32(output), fd);
        CHECK_EQ(ctr_read32(output + 4), 1u);
        CHECK_EQ(ctr_read32(output + 8), 0u);
        CHECK_EQ(ctr_read32(output + 12), 0xD15EA5Eu);
        CHECK_EQ(rl_net_send(peer, data, sizeof data), sizeof data);
        CHECK_EQ(request(c, soc, poll, 7, out), RL_OK);
        CHECK_EQ(out[1], CTR_OK);
        CHECK_EQ(out[2], 1u);
        CHECK_EQ(ctr_read32(output + 8), 1u);
        ctr_write32(input + 4, 8);
        poll[2] = 0;
        CHECK_EQ(request(c, soc, poll, 7, out), RL_OK);
        CHECK_EQ(out[2], 1u);
        CHECK_EQ(ctr_read32(output + 8), 8u);
    }
    rl_net_close(peer);
    CHECK_EQ(ctr_handle_close(soc), CTR_OK);
}

TEST(soc_tcp_poll_reports_loopback_read_write_and_timeout) { soc_tcp_poll_shutdown(false); }
TEST(soc_tcp_shutdown_write_preserves_receive_half) { soc_tcp_poll_shutdown(true); }

TEST(network_initializers_follow_libctru_buffer_lifetimes)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    uint32_t soc = service(c, "soc:U"), out[16];
    CHECK(soc != 0);
    uint32_t http = service(c, "http:C");
    CHECK(http != 0);
    uint32_t h = 0;
    CHECK_EQ(ctr_memblock_create(BUF, CTR_PAGE, 0, 3, &h), CTR_OK);
    ctr_memblock *block = ctr_handle_kind(ctr_self(c), h, CTR_K_MEMBLOCK);
    CHECK(block != NULL);
    uint32_t refs = block->o.refs;
    uint32_t init[] = { 0x00010044u, CTR_PAGE, 0x20, 0, 0, h };
    uint32_t shutdown[] = { 0x00190000u };
    CHECK_EQ(request(c, soc, init, 6, out), RL_OK);
    CHECK_EQ(out[0], 0x00010040u);
    CHECK_EQ(out[1], CTR_OK);
    CHECK_EQ(block->o.refs, refs + 1);
    CHECK_EQ(request(c, soc, shutdown, 1, out), RL_OK);
    CHECK_EQ(out[0], 0x00190040u);
    CHECK_EQ(out[1], CTR_OK);
    CHECK_EQ(block->o.refs, refs);
    CHECK_EQ(request(c, soc, init, 6, out), RL_OK);
    CHECK_EQ(out[1], CTR_OK);
    CHECK_EQ(ctr_handle_close(soc), CTR_OK);
    CHECK_EQ(block->o.refs, refs);
    CHECK_EQ(request(c, http, init, 6, out), RL_OK);
    CHECK_EQ(out[0], 0x00010040u);
    CHECK_EQ(out[1], 0xD8A0A046u);
    CHECK_EQ(block->o.refs, refs);
    init[1] = init[5] = 0;
    CHECK_EQ(request(c, http, init, 6, out), RL_OK);
    CHECK_EQ(out[1], 0xD8A0A046u);
    CHECK_EQ(ctr_handle_close(h), CTR_OK);
    uint32_t create[] = { 0x00020082u, 0, 0, 0, 0 };
    CHECK_EQ(request(c, http, create, 5, out), RL_PENDING);
}
TEST(ndm_process_owns_locks_and_nested_suspensions)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    uint32_t a = service(c, "ndm:u"), b = service(c, "ndm:u"), out[16];
    CHECK(a && b && a != b);
    const uint32_t steps[][5] = {
        { a, 0x00040002, 0x20, 1 }, { a, 0x00050002, 0x20, 1 },
        { b, 0x00040002, 0x20, 1 }, { a, 0x00050002, 0x20, 1 },
        { a, 0x000D0040, 0, 2, 1 }, { b, 0x000E0040, 0, 3, 0 },
        { a, 0x00060040, 5, 1 }, { a, 0x000D0040, 0, 2, 3 },
        { b, 0x00060040, 6, 1 }, { a, 0x000E0040, 2, 3, 2 },
        { b, 0x000E0040, 1, 3, 1 }, { a, 0x000D0040, 3, 2, 1 },
        { a, 0x00070040, 5, 1 }, { b, 0x000E0040, 2, 3, 1 },
        { b, 0x000D0040, 2, 2, 3 }, { a, 0x00070040, 6, 1 },
        { b, 0x000D0040, 2, 2, 1 }, { a, 0x000E0040, 2, 3, 0 },
        { a, 0x00080040, 0, 1 }, { a, 0x000F0000, 0, 3, 1 },
        { b, 0x00080040, 1, 1 }, { a, 0x000F0000, 0, 3, 2 },
        { a, 0x00090000, 0, 1 }, { b, 0x000F0000, 0, 3, 1 },
        { a, 0x00090000, 0, 1 }, { b, 0x000F0000, 0, 3, 0 },
        { b, 0x00170000, 0, 1 }, { a, 0x000B0000, 0, 2, 0 },
        { a, 0x00010042, 1, 1 }, { b, 0x00030000, 0, 2, 1 },
        { a, 0x00020002, 0x20, 1 }, { b, 0x00030000, 0, 2, 0 },
    };
    for (unsigned i = 0; i < sizeof steps / sizeof steps[0]; i++) {
        const uint32_t *p = steps[i];
        uint32_t packet[] = { p[1], p[2], p[1] == 0x00010042 ? 0x20u : 0u, 0 };
        unsigned n = 1 + ((p[1] >> 6) & 63) + (p[1] & 63);
        CHECK_EQ(request(c, p[0], packet, n, out), RL_OK);
        CHECK_EQ(out[0], (p[1] & 0xFFFF0000u) | (p[3] << 6));
        CHECK_EQ(out[1], CTR_OK);
        if (p[3] >= 2)
            CHECK_EQ(out[2], p[4]);
        if (p[3] == 3)
            CHECK_EQ(out[3], p[4]);
    }
    uint32_t bad[] = { 0x000D0040, 4 };
    CHECK_EQ(request(c, a, bad, 2, out), RL_PENDING);
}

TEST(ndm_local_mode_and_settings_round_trip_across_sessions)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    uint32_t a = service(c, "ndm:u"), b = service(c, "ndm:u"), out[16];
    CHECK(a && b);
    uint32_t enter[] = { 0x00010042u, 2, 0x20, 0 };
    uint32_t leave[] = { 0x00020002u, 0x20, 0 };
    uint32_t mode[] = { 0x00030000u };
    CHECK_EQ(request(c, a, enter, 4, out), RL_OK);
    CHECK_EQ(out[1], CTR_OK);
    CHECK_EQ(request(c, b, mode, 1, out), RL_OK);
    CHECK_EQ(out[2], 2u);
    CHECK_EQ(request(c, a, leave, 3, out), RL_OK);
    CHECK_EQ(out[1], CTR_OK);
    CHECK_EQ(request(c, b, mode, 1, out), RL_OK);
    CHECK_EQ(out[2], 0u);
    uint32_t sets[][2] = { { 0x00100040u, 77 }, { 0x00120040u, 13 }, { 0x00140040u, 5 } };
    uint32_t gets[] = { 0x00110000u, 0x00130000u, 0x00160000u };
    const uint32_t initial[] = { 30, 10, 9 };
    for (unsigned i = 0; i < 3; i++) {
        CHECK_EQ(request(c, a, &gets[i], 1, out), RL_OK);
        CHECK_EQ(out[0], gets[i] | 0x80u);
        CHECK_EQ(out[1], CTR_OK);
        CHECK_EQ(out[2], initial[i]);
    }
    for (unsigned i = 0; i < 3; i++) {
        CHECK_EQ(request(c, a, sets[i], 2, out), RL_OK);
        CHECK_EQ(out[1], CTR_OK);
    }
    for (unsigned i = 0; i < 3; i++) {
        CHECK_EQ(request(c, b, &gets[i], 1, out), RL_OK);
        CHECK_EQ(out[0], gets[i] | 0x80u);
        CHECK_EQ(out[1], CTR_OK);
        CHECK_EQ(out[2], sets[i][1]);
    }
    uint32_t reset[] = { 0x00150000u };
    CHECK_EQ(request(c, b, reset, 1, out), RL_OK);
    CHECK_EQ(out[1], CTR_OK);
    CHECK_EQ(request(c, a, &gets[2], 1, out), RL_OK);
    CHECK_EQ(out[2], initial[2]);
    uint32_t unknown[] = { 0x000C0000u };
    CHECK_EQ(request(c, a, unknown, 1, out), RL_PENDING);
}

TEST(ptm_ndm_and_ac_describe_a_charged_offline_console)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    uint32_t out[16];
    uint32_t ptm = service(c, "ptm:u");
    CHECK(ptm != 0);
    uint32_t level[] = { 0x00070000u };
    CHECK_EQ(request(c, ptm, level, 1, out), RL_OK);
    CHECK_EQ(out[1], CTR_OK);
    CHECK_EQ(out[2], 5u);
    uint32_t adapter[] = { 0x00050000u };
    CHECK_EQ(request(c, ptm, adapter, 1, out), RL_OK);
    CHECK_EQ(out[2], 1u);
    uint32_t sysm = service(c, "ptm:sysm");
    uint32_t cpu[] = { 0x08180040u, 3 };
    CHECK_EQ(request(c, sysm, cpu, 2, out), RL_OK);
    CHECK_EQ(out[1], CTR_OK);
    uint32_t ndm = service(c, "ndm:u");
    uint32_t enter[] = { 0x00010042u, 2, 0x20u, 0 };
    CHECK_EQ(request(c, ndm, enter, 4, out), RL_OK);
    CHECK_EQ(out[1], CTR_OK);
    uint32_t ac = service(c, "ac:i");
    CHECK(ac != 0);
    uint32_t wifi[] = { 0x000D0000u };
    CHECK_EQ(request(c, ac, wifi, 1, out), RL_OK);
    CHECK_EQ(out[1], CTR_OK);
    CHECK_EQ(out[2], 0u);
}

TEST(hid_shared_memory_carries_the_pad_touch_and_events)
{
    if (!T_FIXTURE(boot()))
        return;
    ctr_hid_set_clock(false);
    rl_ctx *c = caller();
    uint32_t hid = service(c, "hid:USER");
    CHECK(hid != 0);
    uint32_t out[16];
    uint32_t get[] = { 0x000A0000u };
    CHECK_EQ(request(c, hid, get, 1, out), RL_OK);
    CHECK_EQ(out[1], CTR_OK);
    CHECK_EQ(out[0], 0x000A0047u);
    uint32_t mem = out[3], pad0 = out[4];
    c->r[0] = mem;
    c->r[1] = 0x10000000u;
    c->r[2] = CTR_PERM_R;
    c->r[3] = CTR_PERM_DONTCARE;
    CHECK_EQ(svc(c, 0x1F), RL_OK);
    CHECK_EQ(c->r[0], CTR_OK);
    ctr_event *ev = ctr_handle_kind(ctr_self(c), pad0, CTR_K_EVENT);
    CHECK(ev != NULL);
    if (ev)
        ev->signaled = false;
    ctr_hid_input in = { .keys = CTR_KEY_A | CTR_KEY_CPAD_RIGHT, .circle_x = 100, .circle_y = -3, .touch = true, .touch_x = 160, .touch_y = 120 };
    ctr_lock();
    ctr_hid_sample(&in);
    ctr_unlock();
    CHECK(ev && ev->signaled);
    uint32_t i = ctr_read32(0x10000000u + 0x10u);
    CHECK(i < 8);
    CHECK_EQ(ctr_read32(0x10000000u + 0x28u + 0x10u * i), CTR_KEY_A | CTR_KEY_CPAD_RIGHT);
    CHECK_EQ(ctr_read32(0x10000000u + 0x28u + 0x10u * i + 4u), CTR_KEY_A | CTR_KEY_CPAD_RIGHT);
    CHECK_EQ(ctr_read32(0x10000000u + 0x28u + 0x10u * i + 0xCu), 0xFFFD0064u);
    uint64_t t0 = ctr_read32(0x10000000u) | (uint64_t)ctr_read32(0x10000004u) << 32;
    uint64_t t1 = ctr_read32(0x10000008u) | (uint64_t)ctr_read32(0x1000000Cu) << 32;
    CHECK(t0 != t1);
    uint32_t ti = ctr_read32(0x10000000u + 0xA8u + 0x10u);
    CHECK_EQ(ctr_read32(0x10000000u + 0xC8u + 8u * ti), 120u << 16 | 160u);
    CHECK_EQ(ctr_read32(0x10000000u + 0xC8u + 8u * ti + 4u), 1u);
    ctr_hid_input none = { 0 };
    ctr_lock();
    ctr_hid_sample(&none);
    ctr_unlock();
    i = ctr_read32(0x10000000u + 0x10u);
    CHECK_EQ(ctr_read32(0x10000000u + 0x28u + 0x10u * i + 8u), CTR_KEY_A | CTR_KEY_CPAD_RIGHT);
    uint32_t vol[] = { 0x00170000u };
    CHECK_EQ(request(c, hid, vol, 1, out), RL_OK);
    CHECK_EQ(out[2], 0x3Fu);
}

TEST(hid_reads_the_scripted_pad)
{
    if (!T_FIXTURE(boot()))
        return;
    CHECK(rl_ports_set_script("2+4:p1.start,2+4:p1.circle_y=1,3:touch.press"));
    rl_ports_script_frame(1);
    ctr_hid_input a = ctr_hid_poll();
    CHECK_EQ(a.keys, 0u);
    rl_ports_script_frame(3);
    ctr_hid_input b = ctr_hid_poll();
    CHECK_EQ(b.keys, CTR_KEY_START | CTR_KEY_CPAD_UP);
    CHECK_EQ(b.circle_y, 156);
    CHECK(b.touch);
    rl_ports_set_script("");
}

#define HID_AT 0x10000000u

/** @brief hid:USER's shared memory mapped at HID_AT, with the HID clock off. */
static bool hid_mapped(rl_ctx *c)
{
    ctr_hid_set_clock(false);
    uint32_t hid = service(c, "hid:USER");
    uint32_t out[16];
    uint32_t get[] = { 0x000A0000u };
    if (!hid || request(c, hid, get, 1, out) != RL_OK || out[1] != CTR_OK)
        return false;
    c->r[0] = out[3];
    c->r[1] = HID_AT;
    c->r[2] = CTR_PERM_R;
    c->r[3] = CTR_PERM_DONTCARE;
    return svc(c, 0x1F) == RL_OK && c->r[0] == CTR_OK;
}

static void hid_step(void)
{
    ctr_hid_input in = ctr_hid_poll();
    ctr_lock();
    ctr_hid_sample(&in);
    ctr_unlock();
}

TEST(hid_touch_ring_carries_the_pen_on_the_bottom_screen)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    CHECK(hid_mapped(c));
    ctr_hid_pen((rl_screens_pen){ .active = true, .down = true, .x = 100, .y = 50 });
    hid_step();
    uint32_t ti = ctr_read32(HID_AT + 0xA8u + 0x10u);
    CHECK(ti < 8);
    CHECK_EQ(ctr_read32(HID_AT + 0xC8u + 8u * ti), 50u << 16 | 100u);
    CHECK_EQ(ctr_read32(HID_AT + 0xC8u + 8u * ti + 4u), 1u);
    CHECK_EQ(ctr_read32(HID_AT + 0xA8u + 0x18u), 853u << 16 | 1280u);
    CHECK_EQ(ctr_read32(HID_AT + 0xA8u + 0x1Cu), 1u);
    ctr_hid_pen((rl_screens_pen){ .active = true, .down = true, .x = 319, .y = 239 });
    hid_step();
    ti = ctr_read32(HID_AT + 0xA8u + 0x10u);
    CHECK_EQ(ctr_read32(HID_AT + 0xC8u + 8u * ti), 239u << 16 | 319u);
    CHECK_EQ(ctr_read32(HID_AT + 0xA8u + 0x18u), 4078u << 16 | 4083u);
    ctr_hid_pen((rl_screens_pen){ 0 });
    hid_step();
    ti = ctr_read32(HID_AT + 0xA8u + 0x10u);
    CHECK_EQ(ctr_read32(HID_AT + 0xC8u + 8u * ti), 0u);
    CHECK_EQ(ctr_read32(HID_AT + 0xC8u + 8u * ti + 4u), 0u);
    CHECK_EQ(ctr_read32(HID_AT + 0xA8u + 0x18u), 0u);
    CHECK_EQ(ctr_read32(HID_AT + 0xA8u + 0x1Cu), 0u);
}

TEST(hid_pen_on_the_top_screen_holds_the_touch_port_off)
{
    if (!T_FIXTURE(boot()))
        return;
    CHECK(rl_ports_set_script("1+4:touch.press,1+4:touch.x=0.5,1+4:touch.y=0.25"));
    rl_ports_script_frame(2);
    ctr_hid_pen((rl_screens_pen){ .active = true });
    CHECK(!ctr_hid_poll().touch);
    ctr_hid_pen((rl_screens_pen){ 0 });
    ctr_hid_input in = ctr_hid_poll();
    CHECK(in.touch);
    CHECK_EQ(in.touch_x, 160u);
    CHECK_EQ(in.touch_y, 60u);
    ctr_hid_pen((rl_screens_pen){ .active = true, .down = true, .x = 7, .y = 9 });
    in = ctr_hid_poll();
    CHECK(in.touch);
    CHECK_EQ(in.touch_x, 7u);
    CHECK_EQ(in.touch_y, 9u);
    ctr_hid_pen((rl_screens_pen){ 0 });
    rl_ports_set_script("");
}

/** @brief Puts text at addr and returns the static buffer descriptor of index for its bytes and the terminator. */
static uint32_t text_at(uint32_t addr, const char *text, uint32_t index)
{
    uint32_t n = (uint32_t)strlen(text) + 1u;
    ctr_write(addr, text, n);
    return 0x2u | index << 10 | n << 14;
}

static uint32_t sdmc_archive(rl_ctx *c, uint32_t fs, uint32_t id, uint32_t *hi)
{
    uint32_t out[16];
    uint32_t open[] = { 0x080C00C2u, id, 1, 1, 0x2u | 1u << 14, BUF + 0x800u };
    ctr_write32(BUF + 0x800u, 0);
    if (request(c, fs, open, 6, out) != RL_OK || out[1] != CTR_OK)
        return 0;
    *hi = out[3];
    return out[2];
}

static uint32_t open_file(rl_ctx *c, uint32_t fs, uint32_t lo, uint32_t hi, const char *path, uint32_t flags, uint32_t *res)
{
    uint32_t out[16];
    uint32_t d = text_at(BUF + 0x900u, path, 0);
    uint32_t open[] = { 0x080201C2u, 0, lo, hi, 3, (uint32_t)strlen(path) + 1u, flags, 0, d, BUF + 0x900u };
    request(c, fs, open, 10, out);
    *res = out[1];
    return out[1] == CTR_OK ? out[3] : 0;
}

static uint32_t write_text(rl_ctx *c, uint32_t file, const char *text)
{
    uint32_t out[16], n = (uint32_t)strlen(text);
    ctr_write(BUF + 0x1000u, text, n);
    uint32_t w[] = { 0x08030102u, 0, 0, n, 0, 0xAu | n << 4, BUF + 0x1000u };
    request(c, file, w, 7, out);
    uint32_t close[] = { 0x08080000u };
    request(c, file, close, 1, out);
    return out[1];
}

static bool host_text(const char *path, char *out, size_t size)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return false;
    size_t n = fread(out, 1, size - 1, f);
    out[n] = 0;
    fclose(f);
    return true;
}

static uint32_t fs_view_open_romfs(rl_ctx *c)
{
    uint32_t fs = service(c, "fs:USER");
    uint32_t out[16];
    const uint32_t init[] = { 0x08010002u, 0x20u, 0 };
    if (!fs || request_running(c, fs, init, 3, out) != RL_OK || out[1] != CTR_OK)
        return 0;
    uint8_t zero[12] = {0};
    ctr_write32(BUF + 0x800u, 0);
    ctr_write(BUF + 0xA00u, zero, sizeof zero);
    const uint32_t cmd[] = { 0x08030204u, 0, 3, 1, 1, 2, 12, 1, 0,
        0x2u | 2u << 10 | 1u << 14, BUF + 0x800u, 0x2u | 12u << 14, BUF + 0xA00u };
    if (request_running(c, fs, cmd, 13, out) != RL_OK || out[1] != CTR_OK)
        return 0;
    return out[3];
}

static void exercise_fs_view(rl_ctx *c)
{
    uint32_t original = fs_view_open_romfs(c);
    CHECK(original);
    unsigned mode = ctr_read32(BUF);
    uint32_t out[16];
    const uint32_t set_priority[] = { 0x080A0040u, 0x1234u }, get_priority[] = { 0x080B0000u };
    const uint32_t sub[] = { 0x08010100u, 2u, 0u, 4u, 0u }, link[] = { 0x080C0000u };
    const uint32_t size[] = { 0x08040000u }, close[] = { 0x08080000u };
    CHECK_EQ(request_running(c, original, set_priority, 2, out), RL_OK);
    CHECK_EQ(out[1], CTR_OK);
    bool clone = mode == 1;
    CHECK_EQ(request_running(c, original, clone ? link : sub, clone ? 1 : 5, out), RL_OK);
    CHECK_EQ(out[0], clone ? 0x080C0042u : 0x08010042u);
    CHECK_EQ(out[1], CTR_OK);
    CHECK_EQ(out[2], 0x10u);
    uint32_t view = out[3];
    CHECK(view && view != original);
    CHECK_EQ(request_running(c, view, size, 1, out), RL_OK);
    CHECK_EQ(out[1], CTR_OK);
    CHECK_EQ(out[2], clone ? 10u : 4u);
    CHECK_EQ(out[3], 0u);
    CHECK_EQ(request_running(c, view, get_priority, 1, out), RL_OK);
    CHECK_EQ(out[2], 0x1234u);
    if (mode == 2) {
        const uint32_t negative[] = { 0x08010100u, UINT32_MAX, UINT32_MAX, 1u, 0u };
        const uint32_t beyond[] = { 0x08010100u, 8u, 0u, 3u, 0u };
        CHECK_EQ(request_running(c, original, negative, 5, out), RL_OK);
        CHECK_EQ(out[1], 0xE0E046C1u);
        CHECK_EQ(request_running(c, original, beyond, 5, out), RL_OK);
        CHECK_EQ(out[1], 0xE0E046C1u);
        CHECK_EQ(request_running(c, view, sub, 5, out), RL_OK);
        CHECK_EQ(out[1], 0xE0C046F8u);
        return;
    }
    uint32_t bytes = clone ? 5u : 4u;
    uint32_t read[] = { 0x080200C2u, 0u, 0u, bytes, 0xCu | bytes << 4, BUF + 0x1000u };
    CHECK_EQ(request_running(c, view, read, 6, out), RL_OK);
    CHECK_EQ(out[1], CTR_OK);
    CHECK_EQ(out[2], bytes);
    char text[5] = {0};
    CHECK(ctr_read(BUF + 0x1000u, text, bytes));
    CHECK(memcmp(text, clone ? "01234" : "2345", bytes) == 0);
    CHECK_EQ(request_running(c, view, close, 1, out), RL_OK);
    CHECK_EQ(out[1], CTR_OK);
    CHECK_EQ(request_running(c, original, size, 1, out), RL_OK);
    CHECK_EQ(out[1], CTR_OK);
    CHECK_EQ(out[2], 10u);
}

static uint64_t entry_fs_open_views(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    exercise_fs_view(c);
    return ctr_p.exiting ? RL_PENDING : (uint64_t)svc(c, 0x03);
}

static void run_fs_view(unsigned mode)
{
    char dir[512], path[600];
    if (!T_FIXTURE(t_fixture_mkdtemp(dir, sizeof dir, "rl_3ds_file_view_XXXXXX")) || !T_FIXTURE(boot()))
        return;
    snprintf(path, sizeof path, "%s/romfs.bin", dir);
    FILE *f = fopen(path, "wb");
    CHECK(f);
    size_t wrote = fwrite("0123456789", 1, 10, f);
    int closed = fclose(f);
    CHECK_EQ(wrote, 10u);
    CHECK_EQ(closed, 0);
    ctr_fs_configure(path);
    ctr_write32(BUF, mode);
    uint32_t code = UINT32_MAX;
    CHECK_EQ(ctr_run_main(TEXT + 28, 0x30, &code), 0);
    CHECK_EQ(code, 0u);
}

TEST(fs_file_view_opens_a_bounded_subfile) { run_fs_view(0); }
TEST(fs_file_view_clones_an_ordinary_handle) { run_fs_view(1); }
TEST(fs_file_view_rejects_invalid_and_nested_ranges) { run_fs_view(2); }

TEST(fs_reads_the_romfs_and_writes_the_sd_card_and_save_data)
{
    char dir[512], romfs[600], host[700], text[64];
    if (!T_FIXTURE(t_fixture_mkdtemp(dir, sizeof dir, "rl_3dsfs_XXXXXX")) || !T_FIXTURE(boot()))
        return;
    rl_settings_declare_runtime();
    CHECK_EQ(rl_settings_set("save.dir", dir), RL_SETTING_OK);
    snprintf(romfs, sizeof romfs, "%s/romfs.bin", dir);
    FILE *f = fopen(romfs, "wb");
    CHECK(f != NULL);
    if (!f)
        return;
    fputs("ROMFS level three", f);
    fclose(f);
    ctr_fs_configure(romfs);
    rl_ctx *c = caller();
    uint32_t fs = service(c, "fs:USER");
    CHECK(fs != 0);
    uint32_t out[16];
    uint32_t init[] = { 0x08010002u, 0x20u, 0 };
    CHECK_EQ(request(c, fs, init, 3, out), RL_OK);
    CHECK_EQ(out[1], CTR_OK);
    uint8_t zero[12] = { 0 };
    ctr_write32(BUF + 0x800u, 0);
    ctr_write(BUF + 0xA00u, zero, sizeof zero);
    uint32_t direct[] = { 0x08030204u, 0, 3, 1, 1, 2, 12, 1, 0, 0x2u | 2u << 10 | 1u << 14, BUF + 0x800u,
                          0x2u | 12u << 14, BUF + 0xA00u };
    CHECK_EQ(request(c, fs, direct, 13, out), RL_OK);
    CHECK_EQ(out[1], CTR_OK);
    uint32_t rom = out[3];
    uint32_t rd[] = { 0x080200C2u, 6, 0, 5, 0xCu | 5u << 4, BUF + 0x1100u };
    CHECK_EQ(request(c, rom, rd, 6, out), RL_OK);
    CHECK_EQ(out[1], CTR_OK);
    CHECK_EQ(out[2], 5u);
    ctr_read(BUF + 0x1100u, text, 5);
    text[5] = 0;
    CHECK(!strcmp(text, "level"));
    uint32_t hi = 0, lo = sdmc_archive(c, fs, 9, &hi);
    CHECK(lo != 0);
    uint32_t d = text_at(BUF + 0x900u, "/notes", 0);
    uint32_t mk[] = { 0x08090182u, 0, lo, hi, 3, 7, 0, d, BUF + 0x900u };
    CHECK_EQ(request(c, fs, mk, 9, out), RL_OK);
    CHECK_EQ(out[1], CTR_OK);
    CHECK_EQ(request(c, fs, mk, 9, out), RL_OK);
    CHECK_EQ(out[1], 0xC82044BEu);
    uint32_t res = 0;
    CHECK_EQ(open_file(c, fs, lo, hi, "/notes/missing.txt", 1, &res), 0u);
    CHECK_EQ(res, 0xC8804478u);
    uint32_t file = open_file(c, fs, lo, hi, "/notes/a.txt", 6, &res);
    CHECK(file != 0);
    CHECK_EQ(write_text(c, file, "hello sd"), CTR_OK);
    char sd[600];
    CHECK(ctr_fs_host_dir(9, sd, sizeof sd));
    snprintf(host, sizeof host, "%s/notes/a.txt", sd);
    CHECK(host_text(host, text, sizeof text));
    CHECK(!strcmp(text, "hello sd"));
    CHECK_EQ(open_file(c, fs, lo, hi, "/../escape", 6, &res), 0u);
    CHECK_EQ(res, 0xE0E046BEu);
    d = text_at(BUF + 0x900u, "/notes", 0);
    uint32_t od[] = { 0x080B0102u, lo, hi, 3, 7, d, BUF + 0x900u };
    CHECK_EQ(request(c, fs, od, 7, out), RL_OK);
    CHECK_EQ(out[1], CTR_OK);
    uint32_t dh = out[3];
    uint32_t rdd[] = { 0x08010042u, 4, 0xCu | (4u * 0x228u) << 4, BUF + 0x2000u };
    CHECK_EQ(request(c, dh, rdd, 4, out), RL_OK);
    CHECK_EQ(out[1], CTR_OK);
    CHECK_EQ(out[2], 1u);
    CHECK_EQ(ctr_read32(BUF + 0x2000u), 'a' | '.' << 16);
    CHECK_EQ(ctr_read32(BUF + 0x2000u + 0x220u), 8u);
    CHECK_EQ(request(c, dh, rdd, 4, out), RL_OK);
    CHECK_EQ(out[2], 0u);
    uint32_t shi = 0, slo = sdmc_archive(c, fs, 4, &shi);
    CHECK(slo != 0);
    file = open_file(c, fs, slo, shi, "/save.bin", 6, &res);
    CHECK(file != 0);
    CHECK_EQ(write_text(c, file, "dropped"), CTR_OK);
    uint32_t close[] = { 0x080E0080u, slo, shi };
    CHECK_EQ(request(c, fs, close, 3, out), RL_OK);
    char save[600];
    CHECK(ctr_fs_host_dir(4, save, sizeof save));
    snprintf(host, sizeof host, "%s/save.bin", save);
    CHECK(!host_text(host, text, sizeof text));
    slo = sdmc_archive(c, fs, 4, &shi);
    file = open_file(c, fs, slo, shi, "/save.bin", 6, &res);
    CHECK_EQ(write_text(c, file, "kept"), CTR_OK);
    uint32_t commit[] = { 0x080D0144u, slo, shi, 0, 0, 0, 0xAu, 0, 0xCu, 0 };
    CHECK_EQ(request(c, fs, commit, 10, out), RL_OK);
    CHECK_EQ(out[1], CTR_OK);
    CHECK(host_text(host, text, sizeof text));
    CHECK(!strcmp(text, "kept"));
    uint32_t close2[] = { 0x080E0080u, slo, shi };
    CHECK_EQ(request(c, fs, close2, 3, out), RL_OK);
    CHECK_EQ(out[1], CTR_OK);
}

#if !defined(_WIN32)
TEST(fs_host_archive_opens_require_owned_regular_entries)
{
    char dir[512], sd[600], outside[600], entry[700], text[64];
    if (!T_FIXTURE(t_fixture_mkdtemp(dir, sizeof dir, "rl_3dsfs_XXXXXX")) || !T_FIXTURE(boot()))
        return;
    rl_settings_declare_runtime();
    CHECK_EQ(rl_settings_set("save.dir", dir), RL_SETTING_OK);
    ctr_fs_configure(NULL);
    rl_ctx *c = caller();
    uint32_t fs = service(c, "fs:USER");
    uint32_t hi = 0, lo = sdmc_archive(c, fs, 9, &hi);
    CHECK(lo != 0);
    if (!T_FIXTURE(ctr_fs_host_dir(9, sd, sizeof sd)))
        return;
    snprintf(outside, sizeof outside, "%s/owner.txt", dir);
    FILE *f = fopen(outside, "wb");
    if (!T_FIXTURE(f != NULL))
        return;
    fputs("owner", f);
    fclose(f);
    snprintf(entry, sizeof entry, "%s/linked.txt", sd);
    if (!T_FIXTURE(symlink(outside, entry) == 0))
        return;
    snprintf(entry, sizeof entry, "%s/linked-dir", sd);
    if (!T_FIXTURE(symlink(dir, entry) == 0))
        return;
    snprintf(entry, sizeof entry, "%s/shared.txt", sd);
    if (!T_FIXTURE(link(outside, entry) == 0))
        return;
    uint32_t result;
    CHECK_EQ(open_file(c, fs, lo, hi, "/linked.txt", 1, &result), 0u);
    CHECK_EQ(open_file(c, fs, lo, hi, "/linked-dir/owner.txt", 1, &result), 0u);
    CHECK_EQ(open_file(c, fs, lo, hi, "/shared.txt", 2, &result), 0u);
    CHECK(host_text(outside, text, sizeof text));
    CHECK(!strcmp(text, "owner"));
    CHECK(open_file(c, fs, lo, hi, "/owned.txt", 6, &result) != 0);
}

TEST(fs_creates_entries_only_inside_owned_directories)
{
    char dir[512], sd[600], entry[700], outside[600];
    if (!T_FIXTURE(t_fixture_mkdtemp(dir, sizeof dir, "rl_3ds_create_XXXXXX")) || !T_FIXTURE(boot()))
        return;
    rl_settings_declare_runtime();
    CHECK_EQ(rl_settings_set("save.dir", dir), RL_SETTING_OK);
    ctr_fs_configure(NULL);
    rl_ctx *c = caller();
    uint32_t fs = service(c, "fs:USER");
    uint32_t hi = 0, lo = sdmc_archive(c, fs, 9, &hi);
    CHECK(lo != 0);
    if (!T_FIXTURE(ctr_fs_host_dir(9, sd, sizeof sd)))
        return;
    snprintf(entry, sizeof entry, "%s/shared", sd);
    if (!T_FIXTURE(symlink(dir, entry) == 0))
        return;
    const char *escaped = "/shared/escaped";
    uint32_t d = text_at(BUF + 0x900u, escaped, 0), out[16];
    uint32_t mkdir_cmd[] = { 0x08090182u, 0, lo, hi, 3, (uint32_t)strlen(escaped) + 1, 0, d, BUF + 0x900u };
    CHECK_EQ(request(c, fs, mkdir_cmd, 9, out), RL_OK);
    uint32_t escaped_mkdir_result = out[1];
    CHECK(escaped_mkdir_result != CTR_OK);
    snprintf(outside, sizeof outside, "%s/escaped", dir);
    CHECK(access(outside, F_OK) != 0);
    uint32_t create[] = { 0x08080202u, 0, lo, hi, 3, (uint32_t)strlen(escaped) + 1, 0, 4, 0, d, BUF + 0x900u };
    CHECK_EQ(request(c, fs, create, 11, out), RL_OK);
    CHECK(out[1] != CTR_OK);
    CHECK(access(outside, F_OK) != 0);
    const char *owned = "/created";
    mkdir_cmd[5] = (uint32_t)strlen(owned) + 1;
    mkdir_cmd[7] = text_at(BUF + 0x900u, owned, 0);
    CHECK_EQ(request(c, fs, mkdir_cmd, 9, out), RL_OK);
    CHECK_EQ(out[1], CTR_OK);
    owned = "/created/file";
    create[5] = (uint32_t)strlen(owned) + 1;
    create[9] = text_at(BUF + 0x900u, owned, 0);
    CHECK_EQ(request(c, fs, create, 11, out), RL_OK);
    CHECK_EQ(out[1], CTR_OK);
    CHECK_EQ(request(c, fs, create, 11, out), RL_OK);
    CHECK_EQ(out[1], 0xC82044BEu);
    snprintf(entry, sizeof entry, "%s%s", sd, owned);
    FILE *f = fopen(entry, "rb");
    if (!T_FIXTURE(f != NULL))
        return;
    uint8_t data[5] = { 1, 1, 1, 1, 1 };
    size_t n = fread(data, 1, sizeof data, f);
    fclose(f);
    CHECK_EQ(n, 4u);
    CHECK_EQ(data[0] | data[1] | data[2] | data[3], 0u);
}

TEST(fs_deletes_entries_only_inside_owned_directories)
{
    char dir[512], sd[600], shared[700], owner[700], local[700], text[32];
    if (!T_FIXTURE(t_fixture_mkdtemp(dir, sizeof dir, "rl_3ds_delete_XXXXXX")) || !T_FIXTURE(boot()))
        return;
    rl_settings_declare_runtime();
    CHECK_EQ(rl_settings_set("save.dir", dir), RL_SETTING_OK);
    ctr_fs_configure(NULL);
    rl_ctx *c = caller();
    uint32_t fs = service(c, "fs:USER"), hi = 0, lo = sdmc_archive(c, fs, 9, &hi);
    CHECK(lo != 0);
    if (!T_FIXTURE(ctr_fs_host_dir(9, sd, sizeof sd)))
        return;
    snprintf(owner, sizeof owner, "%s/owner.txt", dir);
    FILE *f = fopen(owner, "wb");
    if (!T_FIXTURE(f != NULL))
        return;
    fputs("owner", f);
    fclose(f);
    snprintf(shared, sizeof shared, "%s/shared", sd);
    if (!T_FIXTURE(symlink(dir, shared) == 0))
        return;
    const char *path = "/shared/owner.txt";
    uint32_t d = text_at(BUF + 0x900u, path, 0), out[16];
    uint32_t cmd[] = { 0x08040142u, 0, lo, hi, 3, (uint32_t)strlen(path) + 1, d, BUF + 0x900u };
    CHECK_EQ(request(c, fs, cmd, 8, out), RL_OK);
    uint32_t outside_delete_result = out[1];
    CHECK(outside_delete_result != CTR_OK);
    CHECK(host_text(owner, text, sizeof text));
    CHECK(!strcmp(text, "owner"));
    uint32_t result;
    CHECK(open_file(c, fs, lo, hi, "/owned.txt", 6, &result) != 0);
    path = "/owned.txt";
    cmd[5] = (uint32_t)strlen(path) + 1;
    cmd[6] = text_at(BUF + 0x900u, path, 0);
    CHECK_EQ(request(c, fs, cmd, 8, out), RL_OK);
    CHECK_EQ(out[1], CTR_OK);
    snprintf(local, sizeof local, "%s%s", sd, path);
    CHECK(access(local, F_OK) != 0);
    cmd[0] = 0x08060142u;
    path = "/shared";
    cmd[5] = (uint32_t)strlen(path) + 1;
    cmd[6] = text_at(BUF + 0x900u, path, 0);
    CHECK_EQ(request(c, fs, cmd, 8, out), RL_OK);
    CHECK(out[1] != CTR_OK);
    CHECK(host_text(owner, text, sizeof text));
    path = "/empty";
    d = text_at(BUF + 0x900u, path, 0);
    uint32_t mkdir_cmd[] = { 0x08090182u, 0, lo, hi, 3, 7, 0, d, BUF + 0x900u };
    CHECK_EQ(request(c, fs, mkdir_cmd, 9, out), RL_OK);
    CHECK_EQ(out[1], CTR_OK);
    cmd[5] = 7;
    cmd[6] = d;
    CHECK_EQ(request(c, fs, cmd, 8, out), RL_OK);
    CHECK_EQ(out[1], CTR_OK);
    snprintf(local, sizeof local, "%s%s", sd, path);
    CHECK(access(local, F_OK) != 0);
}

TEST(fs_archive_metadata_uses_the_project_sd_handle)
{
    char dir[512], sd[640], item[700], other[640];
    if (!T_FIXTURE(t_fixture_mkdtemp(dir, sizeof dir, "rl_3ds_metadata_XXXXXX")) || !T_FIXTURE(boot()))
        return;
    rl_settings_declare_runtime();
    CHECK_EQ(rl_settings_set("save.dir", dir), RL_SETTING_OK);
    ctr_fs_configure(NULL);
    rl_ctx *c = caller();
    uint32_t fs = service(c, "fs:USER"), hi = 0, lo = sdmc_archive(c, fs, 9, &hi), out[16];
    CHECK(lo != 0);
    CHECK(ctr_fs_host_dir(9, sd, sizeof sd));
    snprintf(item, sizeof item, "%s/a", sd);
    snprintf(other, sizeof other, "%s/other", dir);
    CHECK_EQ(mkdir(other, 0700), 0);
    CHECK_EQ(symlink(other, item), 0);
    uint8_t path[] = { '/', 0, 'a', 0, 0, 0 };
    ctr_write(BUF, path, sizeof path);
    ctr_write32(BUF + 64, 0xABCD);
    uint32_t stamp[] = { 0x080D0144u, lo, hi, 1, 6, 8, 0x6A, BUF, 0x8C, BUF + 64 };
    CHECK_EQ(request(c, fs, stamp, 10, out), RL_OK);
    CHECK(out[1] != CTR_OK);
    CHECK_EQ(ctr_read32(BUF + 64), 0xABCDu);
    CHECK_EQ(unlink(item), 0);
    CHECK_EQ(mkdir(item, 0700), 0);
    CHECK_EQ(request(c, fs, stamp, 10, out), RL_OK);
    CHECK_EQ(out[1], CTR_OK);
    CHECK(ctr_read32(BUF + 68) != 0);
    uint32_t resource[] = { 0x08490040u, 2 };
    CHECK_EQ(request(c, fs, resource, 2, out), RL_OK);
    CHECK_EQ(out[0], 0x08490140u);
    CHECK_EQ(out[1], CTR_OK);
    CHECK_EQ(out[2], 512u);
    CHECK_EQ(out[3], 32768u);
    CHECK(out[4] && out[5] <= out[4]);
    uint32_t space[] = { 0x08120080u, lo, hi };
    CHECK_EQ(request(c, fs, space, 3, out), RL_OK);
    CHECK_EQ(out[1], CTR_OK);
    CHECK(out[2] || out[3]);
    CHECK_EQ(rmdir(item), 0);
    CHECK_EQ(rmdir(sd), 0);
    CHECK_EQ(symlink(other, sd), 0);
    CHECK_EQ(request(c, fs, space, 3, out), RL_OK);
    CHECK(out[1] != CTR_OK);
    resource[1] = 1;
    CHECK_EQ(request(c, fs, resource, 2, out), RL_PENDING);
}

TEST(fs_project_roots_follow_the_program_identity)
{
    char dir[512], next[600], path[700], physical[480];
    if (!T_FIXTURE(t_fixture_mkdtemp(physical, sizeof physical, "rl_3ds_project_XXXXXX")) || !T_FIXTURE(boot()))
        return;
    snprintf(dir, sizeof dir, "%s/linked", physical);
    CHECK_EQ(symlink(physical, dir), 0);
    rl_settings_declare_runtime();
    CHECK_EQ(rl_settings_set("save.dir", dir), RL_SETTING_OK);
    rl_settings_set_game("alpha");
    ctr_fs_configure(NULL);
    snprintf(next, sizeof next, "%s/3ds-alpha/sdmc", dir);
    CHECK(ctr_fs_host_dir(9, path, sizeof path));
    CHECK(!strcmp(path, next));
    CHECK(access(next, F_OK) != 0);
    rl_ctx *c = caller();
    uint32_t fs = service(c, "fs:USER"), hi = 0;
    CHECK(sdmc_archive(c, fs, 9, &hi) != 0);
    CHECK(access(next, F_OK) == 0);
    rl_settings_set_game("beta");
    ctr_fs_configure(NULL);
    snprintf(next, sizeof next, "%s/3ds-beta/savedata", dir);
    CHECK(ctr_fs_host_dir(4, path, sizeof path));
    CHECK(!strcmp(path, next));
}

TEST(fs_delete_extdata_unlinks_only_the_link)
{
    char dir[512], tree[600], other[600], link[640], sentinel[640], text[32];
    if (!T_FIXTURE(t_fixture_mkdtemp(dir, sizeof dir, "rl_3ds_extra_XXXXXX")) || !T_FIXTURE(boot()))
        return;
    rl_settings_declare_runtime();
    CHECK_EQ(rl_settings_set("save.dir", dir), RL_SETTING_OK);
    ctr_fs_configure(NULL);
    snprintf(tree, sizeof tree, "%s/3ds-fixture", dir);
    CHECK_EQ(mkdir(tree, 0700), 0);
    snprintf(tree, sizeof tree, "%s/3ds-fixture/extdata", dir);
    CHECK_EQ(mkdir(tree, 0700), 0);
    snprintf(tree, sizeof tree, "%s/3ds-fixture/extdata/1-0000000000001234", dir);
    snprintf(other, sizeof other, "%s/other", dir);
    snprintf(link, sizeof link, "%s/link", tree);
    snprintf(sentinel, sizeof sentinel, "%s/sentinel", other);
    if (!T_FIXTURE(mkdir(tree, 0700) == 0) || !T_FIXTURE(mkdir(other, 0700) == 0) ||
        !T_FIXTURE(symlink(other, link) == 0))
        return;
    FILE *file = fopen(sentinel, "wb");
    if (!T_FIXTURE(file != NULL))
        return;
    fputs("keep", file);
    CHECK_EQ(fclose(file), 0);
    rl_ctx *c = caller();
    uint32_t fs = service(c, "fs:USER"), out[16];
    uint32_t cmd[] = { 0x08520100u, 1, 0x1234, 0, 0 };
    CHECK_EQ(request(c, fs, cmd, 5, out), RL_OK);
    CHECK(host_text(sentinel, text, sizeof text));
    CHECK(!strcmp(text, "keep"));
    CHECK_EQ(out[1], CTR_OK);
    struct stat st;
    CHECK(lstat(link, &st) != 0);
    CHECK(lstat(tree, &st) != 0);
    CHECK_EQ(symlink(other, tree), 0);
    CHECK_EQ(request(c, fs, cmd, 5, out), RL_OK);
    CHECK(out[1] != CTR_OK);
    CHECK(host_text(sentinel, text, sizeof text));
    CHECK(!strcmp(text, "keep"));
}

TEST(fs_savedata_publishes_only_whole_generations)
{
    char dir[512], save[640], first[700], second[700], text[32], other[640];
    char physical[480];
    if (!T_FIXTURE(t_fixture_mkdtemp(physical, sizeof physical, "rl_3ds_journal_XXXXXX")) || !T_FIXTURE(boot()))
        return;
    snprintf(dir, sizeof dir, "%s/linked", physical);
    CHECK_EQ(symlink(physical, dir), 0);
    rl_settings_declare_runtime();
    CHECK_EQ(rl_settings_set("save.dir", dir), RL_SETTING_OK);
    ctr_fs_configure(NULL);
    CHECK(ctr_fs_host_dir(4, save, sizeof save));
    snprintf(other, sizeof other, "%s/3ds-fixture", dir);
    CHECK_EQ(mkdir(other, 0700), 0);
    snprintf(first, sizeof first, "%s/a", save);
    snprintf(second, sizeof second, "%s/b", save);
    snprintf(other, sizeof other, "%s/other", dir);
    if (!T_FIXTURE(mkdir(other, 0700) == 0) || !T_FIXTURE(symlink(other, save) == 0))
        return;
    rl_ctx *c = caller();
    uint32_t fs = service(c, "fs:USER"), hi = 0, out[16], result;
    CHECK_EQ(sdmc_archive(c, fs, 4, &hi), 0u);
    CHECK_EQ(unlink(save), 0);
    const char *expected = "zero";
    const char *versions[] = { "zero", "skip", "two!", "tri!", "four", "five", "drop" };
    for (unsigned i = 0; i < 7; i++) {
        uint32_t lo = sdmc_archive(c, fs, 4, &hi);
        CHECK(lo != 0);
        CHECK_EQ(write_text(c, open_file(c, fs, lo, hi, "/a", 6, &result), versions[i]), CTR_OK);
        CHECK_EQ(write_text(c, open_file(c, fs, lo, hi, "/b", 6, &result), versions[i]), CTR_OK);
        if (i != 6) {
            uint32_t commit[] = { 0x080D0144u, lo, hi, 0, 0, 0, 0xAu, 0, 0xCu, 0 };
            rl_save_set_fault((int)i);
            CHECK_EQ(request(c, fs, commit, 10, out), RL_OK);
            CHECK((out[1] == CTR_OK) == (i == 0));
            if (i >= 2)
                expected = versions[i];
        }
        uint32_t end[] = { 0x080E0080u, lo, hi };
        CHECK_EQ(request(c, fs, end, 3, out), RL_OK);
        CHECK_EQ(out[1], CTR_OK);
        end[1] = sdmc_archive(c, fs, 4, &end[2]);
        CHECK(end[1] != 0);
        CHECK(host_text(first, text, sizeof text));
        CHECK(!strcmp(text, expected));
        CHECK(host_text(second, text, sizeof text));
        CHECK(!strcmp(text, expected));
        CHECK_EQ(request(c, fs, end, 3, out), RL_OK);
        CHECK_EQ(out[1], CTR_OK);
    }
    CHECK_EQ(unlink(first), 0);
    CHECK_EQ(symlink(other, first), 0);
    CHECK_EQ(sdmc_archive(c, fs, 4, &hi), 0u);
}
TEST(fs_recursive_delete_does_not_follow_directory_links)
{
    char dir[512], sd[600], tree[640], outside[640], name[700], sentinel[700], text[32];
    if (!T_FIXTURE(t_fixture_mkdtemp(dir, sizeof dir, "rl_3ds_tree_XXXXXX")) || !T_FIXTURE(boot()))
        return;
    rl_settings_declare_runtime();
    CHECK_EQ(rl_settings_set("save.dir", dir), RL_SETTING_OK);
    ctr_fs_configure(NULL);
    rl_ctx *c = caller();
    uint32_t fs = service(c, "fs:USER"), hi = 0, lo = sdmc_archive(c, fs, 9, &hi);
    CHECK(lo != 0);
    if (!T_FIXTURE(ctr_fs_host_dir(9, sd, sizeof sd)))
        return;
    snprintf(tree, sizeof tree, "%s/tree", sd);
    snprintf(outside, sizeof outside, "%s/other", dir);
    if (!T_FIXTURE(mkdir(tree, 0700) == 0) || !T_FIXTURE(mkdir(outside, 0700) == 0))
        return;
    snprintf(sentinel, sizeof sentinel, "%s/sentinel", outside);
    FILE *f = fopen(sentinel, "wb");
    if (!T_FIXTURE(f != NULL))
        return;
    fputs("outside", f);
    fclose(f);
    snprintf(name, sizeof name, "%s/link", tree);
    if (!T_FIXTURE(symlink(outside, name) == 0))
        return;
    snprintf(name, sizeof name, "%s/nested", tree);
    if (!T_FIXTURE(mkdir(name, 0700) == 0))
        return;
    uint32_t result;
    CHECK(open_file(c, fs, lo, hi, "/tree/nested/file", 6, &result) != 0);
    uint32_t d = text_at(BUF + 0x900u, "/tree", 0), out[16];
    uint32_t cmd[] = { 0x08070142u, 0, lo, hi, 3, 6, d, BUF + 0x900u };
    CHECK_EQ(request(c, fs, cmd, 8, out), RL_OK);
    bool outside_survived = host_text(sentinel, text, sizeof text);
    CHECK(outside_survived);
    CHECK(!strcmp(text, "outside"));
    CHECK_EQ(out[1], CTR_OK);
    CHECK(access(tree, F_OK) != 0);
    cmd[5] = 2;
    cmd[6] = text_at(BUF + 0x900u, "/", 0);
    CHECK_EQ(request(c, fs, cmd, 8, out), RL_OK);
    CHECK(out[1] != CTR_OK);
    CHECK(access(sd, F_OK) == 0);
}

static void rename_path(uint32_t cmd[14], unsigned slot, const char *path)
{
    uint32_t addr = BUF + 0x900u + slot * 0x100u;
    cmd[5 + slot * 4] = (uint32_t)strlen(path) + 1;
    cmd[10 + slot * 2] = text_at(addr, path, slot + 1);
    cmd[11 + slot * 2] = addr;
}

TEST(fs_rename_stays_in_one_archive_without_replacement)
{
    char root[512], sd[600], other[600], entry[700], target[700], text[32];
    if (!T_FIXTURE(t_fixture_mkdtemp(root, sizeof root, "rl_3ds_rename_XXXXXX")) || !T_FIXTURE(boot()))
        return;
    rl_settings_declare_runtime();
    CHECK_EQ(rl_settings_set("save.dir", root), RL_SETTING_OK);
    ctr_fs_configure(NULL);
    rl_ctx *c = caller();
    uint32_t fs = service(c, "fs:USER"), hi = 0, lo = sdmc_archive(c, fs, 9, &hi);
    CHECK(lo != 0);
    if (!T_FIXTURE(ctr_fs_host_dir(9, sd, sizeof sd)))
        return;
    snprintf(other, sizeof other, "%s/other", root);
    snprintf(entry, sizeof entry, "%s/linked", sd);
    if (!T_FIXTURE(mkdir(other, 0700) == 0) || !T_FIXTURE(symlink(other, entry) == 0))
        return;
    snprintf(target, sizeof target, "%s/sentinel", other);
    FILE *f = fopen(target, "wb");
    if (!T_FIXTURE(f != NULL))
        return;
    fputs("outside", f);
    fclose(f);
    uint32_t result, out[16];
    CHECK(open_file(c, fs, lo, hi, "/owned", 6, &result) != 0);
    uint32_t cmd[14] = { 0x08050244u, 0, lo, hi, 3, 0, lo, hi, 3 };
    rename_path(cmd, 0, "/owned");
    rename_path(cmd, 1, "/linked/escaped");
    CHECK_EQ(request(c, fs, cmd, 14, out), RL_OK);
    uint32_t linked_destination_result = out[1];
    CHECK(linked_destination_result != CTR_OK);
    snprintf(entry, sizeof entry, "%s/escaped", other);
    CHECK(access(entry, F_OK) != 0);
    rename_path(cmd, 0, "/linked/sentinel");
    rename_path(cmd, 1, "/imported");
    CHECK_EQ(request(c, fs, cmd, 14, out), RL_OK);
    CHECK(out[1] != CTR_OK);
    CHECK(host_text(target, text, sizeof text));
    CHECK(!strcmp(text, "outside"));
    snprintf(entry, sizeof entry, "%s/dangling", sd);
    if (!T_FIXTURE(symlink("absent", entry) == 0))
        return;
    rename_path(cmd, 0, "/owned");
    rename_path(cmd, 1, "/dangling");
    CHECK_EQ(request(c, fs, cmd, 14, out), RL_OK);
    CHECK_EQ(out[1], 0xC82044BEu);
    CHECK_EQ(readlink(entry, text, sizeof text), 6);
    CHECK(!memcmp(text, "absent", 6));
    uint32_t other_hi = 0, other_lo = sdmc_archive(c, fs, 0xA, &other_hi);
    CHECK(other_lo != 0);
    cmd[6] = other_lo;
    cmd[7] = other_hi;
    rename_path(cmd, 1, "/moved");
    CHECK_EQ(request(c, fs, cmd, 14, out), RL_OK);
    CHECK_EQ(out[1], 0xE0C046F8u);
    cmd[6] = lo;
    cmd[7] = hi;
    CHECK_EQ(request(c, fs, cmd, 14, out), RL_OK);
    CHECK_EQ(out[1], CTR_OK);
    CHECK(open_file(c, fs, lo, hi, "/moved", 1, &result) != 0);
    snprintf(entry, sizeof entry, "%s/nested", sd);
    if (!T_FIXTURE(mkdir(entry, 0700) == 0))
        return;
    cmd[0] = 0x080A0244u;
    rename_path(cmd, 0, "/nested");
    rename_path(cmd, 1, "/renamed");
    CHECK_EQ(request(c, fs, cmd, 14, out), RL_OK);
    CHECK_EQ(out[1], CTR_OK);
    CHECK(access(entry, F_OK) != 0);
    snprintf(entry, sizeof entry, "%s/renamed", sd);
    struct stat st;
    CHECK(stat(entry, &st) == 0 && S_ISDIR(st.st_mode));
}
TEST(fs_linked_base_is_pinned_for_all_three_archives)
{
    char dir[512], target[600], alias[600], base[640], moved[600], item[800];
    if (!T_FIXTURE(t_fixture_mkdtemp(dir, sizeof dir, "rl_3ds_links_XXXXXX")) || !T_FIXTURE(boot()))
        return;
    snprintf(target, sizeof target, "%s/target", dir);
    snprintf(moved, sizeof moved, "%s/other", dir);
    snprintf(alias, sizeof alias, "%s/alias", dir);
    CHECK_EQ(mkdir(target, 0700), 0);
    CHECK_EQ(mkdir(moved, 0700), 0);
    rl_settings_declare_runtime();
    rl_ctx *c = caller();
    uint32_t fs = service(c, "fs:USER"), hi, out[16];
    for (unsigned i = 0; i < 2; i++) {
        CHECK_EQ(symlink(target, alias), 0);
        const char *suffix = i ? "/new/sub" : "";
        snprintf(base, sizeof base, "%s%s", alias, suffix);
        CHECK_EQ(rl_settings_set("save.dir", base), RL_SETTING_OK);
        ctr_fs_configure(NULL);
        uint32_t sd = sdmc_archive(c, fs, 9, &hi);
        CHECK(sd != 0);
        CHECK_EQ(unlink(alias), 0);
        CHECK_EQ(symlink(moved, alias), 0);
        uint32_t result;
        CHECK(open_file(c, fs, sd, hi, "/pinned", 6, &result) != 0);
        uint32_t close[] = { 0x080E0080u, sd, hi };
        CHECK_EQ(request(c, fs, close, 3, out), RL_OK);
        CHECK_EQ(out[1], CTR_OK);
        close[1] = sdmc_archive(c, fs, 4, &close[2]);
        CHECK(close[1] != 0);
        CHECK_EQ(request(c, fs, close, 3, out), RL_OK);
        CHECK_EQ(out[1], CTR_OK);
        uint32_t create[] = { 0x08510242u, 1, 0x1234, 0, 0, 2, 2, 0, 0, 0, 0xA, 0 };
        CHECK_EQ(request(c, fs, create, 12, out), RL_OK);
        CHECK_EQ(out[1], CTR_OK);
        ctr_write(BUF, &create[1], 12);
        uint32_t ext[] = { 0x080C00C2u, 6, 2, 12, 0x30002, BUF };
        CHECK_EQ(request(c, fs, ext, 6, out), RL_OK);
        CHECK_EQ(out[1], CTR_OK);
        close[1] = out[2];
        close[2] = out[3];
        CHECK_EQ(request(c, fs, close, 3, out), RL_OK);
        CHECK_EQ(out[1], CTR_OK);
        snprintf(item, sizeof item, "%s%s/3ds-fixture/sdmc/pinned", target, suffix);
        CHECK_EQ(access(item, F_OK), 0);
        snprintf(item, sizeof item, "%s%s/3ds-fixture/extdata/1-0000000000001234", target, suffix);
        CHECK_EQ(access(item, F_OK), 0);
        snprintf(item, sizeof item, "%s%s/3ds-fixture", moved, suffix);
        CHECK(access(item, F_OK) != 0);
        CHECK_EQ(unlink(alias), 0);
    }
}

TEST(fs_sdmc_archive_root_does_not_follow_host_links)
{
    char dir[512], outside[600], alias[600], root[700], escaped[800];
    if (!T_FIXTURE(t_fixture_mkdtemp(dir, sizeof dir, "rl_3ds_root_XXXXXX")) || !T_FIXTURE(boot()))
        return;
    snprintf(outside, sizeof outside, "%s/outside", dir);
    snprintf(alias, sizeof alias, "%s/alias", dir);
    if (!T_FIXTURE(mkdir(outside, 0700) == 0) || !T_FIXTURE(symlink(outside, alias) == 0))
        return;
    rl_settings_declare_runtime();
    CHECK_EQ(rl_settings_set("save.dir", alias), RL_SETTING_OK);
    ctr_fs_configure(NULL);
    rl_ctx *c = caller();
    uint32_t fs = service(c, "fs:USER"), hi = 0;
    CHECK(ctr_fs_host_dir(9, root, sizeof root));
    CHECK(sdmc_archive(c, fs, 9, &hi) != 0);
    CHECK(access(root, F_OK) == 0);
    CHECK_EQ(rl_settings_set("save.dir", dir), RL_SETTING_OK);
    ctr_fs_configure(NULL);
    CHECK(ctr_fs_host_dir(9, root, sizeof root));
    snprintf(escaped, sizeof escaped, "%s/3ds-fixture", dir);
    CHECK_EQ(mkdir(escaped, 0700), 0);
    if (!T_FIXTURE(symlink(outside, root) == 0))
        return;
    CHECK_EQ(sdmc_archive(c, fs, 9, &hi), 0u);
    CHECK_EQ(unlink(root), 0);
    CHECK(sdmc_archive(c, fs, 9, &hi) != 0);
    CHECK(access(root, F_OK) == 0);
}
#endif

#define RNONE 0xFFFFFFFFu

/** @brief One record of a synthetic level 3 RomFS: a directory or a file, its parent, its name (UTF-16 units). */
typedef struct rnode {
    bool dir;
    int parent;
    const uint16_t *name;
    uint32_t name_units;
    uint32_t size;
    uint32_t at;
} rnode;

static void w32(uint8_t *p, uint32_t v)
{
    for (unsigned i = 0; i < 4; i++)
        p[i] = (uint8_t)(v >> (8 * i));
}

static uint32_t first_of(const rnode *n, size_t count, int parent, bool dir, size_t after)
{
    for (size_t i = after; i < count; i++)
        if (n[i].dir == dir && n[i].parent == parent && (int)i != parent)
            return n[i].at;
    return RNONE;
}

static size_t index_of(const rnode *n, size_t count, size_t i)
{
    for (size_t j = i + 1; j < count; j++)
        if (n[j].dir == n[i].dir && n[j].parent == n[i].parent)
            return j;
    return count;
}

/** @brief The level 3 image of nodes n (node 0 the root directory) into out; its size. */
static size_t romfs_image(rnode *n, size_t count, uint8_t *out, size_t cap)
{
    uint32_t dlen = 0, flen = 0, data = 0;
    for (size_t i = 0; i < count; i++) {
        uint32_t rec = (n[i].dir ? 0x18u : 0x20u) + ((n[i].name_units * 2u + 3u) & ~3u);
        n[i].at = n[i].dir ? dlen : flen;
        if (n[i].dir)
            dlen += rec;
        else
            flen += rec;
    }
    uint32_t dmeta = 0x2C, fhash = dmeta + dlen, fmeta = fhash + 4, dat = (fmeta + flen + 0xFu) & ~0xFu;
    memset(out, 0, cap);
    uint32_t hdr[10] = { 0x28, 0x28, 4, dmeta, dlen, fhash, 4, fmeta, flen, dat };
    for (unsigned i = 0; i < 10; i++)
        w32(out + 4 * i, hdr[i]);
    w32(out + 0x28, RNONE);
    w32(out + fhash, RNONE);
    for (size_t i = 0; i < count; i++) {
        uint8_t *r = out + (n[i].dir ? dmeta : fmeta) + n[i].at;
        size_t next = index_of(n, count, i);
        uint32_t sib = i == 0 || next == count ? RNONE : n[next].at;
        w32(r + 0, i == 0 ? 0 : n[n[i].parent].at);
        w32(r + 4, sib);
        if (n[i].dir) {
            w32(r + 8, first_of(n, count, (int)i, true, 1));
            w32(r + 12, first_of(n, count, (int)i, false, 0));
            w32(r + 16, RNONE);
            w32(r + 20, n[i].name_units * 2u);
        } else {
            w32(r + 8, data);
            w32(r + 16, n[i].size);
            w32(r + 24, RNONE);
            w32(r + 28, n[i].name_units * 2u);
            data += (n[i].size + 0xFu) & ~0xFu;
        }
        uint8_t *name = r + (n[i].dir ? 0x18 : 0x20);
        for (uint32_t u = 0; u < n[i].name_units; u++) {
            name[2 * u] = (uint8_t)n[i].name[u];
            name[2 * u + 1] = (uint8_t)(n[i].name[u] >> 8);
        }
    }
    return dat + data;
}

/** @brief Reads count entries of directory session dh into BUF + 0x2000; the count read, or ~0u on a failed reply. */
static uint32_t read_entries(rl_ctx *c, uint32_t dh, uint32_t count)
{
    uint32_t out[16];
    uint32_t rdd[] = { 0x08010042u, count, 0xCu | (count * 0x228u) << 4, BUF + 0x2000u };
    if (request(c, dh, rdd, 4, out) != RL_OK || out[1] != CTR_OK)
        return ~0u;
    return out[2];
}

static uint16_t entry_unit(uint32_t entry, uint32_t at) { return (uint16_t)(ctr_read32(BUF + 0x2000u + entry * 0x228u + at) & 0xFFFFu); }

#if !defined(_WIN32)
TEST(fs_directory_listing_ignores_host_links)
{
    char dir[512], sd[600], linked[700];
    if (!T_FIXTURE(t_fixture_mkdtemp(dir, sizeof dir, "rl_3ds_list_XXXXXX")) || !T_FIXTURE(boot()))
        return;
    rl_settings_declare_runtime();
    CHECK_EQ(rl_settings_set("save.dir", dir), RL_SETTING_OK);
    ctr_fs_configure(NULL);
    rl_ctx *c = caller();
    uint32_t fs = service(c, "fs:USER"), hi = 0, lo = sdmc_archive(c, fs, 9, &hi);
    CHECK(lo != 0);
    if (!T_FIXTURE(ctr_fs_host_dir(9, sd, sizeof sd)))
        return;
    snprintf(linked, sizeof linked, "%s/linked", sd);
    if (!T_FIXTURE(symlink(dir, linked) == 0))
        return;
    uint32_t result;
    CHECK(open_file(c, fs, lo, hi, "/owned", 6, &result) != 0);
    uint32_t d = text_at(BUF + 0x900u, "/linked", 0), out[16];
    uint32_t cmd[] = { 0x080B0102u, lo, hi, 3, 8, d, BUF + 0x900u };
    CHECK_EQ(request(c, fs, cmd, 7, out), RL_OK);
    uint32_t linked_directory_result = out[1];
    CHECK(linked_directory_result != CTR_OK);
    cmd[4] = 2;
    cmd[5] = text_at(BUF + 0x900u, "/", 0);
    CHECK_EQ(request(c, fs, cmd, 7, out), RL_OK);
    CHECK_EQ(out[1], CTR_OK);
    uint32_t dh = out[3];
    CHECK_EQ(read_entries(c, dh, 4), 1u);
    CHECK_EQ(ctr_read32(BUF + 0x2000u), 0x0077006Fu);
    CHECK_EQ(read_entries(c, dh, 4), 0u);
}
#endif

TEST(fs_lists_the_romfs_directories)
{
    static const uint16_t sub[] = { 's', 'u', 'b' }, empty[] = { 0xE9, 'm', 'p', 't', 'y' };
    static const uint16_t btxt[] = { 'b', '.', 't', 'x', 't' }, abin[] = { 'a', '.', 'b', 'i', 'n' };
    static const uint16_t cdat[] = { 'c', '.', 'd', 'a', 't' };
    rnode nodes[] = {
        { true, 0, NULL, 0, 0, 0 },  { true, 0, sub, 3, 0, 0 },   { true, 0, empty, 5, 0, 0 },
        { false, 0, btxt, 5, 3, 0 }, { false, 0, abin, 5, 5, 0 }, { false, 1, cdat, 5, 7, 0 },
    };
    static uint8_t img[0x400];
    char dir[512], romfs[600];
    if (!T_FIXTURE(t_fixture_mkdtemp(dir, sizeof dir, "rl_3dsrd_XXXXXX")) || !T_FIXTURE(boot()))
        return;
    rl_settings_declare_runtime();
    CHECK_EQ(rl_settings_set("save.dir", dir), RL_SETTING_OK);
    size_t n = romfs_image(nodes, sizeof nodes / sizeof nodes[0], img, sizeof img);
    snprintf(romfs, sizeof romfs, "%s/romfs.bin", dir);
    FILE *f = fopen(romfs, "wb");
    CHECK(f != NULL);
    if (!f)
        return;
    fwrite(img, 1, n, f);
    fclose(f);
    ctr_fs_configure(romfs);
    rl_ctx *c = caller();
    uint32_t fs = service(c, "fs:USER");
    CHECK(fs != 0);
    uint32_t out[16];
    uint32_t hi = 0, lo = sdmc_archive(c, fs, 3, &hi);
    CHECK(lo != 0);
    uint32_t d = text_at(BUF + 0x900u, "/", 0);
    uint32_t od[] = { 0x080B0102u, lo, hi, 3, 2, d, BUF + 0x900u };
    CHECK_EQ(request(c, fs, od, 7, out), RL_OK);
    CHECK_EQ(out[1], CTR_OK);
    uint32_t root = out[3];
    CHECK_EQ(read_entries(c, root, 3), 3u);
    CHECK_EQ(ctr_read32(BUF + 0x2000u), 's' | 'u' << 16);
    CHECK_EQ(entry_unit(0, 4), 'b');
    CHECK_EQ(entry_unit(0, 6), 0u);
    CHECK_EQ(ctr_read32(BUF + 0x2000u + 0x21Cu), 1u);
    CHECK_EQ(entry_unit(1, 0), 0xE9u);
    CHECK_EQ(entry_unit(1, 8), 'y');
    CHECK_EQ(ctr_read32(BUF + 0x2000u + 0x228u + 0x21Cu), 1u);
    CHECK_EQ(entry_unit(2, 0), 'b');
    CHECK_EQ(ctr_read32(BUF + 0x2000u + 2u * 0x228u + 0x20Cu), 'B');
    CHECK_EQ(ctr_read32(BUF + 0x2000u + 2u * 0x228u + 0x216u) & 0xFFFFFFu, 'T' | 'X' << 8 | 'T' << 16);
    CHECK_EQ(ctr_read32(BUF + 0x2000u + 2u * 0x228u + 0x21Cu), 0u);
    CHECK_EQ(ctr_read32(BUF + 0x2000u + 2u * 0x228u + 0x220u), 3u);
    CHECK_EQ(read_entries(c, root, 3), 1u);
    CHECK_EQ(entry_unit(0, 0), 'a');
    CHECK_EQ(ctr_read32(BUF + 0x2000u + 0x220u), 5u);
    CHECK_EQ(read_entries(c, root, 3), 0u);
    uint32_t closed[] = { 0x08020000u };
    CHECK_EQ(request(c, root, closed, 1, out), RL_OK);
    CHECK_EQ(out[1], CTR_OK);
    static const uint16_t wide[] = { '/', 's', 'u', 'b', 0 };
    ctr_write(BUF + 0x900u, wide, sizeof wide);
    uint32_t ow[] = { 0x080B0102u, lo, hi, 4, sizeof wide, 0x2u | (uint32_t)sizeof wide << 14, BUF + 0x900u };
    CHECK_EQ(request(c, fs, ow, 7, out), RL_OK);
    CHECK_EQ(out[1], CTR_OK);
    uint32_t sd = out[3];
    CHECK_EQ(read_entries(c, sd, 4), 1u);
    CHECK_EQ(entry_unit(0, 0), 'c');
    CHECK_EQ(ctr_read32(BUF + 0x2000u + 0x220u), 7u);
    CHECK_EQ(read_entries(c, sd, 4), 0u);
    d = text_at(BUF + 0x900u, "/sub/c.dat", 0);
    uint32_t of[] = { 0x080B0102u, lo, hi, 3, 11, d, BUF + 0x900u };
    CHECK_EQ(request(c, fs, of, 7, out), RL_OK);
    CHECK_EQ(out[1], 0xC8804478u);
    d = text_at(BUF + 0x900u, "/nope", 0);
    uint32_t on[] = { 0x080B0102u, lo, hi, 3, 6, d, BUF + 0x900u };
    CHECK_EQ(request(c, fs, on, 7, out), RL_OK);
    CHECK_EQ(out[1], 0xC8804478u);
    d = text_at(BUF + 0x900u, "/sub/..", 0);
    uint32_t oe[] = { 0x080B0102u, lo, hi, 3, 8, d, BUF + 0x900u };
    CHECK_EQ(request(c, fs, oe, 7, out), RL_OK);
    CHECK_EQ(out[1], 0xE0E046BEu);
}
