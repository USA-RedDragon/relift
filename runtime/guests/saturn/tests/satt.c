/**
 * @file satt.c
 * @brief The test fixture of the Saturn machine.
 */
#include "satt.h"

#include <stdlib.h>

static const rl_guest_desc guest = {
    .name = "saturn-test",
    .page_size = 0x1000,
    .address_bits = 34,
    .tick_hz = RL_SATURN_HZ_NTSC_320,
};

static int units(const rl_fn_entry *fns, uint32_t nfns)
{
    static rl_fn_entry all[256];
    size_t nb = 0;
    const rl_fn_entry *b = rl_saturn_bios_fns(&nb);
    uint32_t n = 0;
    for (size_t i = 0; i < nb && n < 256; i++)
        all[n++] = b[i];
    for (uint32_t i = 0; i < nfns && n < 256; i++)
        all[n++] = fns[i];
    static rl_unit u;
    memset(&u, 0, sizeof u);
    u.abi_version = RL_ABI_VERSION;
    u.ctx_size = sizeof(rl_ctx);
    u.fn_count = n;
    u.fns = all;
    u.name = "saturn-test";
    const rl_unit *list[] = {&u};
    static const uint64_t ranges[] = {0, 0x08000000u, RL_SH_ENTRY, RL_SH_ENTRY + 0x200};
    rl_units_reset();
    return rl_units_register_windows(ranges, 2, list, 1, NULL);
}

satt *satt_new(const rl_saturn_config *cfg, bool threads, const rl_fn_entry *fns, uint32_t nfns)
{
    static satt t;
    memset(&t, 0, sizeof t);
    if (threads && (rl_core_init(&guest, rl_sh_cpu()) != 0 || units(fns, nfns) != 0))
        return NULL;
    rl_sched_config sc = {.ordered = true};
    t.s = rl_sched_create(&sc);
    t.k[0] = rl_sched_add_cpu(t.s, 1);
    t.k[1] = rl_sched_add_cpu(t.s, 1);
    t.m = rl_saturn_create(cfg);
    if (!t.m || rl_saturn_attach(t.m, t.s, t.k[0], t.k[1]) != 0)
        return NULL;
    if (threads) {
        for (unsigned i = 0; i < 2; i++) {
            t.t[i] = rl_thread_alloc();
            if (!t.t[i] || rl_saturn_bind(t.m, i, t.t[i], t.mem) != 0)
                return NULL;
        }
    }
    return &t;
}

void satt_free(satt *t)
{
    if (!t)
        return;
    rl_saturn_destroy(t->m);
    rl_sched_destroy(t->s);
    for (unsigned i = 0; i < 2; i++)
        if (t->t[i])
            rl_thread_free(t->t[i]);
}

void satt_to(satt *t, uint64_t tick)
{
    for (unsigned i = 0; i < 2; i++) {
        uint64_t now = rl_sched_now(t->k[i]);
        if (tick > now)
            rl_sched_stall(t->k[i], tick - now);
    }
    rl_sched_run(t->k[0]);
}

uint64_t satt_now(satt *t) { return rl_sched_now(t->k[0]); }

uint32_t satt_r(satt *t, uint32_t addr, uint32_t size) { return rl_saturn_read(t->m, RL_SATURN_MASTER, addr, size); }

void satt_w(satt *t, uint32_t addr, uint32_t size, uint32_t v) { rl_saturn_write(t->m, RL_SATURN_MASTER, addr, size, v); }

uint8_t satt_smpc(satt *t, uint32_t reg) { return (uint8_t)satt_r(t, 0x20100001u + 2u * reg, 1); }

void satt_smpc_w(satt *t, uint32_t reg, uint8_t v) { satt_w(t, 0x20100001u + 2u * reg, 1, v); }

void satt_cmd(satt *t, uint8_t cmd)
{
    satt_smpc_w(t, 49, 1);
    satt_smpc_w(t, 15, cmd);
}
