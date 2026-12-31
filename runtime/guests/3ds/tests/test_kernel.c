/**
 * @file test_kernel.c
 * @brief The 3DS kernel layer over the core and the ARM32 layer: the address
 * map, svcControlMemory and svcQueryMemory, config memory and the shared
 * page, handles, the sync objects, the IPC descriptors and srv:, the
 * exclusive monitor and CP15, and threads on the run token, driven by
 * hand-written lifted functions that make SVCs as lifted code does.
 */
#include "ctr.h"
#include "runner.h"

#include <dirent.h>
#include <stdlib.h>
#include <string.h>
#if defined(__linux__)
#include <sys/mman.h>
#endif

#define TEXT 0x00100000u
#define LOG 0x00200000u
#define IPC_PRIVATE_TEST 0x00300000u

static uint8_t g_text[0x1000];

static const ctr_segment g_segs[] = {
    { TEXT, 0x1000, g_text, sizeof g_text, CTR_PERM_R | CTR_PERM_X },
    { LOG, 0x1000, NULL, 0, CTR_PERM_R | CTR_PERM_W },
    { IPC_PRIVATE_TEST, 3u * CTR_PAGE, NULL, 0, CTR_PERM_R | CTR_PERM_W },
};

static int svc(rl_ctx *c, uint32_t n) { return rl_3ds_svc(c, rl_mem_base(), n); }

/** @brief Appends ch to the log string at LOG (its length in the first word). */
static void log_ch(char ch)
{
    uint32_t n = ctr_read32(LOG);
    uint8_t b = (uint8_t)ch;
    ctr_write(LOG + 4u + n, &b, 1);
    ctr_write32(LOG, n + 1u);
}

static void log_text(char *out, size_t size)
{
    uint32_t n = ctr_read32(LOG);
    if (n >= size)
        n = (uint32_t)size - 1u;
    ctr_read(LOG + 4u, out, n);
    out[n] = 0;
}

/** @brief The second thread: logs 'B', signals the arbiter at LOG + 0x800, ends. */
static uint64_t thread_b(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    log_ch('B');
    ctr_write32(LOG + 0x800u, 1);
    uint32_t arb = ctr_read32(LOG + 0x808u);
    if (arb) {
        c->r[0] = arb;
        c->r[1] = LOG + 0x800u;
        c->r[2] = 0;
        c->r[3] = 1;
        if (svc(c, 0x22))
            return RL_PENDING;
    }
    if (svc(c, 0x09))
        return RL_PENDING;
    return RL_OK;
}

/** @brief The main thread: makes thread_b with the priority at LOG + 0x804, logs 'M', waits for it, exits. */
static uint64_t main_wait(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    c->r[0] = ctr_read32(LOG + 0x804u);
    c->r[1] = TEXT + 0x100u;
    c->r[2] = 0;
    c->r[3] = 0x0FF00000u;
    c->r[4] = (uint32_t)-2;
    if (svc(c, 0x08))
        return RL_PENDING;
    if (c->r[0] != CTR_OK)
        return RL_OK;
    uint32_t h = c->r[1];
    log_ch('M');
    c->r[0] = h;
    c->r[2] = 0xFFFFFFFFu;
    c->r[3] = 0x7FFFFFFFu;
    if (svc(c, 0x24))
        return RL_PENDING;
    log_ch(c->r[0] == CTR_OK ? 'W' : '!');
    if (svc(c, 0x03))
        return RL_PENDING;
    return RL_OK;
}

/** @brief The main thread of the arbiter test: makes an arbiter and thread_b, waits while the word at LOG + 0x800 is below 1. */
static uint64_t main_arbiter(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    if (svc(c, 0x21))
        return RL_PENDING;
    uint32_t arb = c->r[1];
    ctr_write32(LOG + 0x808u, arb);
    c->r[0] = 0x38;
    c->r[1] = TEXT + 0x100u;
    c->r[2] = 0;
    c->r[3] = 0x0FF00000u;
    c->r[4] = 0;
    if (svc(c, 0x08))
        return RL_PENDING;
    log_ch('M');
    c->r[0] = arb;
    c->r[1] = LOG + 0x800u;
    c->r[2] = 1;
    c->r[3] = 1;
    if (svc(c, 0x22))
        return RL_PENDING;
    log_ch(c->r[0] == CTR_OK ? 'A' : '!');
    if (svc(c, 0x03))
        return RL_PENDING;
    return RL_OK;
}

/** @brief A main thread that returns from its entry without svcExitThread. */
static uint64_t main_returns(rl_ctx *c, uint8_t *mem)
{
    (void)c;
    (void)mem;
    return RL_OK;
}

static uint64_t worker_leaves_mutex_locked(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    uint32_t mutex = c->r[0];
    for (int i = 0; i != 2; ++i) {
        c->r[0] = mutex;
        c->r[2] = 0;
        c->r[3] = 0;
        if (svc(c, 0x24))
            return RL_PENDING;
        if (c->r[0] != CTR_OK)
            return RL_OK;
    }
    log_ch('B');
    return (uint64_t)svc(c, 0x09);
}

static uint64_t main_reacquires_abandoned_mutex(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    c->r[1] = 0;
    if (svc(c, 0x13) || c->r[0] != CTR_OK)
        return RL_OK;
    uint32_t mutex = c->r[1];
    c->r[0] = 0x38;
    c->r[1] = TEXT + 0x500u;
    c->r[2] = mutex;
    c->r[3] = CTR_STACK_TOP - CTR_PAGE;
    c->r[4] = 0;
    if (svc(c, 0x08) || c->r[0] != CTR_OK)
        return RL_OK;
    c->r[0] = c->r[1];
    c->r[2] = 100000000u;
    c->r[3] = 0;
    if (svc(c, 0x24) || c->r[0] != CTR_OK)
        return RL_OK;
    c->r[0] = mutex;
    c->r[2] = 0;
    c->r[3] = 0;
    if (svc(c, 0x24))
        return RL_PENDING;
    log_ch(c->r[0] == CTR_OK ? 'A' : '!');
    return (uint64_t)svc(c, 0x03);
}

static uint64_t ipc_server_wait(rl_ctx *c, bool multi)
{
    uint32_t server = c->r[0];
    uint32_t selected = multi ? 1u : 0u;
    if (multi) {
        c->r[2] = 0;
        c->r[3] = 1;
        if (svc(c, 0x47) || c->r[0] != CTR_OK)
            return RL_PENDING;
        ctr_write32(LOG + 0x900u, c->r[1]);
    }
    ctr_write32(LOG + 0x900u + selected * 4u, server);
    c->r[1] = LOG + 0x900u;
    c->r[2] = selected + 1u;
    c->r[3] = 0;
    if (svc(c, 0x4F) || c->r[0] != CTR_OK || c->r[1] != selected)
        return RL_PENDING;
    uint32_t tls = ctr_cmdbuf(ctr_self(c));
    if (ctr_read32(tls) != 0x00010040u || ctr_read32(tls + 4) != 0x10203040u)
        return (uint64_t)svc(c, 0x03);
    ctr_write32(tls, 0x00010040u);
    ctr_write32(tls + 4, 0x40302010u);
    c->r[1] = LOG + 0x900u;
    c->r[2] = 0;
    c->r[3] = server;
    if (svc(c, 0x4F) || c->r[0] != CTR_OK)
        return RL_PENDING;
    c->r[0] = server;
    if (svc(c, 0x23) || c->r[0] != CTR_OK)
        return RL_PENDING;
    return (uint64_t)svc(c, 0x09);
}

static uint64_t ipc_server(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    return ipc_server_wait(c, false);
}

static uint64_t ipc_server_wait_set(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    return ipc_server_wait(c, true);
}

static uint64_t ipc_client_run(rl_ctx *c, uint32_t server_entry)
{
    if (svc(c, 0x49) || c->r[0] != CTR_OK)
        return RL_PENDING;
    uint32_t client = c->r[2];
    c->r[2] = c->r[1];
    c->r[0] = 0x28;
    c->r[1] = server_entry;
    c->r[3] = CTR_STACK_TOP - CTR_PAGE;
    c->r[4] = 0;
    if (svc(c, 0x08) || c->r[0] != CTR_OK)
        return RL_PENDING;
    uint32_t tls = ctr_cmdbuf(ctr_self(c));
    ctr_write32(tls, 0x00010040u);
    ctr_write32(tls + 4, 0x10203040u);
    c->r[0] = client;
    if (svc(c, 0x32) || c->r[0] != CTR_OK || ctr_read32(tls + 4) != 0x40302010u)
        return RL_PENDING;
    c->r[0] = client;
    if (svc(c, 0x32) || c->r[0] != 0xC920181Au)
        return RL_PENDING;
    log_ch('I');
    return (uint64_t)svc(c, 0x03);
}

static uint64_t ipc_client(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    return ipc_client_run(c, TEXT + 0x700u);
}

static uint64_t ipc_client_wait_set(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    return ipc_client_run(c, TEXT + 0x900u);
}

static uint64_t ipc_queue_client(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    const unsigned id = c->r[0];
    const uint32_t tls = ctr_cmdbuf(ctr_self(c));
    const bool closing = ctr_read32(LOG + 0x914u) != 0;
    ctr_write32(tls, 0x00010040u);
    ctr_write32(tls + 4, id);
    c->r[0] = ctr_read32(LOG + 0x910u);
    log_ch((char)('0' + id));
    if (svc(c, 0x32))
        return RL_PENDING;
    bool correct = closing ? c->r[0] == 0xC920181Au : c->r[0] == CTR_OK && ctr_read32(tls + 4) == 100u + id;
    log_ch(correct ? (char)('A' + id - 1u) : '!');
    return (uint64_t)svc(c, 0x09);
}

static uint64_t ipc_queue_server(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    const bool closing = ctr_read32(LOG + 0x914u) != 0;
    if (svc(c, 0x49) || c->r[0] != CTR_OK)
        return RL_PENDING;
    const uint32_t server = c->r[1];
    const uint32_t handles = LOG + 0x918u;
    ctr_write32(LOG + 0x910u, c->r[2]);
    ctr_write32(handles, server);
    uint32_t workers[2];
    for (unsigned i = 0; i < 2; i++) {
        c->r[0] = 0x28;
        c->r[1] = TEXT + 0xA00u;
        c->r[2] = i + 1u;
        c->r[3] = CTR_STACK_TOP - (i + 1u) * CTR_PAGE;
        c->r[4] = 0;
        if (svc(c, 0x08) || c->r[0] != CTR_OK)
            return RL_PENDING;
        workers[i] = c->r[1];
    }
    log_ch('S');
    const uint32_t tls = ctr_cmdbuf(ctr_self(c));
    for (unsigned i = 1; i <= (closing ? 1u : 2u); i++) {
        c->r[1] = handles;
        c->r[2] = 1;
        c->r[3] = i == 1 ? 0 : server;
        if (svc(c, 0x4F) || c->r[0] != CTR_OK || c->r[1] != 0)
            return RL_PENDING;
        if (ctr_read32(tls) != 0x00010040u || ctr_read32(tls + 4) != i)
            return RL_PENDING;
        ctr_write32(tls + 4, 100u + i);
    }
    if (!closing) {
        c->r[2] = 0;
        c->r[3] = server;
        if (svc(c, 0x4F) || c->r[0] != CTR_OK)
            return RL_PENDING;
    }
    c->r[0] = server;
    if (svc(c, 0x23) || c->r[0] != CTR_OK)
        return RL_PENDING;
    for (unsigned i = 0; i < 2; i++) {
        c->r[0] = workers[i];
        c->r[2] = 100000000u;
        c->r[3] = 0;
        if (svc(c, 0x24) || c->r[0] != CTR_OK)
            return RL_PENDING;
    }
    return (uint64_t)svc(c, 0x03);
}

static bool ipc_event_wait(rl_ctx *c, uint32_t handle, uint32_t expected)
{
    c->r[0] = handle;
    c->r[2] = c->r[3] = 0;
    return svc(c, 0x24) == RL_OK && c->r[0] == expected;
}

static bool ipc_event_signal(rl_ctx *c, uint32_t handle)
{
    c->r[0] = handle;
    return svc(c, 0x18) == RL_OK && c->r[0] == CTR_OK;
}

static uint64_t ipc_handles_server(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    const uint32_t server = c->r[0], handles = LOG + 0x930u;
    const uint32_t tls = ctr_cmdbuf(ctr_self(c));
    ctr_write32(handles, server);
    c->r[1] = handles;
    c->r[2] = 1;
    c->r[3] = 0;
    if (svc(c, 0x4F) || c->r[0] != CTR_OK || c->r[1] != 0)
        return RL_PENDING;
    uint32_t shared = ctr_read32(tls + 8), moved = ctr_read32(tls + 20);
    if (ctr_read32(tls) != 0x10007u || ctr_read32(tls + 4) != 0x04000000u || ctr_read32(tls + 12) != 0 ||
        ctr_read32(tls + 16) != 0x10u || ctr_read32(tls + 24) != 0x20u || ctr_read32(tls + 28) != ctr_p.pid ||
        shared == ctr_read32(LOG + 0x934u) || moved == ctr_read32(LOG + 0x938u) ||
        !ipc_event_signal(c, shared) || !ipc_event_signal(c, moved))
        return RL_PENDING;
    ctr_write32(tls, 0x10004u);
    ctr_write32(tls + 4, 0);
    ctr_write32(tls + 8, shared);
    ctr_write32(tls + 12, 0x10u);
    ctr_write32(tls + 16, moved);
    c->r[2] = 0;
    c->r[3] = server;
    if (svc(c, 0x4F) || c->r[0] != CTR_OK ||
        !ipc_event_wait(c, moved, CTR_INVALID_HANDLE))
        return RL_PENDING;
    ctr_write32(LOG + 0x93Cu, shared);
    ctr_write32(LOG + 0x940u, moved);
    return (uint64_t)svc(c, 0x09);
}

static uint64_t ipc_handles_client(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    if (svc(c, 0x49) || c->r[0] != CTR_OK)
        return RL_PENDING;
    const uint32_t server = c->r[1], client = c->r[2];
    c->r[1] = CTR_RESET_STICKY;
    if (svc(c, 0x17) || c->r[0] != CTR_OK)
        return RL_PENDING;
    const uint32_t shared = c->r[1];
    c->r[1] = CTR_RESET_STICKY;
    if (svc(c, 0x17) || c->r[0] != CTR_OK)
        return RL_PENDING;
    const uint32_t moved = c->r[1];
    ctr_write32(LOG + 0x934u, shared);
    ctr_write32(LOG + 0x938u, moved);
    c->r[0] = 0x28;
    c->r[1] = TEXT + 0xC00u;
    c->r[2] = server;
    c->r[3] = CTR_STACK_TOP - CTR_PAGE;
    c->r[4] = 0;
    if (svc(c, 0x08) || c->r[0] != CTR_OK)
        return RL_PENDING;
    const uint32_t worker = c->r[1], tls = ctr_cmdbuf(ctr_self(c));
    const uint32_t words[] = {0x10007u, 0x04000000u, shared, 0, 0x10u, moved, 0x20u, 0xFEED1234u};
    for (unsigned i = 0; i < sizeof words / sizeof words[0]; i++)
        ctr_write32(tls + 4u * i, words[i]);
    c->r[0] = client;
    if (svc(c, 0x32) || c->r[0] != CTR_OK)
        return RL_PENDING;
    const uint32_t shared_reply = ctr_read32(tls + 8), moved_reply = ctr_read32(tls + 16);
    c->r[0] = worker;
    c->r[2] = 100000000u;
    c->r[3] = 0;
    if (svc(c, 0x24) || c->r[0] != CTR_OK || ctr_read32(tls) != 0x10004u ||
        shared_reply == shared || shared_reply == ctr_read32(LOG + 0x93Cu) ||
        moved_reply == moved || moved_reply == ctr_read32(LOG + 0x940u) ||
        !ipc_event_wait(c, shared, CTR_OK) || !ipc_event_wait(c, shared_reply, CTR_OK) ||
        !ipc_event_wait(c, moved, CTR_INVALID_HANDLE) || !ipc_event_wait(c, moved_reply, CTR_OK))
        return RL_PENDING;
    log_ch('H');
    return (uint64_t)svc(c, 0x03);
}

static uint32_t ipc_static_desc(uint32_t size, uint32_t slot)
{
    return size << 14 | slot << 10 | 2u;
}

static void ipc_static_slot(const ctr_thread *t, uint32_t slot, uint32_t addr, uint32_t size)
{
    const uint32_t entry = t->tls + 0x180u + slot * 8u;
    ctr_write32(entry, ipc_static_desc(size, slot));
    ctr_write32(entry + 4u, addr);
}

static uint64_t ipc_static_server(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    const uint32_t server = c->r[0], handles = LOG + 0x950u;
    const uint32_t dst = LOG + 0x960u, src = LOG + 0x970u;
    const uint32_t tls = ctr_cmdbuf(ctr_self(c));
    ipc_static_slot(ctr_self(c), 15, dst, 8);
    ctr_write32(dst, 0xDDDDDDDDu);
    ctr_write32(dst + 4u, 0xCCCCCCCCu);
    ctr_write32(handles, server);
    c->r[1] = handles;
    c->r[2] = 1;
    c->r[3] = 0;
    if (svc(c, 0x4F) || c->r[0] != CTR_OK || c->r[1] != 0 ||
        ctr_read32(tls) != 0x10002u || ctr_read32(tls + 4u) != ipc_static_desc(5, 15) ||
        ctr_read32(tls + 8u) != dst || ctr_read32(dst) != 0x10203040u ||
        ctr_read32(dst + 4u) != 0xCCCCCC50u)
        return RL_PENDING;
    ctr_write32(src, 0x718293A4u);
    ctr_write32(tls, 0x10002u);
    ctr_write32(tls + 4u, ipc_static_desc(3, 4));
    ctr_write32(tls + 8u, src);
    c->r[2] = 0;
    c->r[3] = server;
    if (svc(c, 0x4F) || c->r[0] != CTR_OK)
        return RL_PENDING;
    return (uint64_t)svc(c, 0x09);
}

static uint64_t ipc_static_client(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    const uint32_t src = LOG + 0x980u, dst = LOG + 0x990u;
    const uint32_t tls = ctr_cmdbuf(ctr_self(c));
    const bool short_slot = ctr_read32(LOG + 0x954u) != 0;
    if (svc(c, 0x49) || c->r[0] != CTR_OK)
        return RL_PENDING;
    const uint32_t client = c->r[2];
    c->r[0] = 0x28;
    c->r[2] = c->r[1];
    c->r[1] = TEXT + 0xE00u;
    c->r[3] = CTR_STACK_TOP - CTR_PAGE;
    c->r[4] = 0;
    if (svc(c, 0x08) || c->r[0] != CTR_OK)
        return RL_PENDING;
    ipc_static_slot(ctr_self(c), 4, dst, short_slot ? 2 : 4);
    ctr_write32(dst, 0x5A5A5A5Au);
    ctr_write32(src, 0x10203040u);
    ctr_write32(src + 4u, 0xEEEEEE50u);
    ctr_write32(tls, 0x10002u);
    ctr_write32(tls + 4u, ipc_static_desc(5, 15));
    ctr_write32(tls + 8u, src);
    c->r[0] = client;
    if (svc(c, 0x32) || c->r[0] != CTR_OK ||
        ctr_read32(tls) != 0x10002u || ctr_read32(tls + 4u) != ipc_static_desc(3, 4) ||
        ctr_read32(tls + 8u) != dst || ctr_read32(dst) != 0x5A8293A4u ||
        ctr_read32(src) != 0x10203040u || ctr_read32(src + 4u) != 0xEEEEEE50u)
        return RL_PENDING;
    log_ch('B');
    return (uint64_t)svc(c, 0x03);
}

static uint32_t ipc_mapped_source(uint32_t id) { return LOG + 0xA24u + 16u * id; }
static uint32_t ipc_mapped_desc(uint32_t id) { return 0x4Au + 2u * id; }

static uint64_t ipc_mapped_client(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    uint32_t id = c->r[0], addr = ipc_mapped_source(id), desc = ipc_mapped_desc(id);
    uint32_t tls = ctr_cmdbuf(ctr_self(c));
    ctr_write32(addr - 4, 0xAABBCCDDu);
    ctr_write32(addr, 0x12340000u + id);
    ctr_write32(addr + 4, 0xDDCCBBAAu);
    ctr_write32(tls, 0x00010042u);
    ctr_write32(tls + 4, id);
    ctr_write32(tls + 8, desc);
    ctr_write32(tls + 12, addr);
    c->r[0] = ctr_read32(LOG + 0xA00u + (id == 2 ? 4u : 0u));
    if (svc(c, 0x32) || c->r[0] != CTR_OK || ctr_read32(tls) != 0x00010042u ||
        ctr_read32(tls + 4) != 100u + id || ctr_read32(tls + 8) != desc ||
        ctr_read32(addr - 4) != 0xAABBCCDDu || ctr_read32(addr + 4) != 0xDDCCBBAAu ||
        ctr_read32(addr) != (id ? 0x56780000u : 0x12340000u) + id)
        return RL_PENDING;
    ctr_write32(LOG + 0xAA0u + 4u * id, 1);
    return (uint64_t)svc(c, 0x09);
}

static bool ipc_mapped_receive(rl_ctx *c, uint32_t handles, uint32_t id, uint32_t *mapped)
{
    c->r[1] = handles;
    c->r[2] = 1;
    c->r[3] = 0;
    if (svc(c, 0x4F) || c->r[0] != CTR_OK || c->r[1] != 0)
        return false;
    uint32_t tls = ctr_cmdbuf(ctr_self(c));
    uint32_t addr = ctr_read32(tls + 12), src = ipc_mapped_source(id);
    uint32_t page = addr & ~(CTR_PAGE - 1u);
    if (ctr_read32(tls) != 0x00010042u || ctr_read32(tls + 4) != id ||
        ctr_read32(tls + 8) != ipc_mapped_desc(id) || addr < 0x04001000u || addr >= 0x08000000u ||
        (addr & (CTR_PAGE - 1u)) != (src & (CTR_PAGE - 1u)) ||
        ctr_mem_ok(page - CTR_PAGE, 1, false) || ctr_mem_ok(page + CTR_PAGE, 1, false) ||
        ctr_read32(addr) != 0x12340000u + id || ctr_read32(src) != 0x12340000u + id ||
        !ctr_mem_ok(addr, 4, true))
        return false;
    *mapped = addr;
    ctr_write32(addr, 0x56780000u + id);
    return ctr_read32(src) == 0x12340000u + id;
}

static bool ipc_mapped_reply(rl_ctx *c, uint32_t server, uint32_t id, uint32_t mapped)
{
    uint32_t tls = ctr_cmdbuf(ctr_self(c));
    ctr_write32(tls, 0x00010042u);
    ctr_write32(tls + 4, 100u + id);
    ctr_write32(tls + 8, ipc_mapped_desc(id));
    ctr_write32(tls + 12, mapped);
    c->r[2] = 0;
    c->r[3] = server;
    return svc(c, 0x4F) == RL_OK && c->r[0] == CTR_OK && !ctr_mem_ok(mapped, 1, false);
}

static uint64_t ipc_mapped_server(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    uint32_t handles = LOG + 0xA08u, server[2], workers[3], first, other, next;
    for (uint32_t i = 0; i < 2; i++) {
        if (svc(c, 0x49) || c->r[0] != CTR_OK)
            return RL_PENDING;
        server[i] = c->r[1];
        ctr_write32(LOG + 0xA00u + i * 4u, c->r[2]);
        ctr_write32(handles + i * 4u, server[i]);
    }
    for (uint32_t i = 0; i < 3; i++) {
        c->r[0] = 0x28;
        c->r[1] = TEXT + 0xF40u;
        c->r[2] = i;
        c->r[3] = CTR_STACK_TOP - (i + 1u) * CTR_PAGE;
        c->r[4] = 0;
        if (svc(c, 0x08) || c->r[0] != CTR_OK)
            return RL_PENDING;
        workers[i] = c->r[1];
    }
    if (!ipc_mapped_receive(c, handles, 0, &first) || !ipc_mapped_receive(c, handles + 4, 2, &other) ||
        first == other || !ipc_mapped_reply(c, server[1], 2, other) || ctr_read32(first) != 0x56780000u ||
        !ipc_mapped_reply(c, server[0], 0, first) || !ipc_mapped_receive(c, handles, 1, &next) ||
        !ipc_mapped_reply(c, server[0], 1, next))
        return RL_PENDING;
    for (uint32_t i = 0; i < 3; i++) {
        c->r[0] = workers[i];
        c->r[2] = 100000000u;
        c->r[3] = 0;
        if (svc(c, 0x24) || c->r[0] != CTR_OK || ctr_read32(LOG + 0xAA0u + 4u * i) != 1)
            return RL_PENDING;
    }
    log_ch('M');
    return (uint64_t)svc(c, 0x03);
}

static uint64_t ipc_shared_pages_client(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    const uint32_t src = ctr_read32(LOG + 0xABCu), length = 2u * CTR_PAGE;
    uint32_t tls = ctr_cmdbuf(ctr_self(c));
    ctr_write32(tls, 0x00010002u);
    ctr_write32(tls + 4u, (length << 4) | 0xEu);
    ctr_write32(tls + 8u, src);
    if (svc(c, 0x32) || c->r[0] != CTR_OK || ctr_read32(tls) != 0x00010002u ||
        ctr_read32(tls + 4u) != ((length << 4) | 0xEu) || ctr_read32(tls + 8u) != ctr_read32(LOG + 0xAB8u) ||
        ctr_read32(src) != 0x456789ABu || ctr_read32(src + length - 4u) != 0x12345678u)
        return RL_PENDING;
    ctr_write32(LOG + 0xAB0u, 1);
    return (uint64_t)svc(c, 0x09);
}

static uint64_t ipc_complete_pages_server(rl_ctx *c, uint32_t base)
{
    const bool shared = base == CTR_SHARED_BASE;
    const uint32_t src = base + CTR_PAGE, length = 2u * CTR_PAGE;
    const uint32_t list = LOG + 0xAB4u;
    if (shared) {
        c->r[0] = 3;
        c->r[1] = 0;
        c->r[2] = 3u * CTR_PAGE;
        c->r[3] = 3;
        if (svc(c, 0x1E) || c->r[0] != CTR_OK)
            return RL_PENDING;
        c->r[0] = c->r[1];
        c->r[1] = CTR_SHARED_BASE;
        c->r[2] = 3;
        if (svc(c, 0x1F) || c->r[0] != CTR_OK)
            return RL_PENDING;
    } else if (base == CTR_HEAP_BASE) {
        c->r[0] = 3;
        c->r[1] = base;
        c->r[2] = 0;
        c->r[3] = 3u * CTR_PAGE;
        c->r[4] = 3;
        if (svc(c, 0x01) || c->r[0] != CTR_OK || c->r[1] != base)
            return RL_PENDING;
    }
    ctr_write32(LOG + 0xABCu, src);
    ctr_write32(src - 4u, 0xDEADBEEFu);
    ctr_write32(src, 0xBADC0DEu);
    ctr_write32(src + length - 4u, 0xABCDEF01u);
    if (svc(c, 0x49) || c->r[0] != CTR_OK)
        return RL_PENDING;
    uint32_t server = c->r[1];
    ctr_write32(list, server);
    c->r[0] = 0x28;
    c->r[1] = TEXT + 0xFA0u;
    c->r[3] = CTR_STACK_TOP - CTR_PAGE;
    c->r[4] = 0;
    if (svc(c, 0x08) || c->r[0] != CTR_OK)
        return RL_PENDING;
    uint32_t worker = c->r[1];
    c->r[1] = list;
    c->r[2] = 1;
    c->r[3] = 0;
    if (svc(c, 0x4F) || c->r[0] != CTR_OK || c->r[1] != 0)
        return RL_PENDING;
    uint32_t tls = ctr_cmdbuf(ctr_self(c)), dst = ctr_read32(tls + 8u), q[4];
    if (ctr_read32(tls) != 0x00010002u || ctr_read32(tls + 4u) != ((length << 4) | 0xEu) ||
        dst < 0x04001000u || dst >= CTR_HEAP_BASE - length || (dst & (CTR_PAGE - 1u)) ||
        ctr_mem_ok(dst - CTR_PAGE, 1, false) || ctr_mem_ok(dst + length, 1, false) ||
        ctr_query_memory(dst, q) != CTR_OK || q[2] != 3 ||
        ctr_read32(dst) != 0xBADC0DEu || ctr_read32(dst + length - 4u) != 0xABCDEF01u)
        return RL_PENDING;
    ctr_write32(dst, 0x456789ABu);
    ctr_write32(src + length - 4u, 0x12345678u);
    if (ctr_read32(src) != 0x456789ABu || ctr_read32(dst + length - 4u) != 0x12345678u ||
        ctr_read32(src - 4u) != 0xDEADBEEFu || ctr_query_memory(src, q) != CTR_OK || q[2] != 3 ||
        q[3] != (shared ? CTR_MS_SHARED : CTR_MS_PRIVATE))
        return RL_PENDING;
    ctr_write32(LOG + 0xAB8u, dst);
    ctr_lock();
    ctr_p.vm_ready = false;
    uint32_t close_result = ctr_handle_close(server);
    ctr_p.vm_ready = true;
    ctr_guest_session *pending = ctr_handle_kind(ctr_self(c), server, CTR_K_GUEST_SERVER);
    bool retained = close_result == CTR_INVALID_ADDRESS_STATE && pending && pending->mapped_count == 1;
    ctr_unlock();
    if (!retained)
        return RL_PENDING;
    c->r[2] = 0;
    c->r[3] = server;
    if (svc(c, 0x4F) || c->r[0] != CTR_OK || ctr_mem_ok(dst, 1, false) ||
        ctr_mem_ok(dst + length - 1u, 1, false) || !ctr_mem_ok(src, length, true))
        return RL_PENDING;
    c->r[0] = worker;
    c->r[2] = 100000000u;
    c->r[3] = 0;
    if (svc(c, 0x24) || c->r[0] != CTR_OK || ctr_read32(LOG + 0xAB0u) != 1)
        return RL_PENDING;
    log_ch('S');
    return (uint64_t)svc(c, 0x03);
}

static uint64_t ipc_shared_pages_server(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    return ipc_complete_pages_server(c, CTR_SHARED_BASE);
}

static uint64_t ipc_private_pages_server(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    return ipc_complete_pages_server(c, IPC_PRIVATE_TEST);
}

static uint64_t ipc_stack_pages_server(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    return ipc_complete_pages_server(c, CTR_STACK_TOP - 0x9000u);
}

static uint64_t ipc_heap_pages_server(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    return ipc_complete_pages_server(c, CTR_HEAP_BASE);
}

static uint64_t timer_waiter(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    uint32_t args = c->r[0];
    uint32_t timer = ctr_read32(args), gate = ctr_read32(args + 4u);
    if (gate) {
        c->r[0] = 2000000000u;
        c->r[1] = args;
        c->r[2] = 2;
        c->r[3] = 1;
        c->r[4] = 0;
    } else {
        c->r[0] = timer;
        c->r[2] = 2000000000u;
        c->r[3] = 0;
    }
    if (svc(c, gate ? 0x25 : 0x24))
        return RL_PENDING;
    ctr_write32(args + 8u, c->r[0]);
    return svc(c, 0x09) ? RL_PENDING : RL_OK;
}

static uint32_t ipc_mixed_source(void) { return IPC_PRIVATE_TEST + CTR_PAGE - 4u; }
static uint32_t ipc_mixed_desc(void) { return ((CTR_PAGE + 8u) << 4) | 0xEu; }

static uint64_t ipc_mixed_client(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    uint32_t src = ipc_mixed_source(), tls = ctr_cmdbuf(ctr_self(c));
    ctr_write32(tls, 0x10002u);
    ctr_write32(tls + 4u, ipc_mixed_desc());
    ctr_write32(tls + 8u, src);
    if (svc(c, 0x32) || c->r[0] != CTR_OK || ctr_read32(tls) != 0x10002u ||
        ctr_read32(tls + 4u) != ipc_mixed_desc() || ctr_read32(tls + 8u) != ctr_read32(LOG + 0xAD0u) ||
        ctr_read32(src - 4u) != 0xAC0u || ctr_read32(src) != 0x11u || ctr_read32(src + 4u) != 0x22u ||
        ctr_read32(src + CTR_PAGE) != 0x33u || ctr_read32(src + CTR_PAGE + 4u) != 0x44u ||
        ctr_read32(src + CTR_PAGE + 8u) != 0xAC1u)
        return RL_PENDING;
    ctr_write32(LOG + 0xAD4u, 1);
    return (uint64_t)svc(c, 0x09);
}

#if defined(__linux__) && !defined(__ANDROID__)
enum ipc_map_fault { IPC_FAULT_NONE, IPC_FAULT_RETAG, IPC_FAULT_TAIL_READ };
static enum ipc_map_fault ipc_fault;
#endif

static uint64_t ipc_mixed_server(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    uint32_t src = ipc_mixed_source();
    ctr_write32(src - 4u, 0xAC0u);
    ctr_write32(src, 1);
    ctr_write32(src + 4u, 2);
    ctr_write32(src + CTR_PAGE, 3);
    ctr_write32(src + CTR_PAGE + 4u, 4);
    ctr_write32(src + CTR_PAGE + 8u, 0xAC1u);
    if (svc(c, 0x49) || c->r[0] != CTR_OK)
        return RL_PENDING;
    uint32_t server = c->r[1];
    ctr_write32(LOG + 0xAD8u, server);
    c->r[0] = 0x28;
    c->r[1] = TEXT + 0xFECu;
    c->r[3] = CTR_STACK_TOP - CTR_PAGE;
    c->r[4] = 0;
    if (svc(c, 0x08) || c->r[0] != CTR_OK)
        return RL_PENDING;
    uint32_t worker = c->r[1];
    c->r[1] = LOG + 0xAD8u;
    c->r[2] = 1;
    c->r[3] = 0;
#if defined(__linux__) && !defined(__ANDROID__)
    if (ipc_fault != IPC_FAULT_NONE) {
        if (svc(c, 0x4F) == RL_PENDING && ctr_p.exit_code == RL_EXIT_SOFTWARE && ipc_fault == IPC_FAULT_NONE &&
            !ctr_mem_ok(0x04001000u, 1, false) && !ctr_mem_ok(0x04002000u, 1, false) &&
            !ctr_mem_ok(0x04003000u, 1, false))
            log_ch('E');
        return RL_PENDING;
    }
#endif
    if (svc(c, 0x4F) || c->r[0] != CTR_OK || c->r[1] != 0)
        return RL_PENDING;
    uint32_t tls = ctr_cmdbuf(ctr_self(c)), dst = ctr_read32(tls + 8u);
    uint32_t page = dst & ~(CTR_PAGE - 1u);
    if (ctr_read32(tls) != 0x10002u || ctr_read32(tls + 4u) != ipc_mixed_desc() ||
        dst < 0x04001000u || dst >= CTR_HEAP_BASE - 3u * CTR_PAGE || (dst & (CTR_PAGE - 1u)) != CTR_PAGE - 4u ||
        ctr_mem_ok(page - CTR_PAGE, 1, false) || ctr_mem_ok(page + 3u * CTR_PAGE, 1, false) ||
        ctr_read32(dst - 4u) != 0 || ctr_read32(dst + CTR_PAGE + 8u) != 0 ||
        ctr_read32(dst) != 1 || ctr_read32(dst + 4u) != 2 ||
        ctr_read32(dst + CTR_PAGE) != 3 || ctr_read32(dst + CTR_PAGE + 4u) != 4)
        return RL_PENDING;
    ctr_write32(dst - 4u, 0xB00u);
    ctr_write32(dst, 0x11u);
    ctr_write32(dst + 4u, 0x22u);
    ctr_write32(src + CTR_PAGE, 0x33u);
    ctr_write32(dst + CTR_PAGE + 4u, 0x44u);
    ctr_write32(dst + CTR_PAGE + 8u, 0xB01u);
    if (ctr_read32(src) != 1 || ctr_read32(src + 4u) != 0x22u ||
        ctr_read32(dst + CTR_PAGE) != 0x33u || ctr_read32(src + CTR_PAGE + 4u) != 4)
        return RL_PENDING;
    ctr_write32(LOG + 0xAD0u, dst);
    c->r[2] = 0;
    c->r[3] = server;
    if (svc(c, 0x4F) || c->r[0] != CTR_OK || ctr_mem_ok(page, 1, false) ||
        ctr_mem_ok(page + CTR_PAGE, 1, false) || ctr_mem_ok(page + 2u * CTR_PAGE, 1, false))
        return RL_PENDING;
    c->r[0] = worker;
    c->r[2] = 100000000u;
    c->r[3] = 0;
    if (svc(c, 0x24) || c->r[0] != CTR_OK || ctr_read32(LOG + 0xAD4u) != 1)
        return RL_PENDING;
    log_ch('X');
    return (uint64_t)svc(c, 0x03);
}

static uint64_t mutex_probe_worker(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    const uint32_t args = c->r[0], own = ctr_read32(args), wait = ctr_read32(args + 4u);
    if (own) {
        c->r[0] = own;
        c->r[2] = c->r[3] = 0;
        if (svc(c, 0x24) || c->r[0] != CTR_OK)
            return RL_PENDING;
    }
    c->r[0] = wait;
    c->r[2] = ctr_read32(args + 8u);
    c->r[3] = ctr_read32(args + 12u);
    if (svc(c, 0x24))
        return RL_PENDING;
    ctr_write32(args + 16u, c->r[0]);
    return (uint64_t)svc(c, 0x09);
}

static uint32_t probe_linear(rl_ctx *c, uint32_t op, uint32_t at, uint32_t pages, uint32_t perm)
{
    c->r[0] = op;
    c->r[1] = at;
    c->r[2] = 0;
    c->r[3] = pages * CTR_PAGE;
    c->r[4] = perm;
    return svc(c, 0x01) == RL_OK ? c->r[0] : UINT32_MAX;
}

static uint64_t probe_new_prod_memory(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    uint32_t report = LOG + 0x100u;
    uint32_t last = 0x37BFF000u, end = 0x37C00000u;
    const uint32_t config_offsets[] = { 0x30, 0x40, 0x44, 0x48 };
    for (uint32_t i = 0; i < 4; ++i)
        ctr_write32(report + i * 4u, ctr_read32(CTR_CONFIG_MEM + config_offsets[i]));
    c->r[1] = CTR_CUR_PROCESS;
    c->r[2] = 20;
    if (svc(c, 0x2B) != RL_OK || c->r[0] != CTR_OK)
        return RL_PENDING;
    ctr_write32(report + 0x10u, c->r[1]);
    ctr_write32(report + 0x14u, c->r[2]);
    c->r[1] = CTR_CUR_PROCESS;
    if (svc(c, 0x38) != RL_OK || c->r[0] != CTR_OK)
        return RL_PENDING;
    uint32_t limit = c->r[1];
    ctr_write32(report + 0x38u, 1);
    c->r[0] = report + 0x18u;
    c->r[1] = limit;
    c->r[2] = report + 0x38u;
    c->r[3] = 1;
    if (svc(c, 0x39) != RL_OK || c->r[0] != CTR_OK)
        return RL_PENDING;
    ctr_write32(report + 0x20u, probe_linear(c, 0x10003u, 0, 1, 3));
    ctr_write32(report + 0x24u, c->r[1]);
    uint32_t result = probe_linear(c, 0x10003u, last, 1, 3);
    ctr_write32(report + 0x28u, result);
    if (result == CTR_OK) {
        ctr_write32(last + CTR_PAGE - 4, 0x1243ABCDu);
        ctr_write32(report + 0x2Cu, ctr_read32(last + CTR_PAGE - 4));
        ctr_write32(report + 0x30u, probe_linear(c, 6, last, 1, 1));
        ctr_write32(report + 0x34u, probe_linear(c, 1, last, 1, 0));
    }
    ctr_write32(report + 0x3Cu, probe_linear(c, 0x10003u, last, 2, 3));
    ctr_write32(report + 0x40u, probe_linear(c, 0x10003u, end, 1, 3));
    ctr_write32(report + 0x44u, probe_linear(c, 0x10003u, 0x3E000000u, 1, 3));
    ctr_write32(report + 0x48u, 0x3D500001u);
    return svc(c, 0x03) == RL_OK ? RL_OK : RL_PENDING;
}

static const rl_fn_entry g_fns[] = {
    { TEXT + 0x000u, 4, RL_FN_MAY_UNWIND, main_wait },
    { TEXT + 0x100u, 4, RL_FN_MAY_UNWIND, thread_b },
    { TEXT + 0x200u, 4, RL_FN_MAY_UNWIND, main_arbiter },
    { TEXT + 0x300u, 4, RL_FN_MAY_UNWIND, main_returns },
    { TEXT + 0x400u, 4, RL_FN_MAY_UNWIND, main_reacquires_abandoned_mutex },
    { TEXT + 0x500u, 4, RL_FN_MAY_UNWIND, worker_leaves_mutex_locked },
    { TEXT + 0x600u, 4, RL_FN_MAY_UNWIND, ipc_client },
    { TEXT + 0x700u, 4, RL_FN_MAY_UNWIND, ipc_server },
    { TEXT + 0x800u, 4, RL_FN_MAY_UNWIND, ipc_client_wait_set },
    { TEXT + 0x900u, 4, RL_FN_MAY_UNWIND, ipc_server_wait_set },
    { TEXT + 0xA00u, 4, RL_FN_MAY_UNWIND, ipc_queue_client },
    { TEXT + 0xB00u, 4, RL_FN_MAY_UNWIND, ipc_queue_server },
    { TEXT + 0xC00u, 4, RL_FN_MAY_UNWIND, ipc_handles_server },
    { TEXT + 0xD00u, 4, RL_FN_MAY_UNWIND, ipc_handles_client },
    { TEXT + 0xE00u, 4, RL_FN_MAY_UNWIND, ipc_static_server },
    { TEXT + 0xF00u, 4, RL_FN_MAY_UNWIND, ipc_static_client },
    { TEXT + 0xF40u, 4, RL_FN_MAY_UNWIND, ipc_mapped_client },
    { TEXT + 0xF60u, 4, RL_FN_MAY_UNWIND, timer_waiter },
    { TEXT + 0xF80u, 4, RL_FN_MAY_UNWIND, ipc_mapped_server },
    { TEXT + 0xFA0u, 4, RL_FN_MAY_UNWIND, ipc_shared_pages_client },
    { TEXT + 0xFC0u, 4, RL_FN_MAY_UNWIND, ipc_shared_pages_server },
    { TEXT + 0xFE0u, 4, RL_FN_MAY_UNWIND, ipc_private_pages_server },
    { TEXT + 0xFE4u, 4, RL_FN_MAY_UNWIND, ipc_stack_pages_server },
    { TEXT + 0xFE8u, 4, RL_FN_MAY_UNWIND, ipc_heap_pages_server },
    { TEXT + 0xFECu, 4, RL_FN_MAY_UNWIND, ipc_mixed_client },
    { TEXT + 0xFF0u, 4, RL_FN_MAY_UNWIND, ipc_mixed_server },
    { TEXT + 0xFF4u, 4, RL_FN_MAY_UNWIND, mutex_probe_worker },
    { TEXT + 0xFF8u, 4, RL_FN_MAY_UNWIND, probe_new_prod_memory },
};

/** @brief A fresh process with the code set above and its lifted functions in the dispatch table. */
static bool boot_memory_profile(uint32_t segments, bool new_prod)
{
    static const rl_guest_desc guest = { .name = "3ds-test", .page_size = CTR_PAGE, .address_bits = 32, .tick_hz = CTR_TICK_HZ };
    if (rl_core_init(&guest, rl_arm32_cpu()) != 0)
        return false;
    rl_units_reset();
    static rl_unit u;
    memset(&u, 0, sizeof u);
    u.abi_version = RL_ABI_VERSION;
    u.ctx_size = sizeof(rl_ctx);
    u.fn_count = (uint32_t)(sizeof g_fns / sizeof g_fns[0]);
    u.fns = g_fns;
    u.name = "3ds-test";
    const rl_unit *list[] = { &u };
    if (rl_units_register(list, 1) != 0)
        return false;
    if (new_prod)
        ctr_process_init_new_prod();
    else
        ctr_process_init();
    if (ctr_mem_init(g_segs, segments, 0x10000) != 0)
        return false;
    rl_set_mem_base(ctr_p.vm.base);
    return true;
}

static bool boot_segments(uint32_t segments) { return boot_memory_profile(segments, false); }

static bool boot(void) { return boot_segments(2); }

TEST(new_prod_linear_aperture_is_not_application_memory)
{
    if (!T_FIXTURE(boot_memory_profile(2, true)))
        return;
    CHECK_EQ(ctr_linear_from_phys(0x27FFFFFFu, 1), 0x37FFFFFFu);
    CHECK_EQ(ctr_linear_from_phys(0x28000000u, 1), 0x38000000u);
    CHECK_EQ(ctr_linear_from_phys(0x2FFFFFFCu, 4), 0x3FFFFFFCu);
    CHECK_EQ(ctr_linear_from_phys(0x2FFFFFFCu, 5), 0u);
    CHECK_EQ(ctr_linear_from_phys(0x30000000u, 1), 0u);
    CHECK_EQ(ctr_linear_to_phys(0x3FFFFFFFu), 0x2FFFFFFFu);
    CHECK_EQ(ctr_linear_to_phys(0x40000000u), 0u);
    uint32_t code = UINT32_MAX;
    CHECK_EQ(ctr_run_main(TEXT + 0xFF8u, 0x30, &code), 0);
    CHECK_EQ(code, 0);
    uint32_t report = LOG + 0x100u;
    CHECK_EQ(ctr_read32(report + 0x48u), 0x3D500001u);
    CHECK_EQ(ctr_read32(report + 0x00u), 6u);
    CHECK_EQ(ctr_read32(report + 0x04u), 0x07C00000u);
    CHECK_EQ(ctr_read32(report + 0x08u), 0x06400000u);
    CHECK_EQ(ctr_read32(report + 0x0Cu), 0x02000000u);
    CHECK_EQ(ctr_read32(report + 0x10u), 0xF0000000u);
    CHECK_EQ(ctr_read32(report + 0x14u), 0u);
    CHECK_EQ(ctr_read32(report + 0x18u), 0x07C00000u);
    CHECK_EQ(ctr_read32(report + 0x1Cu), 0u);
    CHECK_EQ(ctr_read32(report + 0x20u), CTR_OK);
    CHECK_EQ(ctr_read32(report + 0x24u), 0x30000000u);
    CHECK_EQ(ctr_read32(report + 0x28u), CTR_OK);
    CHECK_EQ(ctr_read32(report + 0x2Cu), 0x1243ABCDu);
    CHECK_EQ(ctr_read32(report + 0x30u), CTR_OK);
    CHECK_EQ(ctr_read32(report + 0x34u), CTR_OK);
    CHECK_EQ(ctr_read32(report + 0x3Cu), CTR_INVALID_ADDRESS);
    CHECK_EQ(ctr_read32(report + 0x40u), CTR_INVALID_ADDRESS);
    CHECK_EQ(ctr_read32(report + 0x44u), CTR_INVALID_ADDRESS);
}

/** @brief A thread that never runs, whose context makes SVCs from the test's own host thread. */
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

TEST(config_memory_and_shared_page_describe_the_console)
{
    if (!T_FIXTURE(boot()))
        return;
    CHECK_EQ(ctr_read32(CTR_CONFIG_MEM), 0x02390000u);
    CHECK_EQ(ctr_read32(CTR_CONFIG_MEM + 0x40u), 0x04000000u);
    CHECK_EQ(ctr_read32(CTR_CONFIG_MEM + 0x60u), 0x02390000u);
    uint8_t hw = 0;
    CHECK(ctr_read(CTR_SHARED_PAGE + 4u, &hw, 1));
    CHECK_EQ(hw, 1);
    CHECK_EQ(ctr_read32(CTR_SHARED_PAGE + 0x30u), (uint32_t)CTR_TICK_HZ);
    uint64_t ms = ctr_read32(CTR_SHARED_PAGE + 0x20u) | (uint64_t)ctr_read32(CTR_SHARED_PAGE + 0x24u) << 32;
    CHECK(ms > 3900000000000ull);
    CHECK(!ctr_mem_ok(CTR_CONFIG_MEM, 4, true));
}

TEST(query_memory_names_code_stack_and_free_space)
{
    if (!T_FIXTURE(boot()))
        return;
    uint32_t m[4];
    CHECK_EQ(ctr_query_memory(TEXT + 0x10u, m), CTR_OK);
    CHECK_EQ(m[0], TEXT);
    CHECK_EQ(m[1], 0x1000u);
    CHECK_EQ(m[2], CTR_PERM_R | CTR_PERM_X);
    CHECK_EQ(m[3], CTR_MS_CODE);
    CHECK_EQ(ctr_query_memory(CTR_STACK_TOP - 4u, m), CTR_OK);
    CHECK_EQ(m[0], CTR_STACK_TOP - 0x10000u);
    CHECK_EQ(m[2], CTR_PERM_R | CTR_PERM_W);
    CHECK_EQ(m[3], CTR_MS_PRIVATE);
    CHECK_EQ(ctr_query_memory(CTR_HEAP_BASE, m), CTR_OK);
    CHECK_EQ(m[3], CTR_MS_FREE);
    CHECK(!ctr_mem_ok(TEXT, 4, true));
}

TEST(control_memory_allocates_the_heap_and_the_linear_heap)
{
    if (!T_FIXTURE(boot()))
        return;
    uint32_t a = 0, m[4];
    CHECK_EQ(ctr_control_memory(3, CTR_HEAP_BASE, 0, 0x10000, 3, &a), CTR_OK);
    CHECK_EQ(a, CTR_HEAP_BASE);
    CHECK_EQ(ctr_control_memory(3, CTR_HEAP_BASE, 0, 0x1000, 3, &a), CTR_INVALID_ADDRESS);
    CHECK_EQ(ctr_control_memory(3, CTR_HEAP_BASE + 1u, 0, 0x1000, 3, &a), CTR_INVALID_ADDRESS);
    CHECK_EQ(ctr_control_memory(3, CTR_HEAP_BASE + 0x10000u, 0, 0x800, 3, &a), CTR_INVALID_SIZE);
    CHECK_EQ(ctr_control_memory(0x10003, 0, 0, 0x2000, 3, &a), CTR_OK);
    CHECK_EQ(a, CTR_LINEAR_BASE);
    CHECK_EQ(ctr_control_memory(0x10003, 0, 0, 0x1000, 3, &a), CTR_OK);
    CHECK_EQ(a, CTR_LINEAR_BASE + 0x2000u);
    CHECK_EQ(ctr_query_memory(CTR_LINEAR_BASE, m), CTR_OK);
    CHECK_EQ(m[3], CTR_MS_CONTINUOUS);
    ctr_write32(CTR_HEAP_BASE + 0x100u, 0x12345678u);
    CHECK_EQ(ctr_read32(CTR_HEAP_BASE + 0x100u), 0x12345678u);
    CHECK_EQ(ctr_control_memory(6, CTR_HEAP_BASE, 0, 0x1000, 1, &a), CTR_OK);
    CHECK(!ctr_mem_ok(CTR_HEAP_BASE, 4, true));
    CHECK(ctr_mem_ok(CTR_HEAP_BASE + 0x1000u, 4, true));
    CHECK_EQ(ctr_control_memory(1, CTR_HEAP_BASE, 0, 0x10000, 0, &a), CTR_OK);
    CHECK_EQ(ctr_query_memory(CTR_HEAP_BASE, m), CTR_OK);
    CHECK_EQ(m[3], CTR_MS_FREE);
    CHECK_EQ(ctr_control_memory(3, CTR_HEAP_BASE, 0, 0x07000000u, 3, &a), CTR_OUT_OF_MEMORY);
    CHECK_EQ(ctr_control_memory(9, CTR_HEAP_BASE, 0, 0x1000, 3, &a), CTR_INVALID_COMBINATION);
}

TEST(a_closed_handle_names_nothing)
{
    if (!T_FIXTURE(boot()))
        return;
    ctr_event *e = ctr_obj_new(CTR_K_EVENT, sizeof *e);
    uint32_t h1 = 0, h2 = 0;
    CHECK_EQ(ctr_handle_add(&e->o, &h1), CTR_OK);
    CHECK_EQ(ctr_handle_add(&e->o, &h2), CTR_OK);
    CHECK(h1 != h2);
    CHECK(ctr_handle_kind(NULL, h1, CTR_K_EVENT) == e);
    CHECK(ctr_handle_kind(NULL, h1, CTR_K_MUTEX) == NULL);
    CHECK_EQ(ctr_handle_close(h1), CTR_OK);
    CHECK(ctr_handle_get(NULL, h1) == NULL);
    CHECK_EQ(ctr_handle_close(h1), CTR_INVALID_HANDLE);
    uint32_t h3 = 0;
    CHECK_EQ(ctr_handle_add(&e->o, &h3), CTR_OK);
    CHECK((h3 & 0x7FFFu) == (h1 & 0x7FFFu));
    CHECK(h3 != h1);
    CHECK(ctr_handle_get(NULL, CTR_CUR_PROCESS) == &ctr_p.o);
    ctr_obj_unref(&e->o);
}

TEST(sync_objects_svcs_follow_horizon)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    CHECK(c);
    c->r[1] = 1;
    CHECK_EQ(svc(c, 0x13), RL_OK);
    CHECK_EQ(c->r[0], CTR_OK);
    uint32_t mutex = c->r[1];
    c->r[0] = mutex;
    c->r[2] = 0;
    c->r[3] = 0;
    CHECK_EQ(svc(c, 0x24), RL_OK);
    CHECK_EQ(c->r[0], CTR_OK);
    c->r[0] = mutex;
    CHECK_EQ(svc(c, 0x14), RL_OK);
    CHECK_EQ(c->r[0], CTR_OK);
    c->r[0] = mutex;
    CHECK_EQ(svc(c, 0x14), RL_OK);
    CHECK_EQ(c->r[0], CTR_OK);
    c->r[0] = mutex;
    CHECK_EQ(svc(c, 0x14), RL_OK);
    CHECK_EQ(c->r[0], CTR_NOT_OWNER);
    c->r[1] = 1;
    c->r[2] = 2;
    CHECK_EQ(svc(c, 0x15), RL_OK);
    uint32_t sem = c->r[1];
    c->r[1] = sem;
    c->r[2] = 2;
    CHECK_EQ(svc(c, 0x16), RL_OK);
    CHECK_EQ(c->r[0], CTR_LIMIT);
    c->r[1] = sem;
    c->r[2] = 1;
    CHECK_EQ(svc(c, 0x16), RL_OK);
    CHECK_EQ(c->r[0], CTR_OK);
    CHECK_EQ(c->r[1], 1);
    c->r[1] = CTR_RESET_ONESHOT;
    CHECK_EQ(svc(c, 0x17), RL_OK);
    uint32_t ev = c->r[1];
    c->r[0] = ev;
    c->r[2] = 0;
    c->r[3] = 0;
    CHECK_EQ(svc(c, 0x24), RL_OK);
    CHECK_EQ(c->r[0], CTR_TIMEOUT);
    c->r[0] = ev;
    CHECK_EQ(svc(c, 0x18), RL_OK);
    uint32_t hs[2] = { rl_guest_order32(sem), rl_guest_order32(ev) };
    ctr_write(LOG + 0x100u, hs, sizeof hs);
    c->r[0] = 0;
    c->r[1] = LOG + 0x100u;
    c->r[2] = 2;
    c->r[3] = 1;
    c->r[4] = 0;
    CHECK_EQ(svc(c, 0x25), RL_OK);
    CHECK_EQ(c->r[0], CTR_OK);
    c->r[0] = ev;
    c->r[2] = 0;
    c->r[3] = 0;
    CHECK_EQ(svc(c, 0x24), RL_OK);
    CHECK_EQ(c->r[0], CTR_TIMEOUT);
    c->r[0] = 0x7777u;
    CHECK_EQ(svc(c, 0x23), RL_OK);
    CHECK_EQ(c->r[0], CTR_INVALID_HANDLE);
}

TEST(a_timer_fires_for_a_waiting_thread)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    CHECK(c);
    c->r[1] = CTR_RESET_ONESHOT;
    CHECK_EQ(svc(c, 0x1A), RL_OK);
    CHECK_EQ(c->r[0], CTR_OK);
    uint32_t tm = c->r[1];
    c->r[0] = tm;
    c->r[1] = 0;
    c->r[2] = 2000000u;
    c->r[3] = 0;
    c->r[4] = 0;
    CHECK_EQ(svc(c, 0x1B), RL_OK);
    CHECK_EQ(c->r[0], CTR_OK);
    uint64_t t0 = rl_clock_ns();
    c->r[0] = tm;
    c->r[2] = 0xFFFFFFFFu;
    c->r[3] = 0x7FFFFFFFu;
    CHECK_EQ(svc(c, 0x24), RL_OK);
    CHECK_EQ(c->r[0], CTR_OK);
    CHECK(rl_clock_ns() - t0 >= 1500000u);
    c->r[0] = tm;
    c->r[2] = 1000000u;
    c->r[3] = 0;
    CHECK_EQ(svc(c, 0x24), RL_OK);
    CHECK_EQ(c->r[0], CTR_TIMEOUT);
}

static int wait_timer(rl_ctx *c, uint32_t timer, uint32_t ns)
{
    c->r[0] = timer;
    c->r[2] = ns;
    c->r[3] = 0;
    return svc(c, 0x24);
}

static int set_timer_once(rl_ctx *c, uint32_t timer, uint64_t ns)
{
    c->r[0] = timer;
    c->r[1] = 0;
    c->r[2] = (uint32_t)ns;
    c->r[3] = (uint32_t)(ns >> 32);
    c->r[4] = 0;
    return svc(c, 0x1B);
}

static bool rearm_signaled_sticky_timer(rl_ctx *c, uint32_t *timer)
{
    c->r[1] = CTR_RESET_STICKY;
    if (svc(c, 0x1A) != RL_OK || c->r[0] != CTR_OK)
        return false;
    *timer = c->r[1];
    return set_timer_once(c, *timer, 0) == RL_OK && c->r[0] == CTR_OK &&
           wait_timer(c, *timer, 1000000000u) == RL_OK && c->r[0] == CTR_OK &&
           set_timer_once(c, *timer, 3600000000000ull) == RL_OK && c->r[0] == CTR_OK &&
           wait_timer(c, *timer, 0) == RL_OK && c->r[0] == CTR_OK;
}

static bool make_pending_timer_due_now(rl_ctx *c, uint32_t timer)
{
    ctr_lock();
    ctr_event *e = ctr_handle_kind(ctr_self(c), timer, CTR_K_TIMER);
    bool armed = e && e->due;
    if (armed) {
        e->due = rl_clock_ns();
        ctr_timers_kick();
    }
    ctr_unlock();
    return armed;
}

static void check_timer_control_bad_handles(rl_ctx *c, uint32_t op, uint32_t timer)
{
    c->r[0] = timer;
    CHECK_EQ(svc(c, 0x23), RL_OK);
    CHECK_EQ(c->r[0], CTR_OK);
    c->r[1] = CTR_RESET_STICKY;
    CHECK_EQ(svc(c, 0x17), RL_OK);
    CHECK_EQ(c->r[0], CTR_OK);
    uint32_t event = c->r[1];
    CHECK(event && event != timer);
    const uint32_t invalid[] = { 0, timer, event };
    for (size_t i = 0; i < sizeof invalid / sizeof invalid[0]; i++) {
        c->r[0] = invalid[i];
        CHECK_EQ(svc(c, op), RL_OK);
        CHECK_EQ(c->r[0], 0xD8E007F7u);
    }
}

TEST(cancel_timer_preserves_sticky_signal_and_disarms_expiry)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    CHECK(c);
    uint32_t timer;
    CHECK(rearm_signaled_sticky_timer(c, &timer));
    c->r[0] = timer;
    CHECK_EQ(svc(c, 0x1C), RL_OK);
    CHECK_EQ(c->r[0], CTR_OK);
    CHECK_EQ(wait_timer(c, timer, 0), RL_OK);
    uint32_t signal_after_cancel = c->r[0];
    CHECK_EQ(signal_after_cancel, CTR_OK);
    c->r[0] = timer;
    CHECK_EQ(svc(c, 0x1D), RL_OK);
    CHECK_EQ(c->r[0], CTR_OK);
    bool armed_after_cancel = make_pending_timer_due_now(c, timer);
    CHECK_EQ(wait_timer(c, timer, 20000000u), RL_OK);
    CHECK_EQ(c->r[0], CTR_TIMEOUT);
    CHECK(!armed_after_cancel);
    check_timer_control_bad_handles(c, 0x1C, timer);
}

TEST(clear_timer_removes_sticky_signal_and_keeps_expiry_armed)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    CHECK(c);
    uint32_t timer;
    CHECK(rearm_signaled_sticky_timer(c, &timer));
    c->r[0] = timer;
    CHECK_EQ(svc(c, 0x1D), RL_OK);
    CHECK_EQ(c->r[0], CTR_OK);
    CHECK_EQ(wait_timer(c, timer, 0), RL_OK);
    CHECK_EQ(c->r[0], CTR_TIMEOUT);
    bool armed_after_clear = make_pending_timer_due_now(c, timer);
    CHECK_EQ(wait_timer(c, timer, 1000000000u), RL_OK);
    uint32_t later_expiry_after_clear = c->r[0];
    CHECK_EQ(later_expiry_after_clear, CTR_OK);
    CHECK(armed_after_clear);
    check_timer_control_bad_handles(c, 0x1D, timer);
}

static uint32_t create_test_timer(rl_ctx *c, uint32_t mode)
{
    c->r[1] = mode;
    return svc(c, 0x1A) == RL_OK && c->r[0] == CTR_OK ? c->r[1] : 0;
}

static bool rearm_signaled_oneshot(rl_ctx *c, uint32_t timer)
{
    uint32_t witness = create_test_timer(c, CTR_RESET_STICKY);
    if (!witness || set_timer_once(c, timer, 3600000000000ull) != RL_OK || c->r[0] != CTR_OK ||
        set_timer_once(c, witness, 3600000000000ull) != RL_OK || c->r[0] != CTR_OK)
        return false;
    ctr_lock();
    ctr_event *e = ctr_handle_kind(ctr_self(c), timer, CTR_K_TIMER);
    ctr_event *w = ctr_handle_kind(ctr_self(c), witness, CTR_K_TIMER);
    bool armed = e && e->due && w && w->due;
    if (armed) {
        e->due = w->due = rl_clock_ns();
        ctr_timers_kick();
    }
    ctr_unlock();
    if (!armed || wait_timer(c, witness, 1000000000u) != RL_OK || c->r[0] != CTR_OK)
        return false;
    ctr_lock();
    bool pending = e->signaled && !e->due;
    ctr_unlock();
    return pending && set_timer_once(c, timer, 3600000000000ull) == RL_OK && c->r[0] == CTR_OK;
}

static uint32_t arm_periodic_pulse(rl_ctx *c)
{
    const uint64_t delay = 3600000000000ull;
    uint32_t timer = create_test_timer(c, CTR_RESET_PULSE);
    if (!timer)
        return 0;
    c->r[0] = timer;
    c->r[1] = c->r[2] = (uint32_t)delay;
    c->r[3] = c->r[4] = (uint32_t)(delay >> 32);
    return svc(c, 0x1B) == RL_OK && c->r[0] == CTR_OK ? timer : 0;
}

static rl_ctx *timer_waiter_caller(void)
{
    rl_ctx *c = caller();
    if (c) {
        ctr_lock();
        ctr_p.live++;
        ctr_unlock();
    }
    return c;
}

static uint32_t start_timer_waiter(rl_ctx *c, uint32_t args, uint32_t timer, uint32_t gate)
{
    ctr_write32(args, timer);
    ctr_write32(args + 4u, gate);
    ctr_write32(args + 8u, UINT32_MAX);
    c->r[0] = 0x20;
    c->r[1] = TEXT + 0xF60u;
    c->r[2] = args;
    c->r[3] = CTR_STACK_TOP - (args - LOG) * 16u;
    c->r[4] = 0;
    return svc(c, 0x08) == RL_OK && c->r[0] == CTR_OK ? c->r[1] : 0;
}

static bool timer_waiter_is_parked(rl_ctx *c, uint32_t worker, uint32_t timer, int handles)
{
    ctr_lock();
    ctr_thread *t = ctr_handle_kind(ctr_self(c), worker, CTR_K_THREAD);
    ctr_event *e = ctr_handle_kind(ctr_self(c), timer, CTR_K_TIMER);
    bool parked = t && e && t->state == CTR_TS_WAITING && !t->wdone &&
                  t->wn == handles && t->wobj[0] == &e->o;
    ctr_unlock();
    return parked;
}

TEST(mutex_wait_donates_priority_until_final_release)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = timer_waiter_caller();
    CHECK(c);
    c->r[1] = 1;
    CHECK_EQ(svc(c, 0x13), RL_OK);
    CHECK_EQ(c->r[0], CTR_OK);
    const uint32_t mutex = c->r[1];
    CHECK_EQ(wait_timer(c, mutex, 0), RL_OK);
    CHECK_EQ(c->r[0], CTR_OK);
    const uint32_t waiter = start_timer_waiter(c, LOG + 16u, mutex, 0);
    CHECK(waiter);
    c->r[1] = CTR_CUR_THREAD;
    CHECK_EQ(svc(c, 0x0B), RL_OK);
    CHECK_EQ(c->r[0], CTR_OK);
    const uint32_t donated = c->r[1];
    c->r[0] = mutex;
    CHECK_EQ(svc(c, 0x14), RL_OK);
    CHECK_EQ(c->r[0], CTR_OK);
    c->r[1] = CTR_CUR_THREAD;
    CHECK_EQ(svc(c, 0x0B), RL_OK);
    const uint32_t while_held = c->r[1];
    c->r[0] = mutex;
    CHECK_EQ(svc(c, 0x14), RL_OK);
    CHECK_EQ(c->r[0], CTR_OK);
    CHECK_EQ(wait_timer(c, waiter, 1000000000u), RL_OK);
    CHECK_EQ(c->r[0], CTR_OK);
    CHECK_EQ(ctr_read32(LOG + 24u), CTR_OK);
    c->r[1] = CTR_CUR_THREAD;
    CHECK_EQ(svc(c, 0x0B), RL_OK);
    CHECK_EQ(c->r[1], 0x30u);
    CHECK_EQ(donated, 0x20u);
    CHECK_EQ(while_held, 0x20u);
}

static uint32_t make_probe_mutex(rl_ctx *c, bool locked)
{
    c->r[1] = locked;
    return !svc(c, 0x13) && c->r[0] == CTR_OK ? c->r[1] : 0;
}

static uint32_t start_mutex_probe(rl_ctx *c, uint32_t args, uint32_t own, uint32_t wait,
                                  uint32_t priority, uint64_t timeout)
{
    ctr_write32(args, own);
    ctr_write32(args + 4u, wait);
    ctr_write32(args + 8u, (uint32_t)timeout);
    ctr_write32(args + 12u, (uint32_t)(timeout >> 32));
    ctr_write32(args + 16u, UINT32_MAX);
    c->r[0] = priority;
    c->r[1] = TEXT + 0xFF4u;
    c->r[2] = args;
    c->r[3] = CTR_STACK_TOP - (args - LOG) * 16u;
    c->r[4] = 0;
    return !svc(c, 0x08) && c->r[0] == CTR_OK ? c->r[1] : 0;
}

static uint32_t probe_priority(rl_ctx *c, uint32_t h)
{
    c->r[1] = h;
    return !svc(c, 0x0B) && c->r[0] == CTR_OK ? c->r[1] : UINT32_MAX;
}

static bool probe_unlock(rl_ctx *c, uint32_t h)
{
    c->r[0] = h;
    return !svc(c, 0x14) && c->r[0] == CTR_OK;
}

TEST(mutex_waiters_donate_through_a_chain_and_track_priority_changes)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = timer_waiter_caller();
    CHECK(c);
    const uint32_t first = make_probe_mutex(c, true), second = make_probe_mutex(c, false);
    CHECK(first && second);
    const uint32_t middle = start_mutex_probe(c, LOG + 0x20u, second, first, 0x28u, 3000000000u);
    CHECK(middle);
    const uint32_t middle_donation = probe_priority(c, CTR_CUR_THREAD);
    const uint32_t high = start_mutex_probe(c, LOG + 0x40u, 0, second, 0x20u, 3000000000u);
    CHECK(high);
    const uint32_t chain_donation = probe_priority(c, CTR_CUR_THREAD);
    c->r[0] = high;
    c->r[1] = 0x24u;
    CHECK_EQ(svc(c, 0x0C), RL_OK);
    CHECK_EQ(c->r[0], CTR_OK);
    const uint32_t changed_donation = probe_priority(c, CTR_CUR_THREAD);
    c->r[0] = CTR_CUR_THREAD;
    c->r[1] = 0x32u;
    CHECK_EQ(svc(c, 0x0C), RL_OK);
    CHECK_EQ(c->r[0], CTR_OK);
    const uint32_t while_donated = probe_priority(c, CTR_CUR_THREAD);
    CHECK(probe_unlock(c, first));
    CHECK_EQ(wait_timer(c, middle, 2000000000u), RL_OK);
    CHECK_EQ(c->r[0], CTR_OK);
    CHECK_EQ(wait_timer(c, high, 2000000000u), RL_OK);
    CHECK_EQ(c->r[0], CTR_OK);
    CHECK_EQ(ctr_read32(LOG + 0x30u), CTR_OK);
    CHECK_EQ(ctr_read32(LOG + 0x50u), CTR_OK);
    CHECK_EQ(probe_priority(c, CTR_CUR_THREAD), 0x32u);
    CHECK_EQ(middle_donation, 0x28u);
    CHECK_EQ(chain_donation, 0x20u);
    CHECK_EQ(changed_donation, 0x24u);
    CHECK_EQ(while_donated, 0x24u);
}

TEST(mutex_waiter_timeout_withdraws_only_its_donation)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = timer_waiter_caller();
    CHECK(c);
    const uint32_t first = make_probe_mutex(c, true), second = make_probe_mutex(c, true);
    CHECK(first && second);
    const uint32_t low = start_mutex_probe(c, LOG + 0x20u, 0, first, 0x26u, 3000000000u);
    CHECK(low);
    const uint32_t low_donation = probe_priority(c, CTR_CUR_THREAD);
    const uint32_t high = start_mutex_probe(c, LOG + 0x40u, 0, second, 0x20u, 200000000u);
    CHECK(high);
    const uint32_t high_donation = probe_priority(c, CTR_CUR_THREAD);
    CHECK_EQ(wait_timer(c, high, 2000000000u), RL_OK);
    CHECK_EQ(c->r[0], CTR_OK);
    CHECK_EQ(ctr_read32(LOG + 0x50u), CTR_TIMEOUT);
    const uint32_t after_timeout = probe_priority(c, CTR_CUR_THREAD);
    CHECK(probe_unlock(c, second));
    CHECK(probe_unlock(c, first));
    CHECK_EQ(wait_timer(c, low, 1000000000u), RL_OK);
    CHECK_EQ(c->r[0], CTR_OK);
    CHECK_EQ(ctr_read32(LOG + 0x30u), CTR_OK);
    CHECK_EQ(probe_priority(c, CTR_CUR_THREAD), 0x30u);
    CHECK_EQ(low_donation, 0x26u);
    CHECK_EQ(high_donation, 0x20u);
    CHECK_EQ(after_timeout, 0x26u);
}

TEST(set_timer_with_zero_delay_signals_before_returning)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    CHECK(c);
    ctr_p.timer_running = true;
    for (uint32_t mode = CTR_RESET_ONESHOT; mode <= CTR_RESET_STICKY; mode++) {
        uint32_t timer = create_test_timer(c, mode);
        CHECK(timer);
        c->r[0] = timer;
        c->r[1] = c->r[3] = c->r[4] = 0;
        c->r[2] = 1000000000u;
        CHECK_EQ(svc(c, 0x1B), RL_OK);
        CHECK_EQ(c->r[0], CTR_OK);
        CHECK_EQ(wait_timer(c, timer, 0), RL_OK);
        CHECK_EQ(c->r[0], CTR_TIMEOUT);
        c->r[0] = timer;
        c->r[1] = c->r[2] = c->r[3] = c->r[4] = 0;
        CHECK_EQ(svc(c, 0x1B), RL_OK);
        CHECK_EQ(c->r[0], CTR_OK);
        CHECK_EQ(wait_timer(c, timer, 0), RL_OK);
        CHECK_EQ(c->r[0], CTR_OK);
        CHECK_EQ(wait_timer(c, timer, 0), RL_OK);
        CHECK_EQ(c->r[0], mode == CTR_RESET_STICKY ? CTR_OK : CTR_TIMEOUT);
        c->r[0] = timer;
        CHECK_EQ(svc(c, 0x23), RL_OK);
        CHECK_EQ(c->r[0], CTR_OK);
    }
    ctr_p.timer_running = false;
}

TEST(create_pulse_event_stops_without_publishing_an_object)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    CHECK(c);
    const uint32_t before = ctr_p.current[3];
    c->r[1] = CTR_RESET_PULSE;
    CHECK_EQ(svc(c, 0x17), RL_PENDING);
    CHECK_EQ(ctr_p.exit_code, RL_EXIT_SOFTWARE);
    CHECK_EQ(ctr_p.current[3], before);
}

static void check_negative_timer_stop(bool negative_interval)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    CHECK(c);
    uint32_t timer = create_test_timer(c, CTR_RESET_STICKY);
    CHECK(timer);
    c->r[0] = timer;
    c->r[1] = c->r[2] = c->r[3] = c->r[4] = 0;
    CHECK_EQ(svc(c, 0x1B), RL_OK);
    CHECK_EQ(c->r[0], CTR_OK);
    ctr_event *event = ctr_handle_kind(ctr_self(c), timer, CTR_K_TIMER);
    CHECK(event);
    if (!event)
        return;
    ctr_obj_ref(&event->o);
    c->r[0] = timer;
    c->r[1] = c->r[4] = negative_interval ? UINT32_MAX : 0;
    c->r[2] = c->r[3] = negative_interval ? 0 : UINT32_MAX;
    CHECK_EQ(svc(c, 0x1B), RL_PENDING);
    CHECK_EQ(ctr_p.exit_code, RL_EXIT_SOFTWARE);
    CHECK(!ctr_handle_kind(ctr_self(c), timer, CTR_K_TIMER));
    CHECK(event->signaled && !event->due && !event->period);
    ctr_obj_unref(&event->o);
}

TEST(set_timer_stops_for_a_negative_initial_delay) { check_negative_timer_stop(false); }
TEST(set_timer_stops_for_a_negative_interval) { check_negative_timer_stop(true); }

TEST(cancel_timer_preserves_a_pending_oneshot_and_disarms_expiry)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    CHECK(c);
    uint32_t timer = create_test_timer(c, CTR_RESET_ONESHOT);
    CHECK(timer && rearm_signaled_oneshot(c, timer));
    c->r[0] = timer;
    CHECK_EQ(svc(c, 0x1C), RL_OK);
    CHECK_EQ(c->r[0], CTR_OK);
    CHECK_EQ(wait_timer(c, timer, 0), RL_OK);
    uint32_t oneshot_signal_after_cancel = c->r[0];
    CHECK_EQ(oneshot_signal_after_cancel, CTR_OK);
    bool armed_after_cancel = make_pending_timer_due_now(c, timer);
    CHECK_EQ(wait_timer(c, timer, 20000000u), RL_OK);
    CHECK_EQ(c->r[0], CTR_TIMEOUT);
    CHECK(!armed_after_cancel);
}

TEST(clear_timer_clears_a_pending_oneshot_without_disarming)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    CHECK(c);
    uint32_t timer = create_test_timer(c, CTR_RESET_ONESHOT);
    CHECK(timer && rearm_signaled_oneshot(c, timer));
    c->r[0] = timer;
    CHECK_EQ(svc(c, 0x1D), RL_OK);
    CHECK_EQ(c->r[0], CTR_OK);
    CHECK_EQ(wait_timer(c, timer, 0), RL_OK);
    uint32_t oneshot_signal_after_clear = c->r[0];
    CHECK_EQ(oneshot_signal_after_clear, CTR_TIMEOUT);
    CHECK(make_pending_timer_due_now(c, timer));
    CHECK_EQ(wait_timer(c, timer, 1000000000u), RL_OK);
    CHECK_EQ(c->r[0], CTR_OK);
    CHECK_EQ(wait_timer(c, timer, 0), RL_OK);
    CHECK_EQ(c->r[0], CTR_TIMEOUT);
}

TEST(cancel_timer_stops_a_periodic_pulse_with_a_waiter)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = timer_waiter_caller();
    CHECK(c);
    uint32_t timer = arm_periodic_pulse(c);
    CHECK(timer);
    uint32_t first = start_timer_waiter(c, LOG, timer, 0);
    CHECK(timer_waiter_is_parked(c, first, timer, 1));
    CHECK(make_pending_timer_due_now(c, timer));
    CHECK_EQ(wait_timer(c, first, 3000000000u), RL_OK);
    CHECK_EQ(c->r[0], CTR_OK);
    CHECK_EQ(ctr_read32(LOG + 8u), CTR_OK);
    uint32_t next = start_timer_waiter(c, LOG + 16u, timer, 0);
    CHECK(timer_waiter_is_parked(c, next, timer, 1));
    c->r[0] = timer;
    CHECK_EQ(svc(c, 0x1C), RL_OK);
    CHECK_EQ(c->r[0], CTR_OK);
    bool armed_after_cancel = make_pending_timer_due_now(c, timer);
    CHECK_EQ(wait_timer(c, next, 3000000000u), RL_OK);
    CHECK_EQ(c->r[0], CTR_OK);
    uint32_t pulse_wait_after_cancel = ctr_read32(LOG + 24u);
    CHECK_EQ(pulse_wait_after_cancel, CTR_TIMEOUT);
    CHECK(!armed_after_cancel);
}

TEST(clear_timer_keeps_periodic_pulses_armed_for_waiters)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = timer_waiter_caller();
    CHECK(c);
    uint32_t timer = arm_periodic_pulse(c);
    CHECK(timer);
    uint32_t first = start_timer_waiter(c, LOG, timer, 0);
    uint32_t next = start_timer_waiter(c, LOG + 16u, timer, 0);
    CHECK(timer_waiter_is_parked(c, first, timer, 1));
    CHECK(timer_waiter_is_parked(c, next, timer, 1));
    c->r[0] = timer;
    CHECK_EQ(svc(c, 0x1D), RL_OK);
    CHECK_EQ(c->r[0], CTR_OK);
    bool armed_after_clear = make_pending_timer_due_now(c, timer);
    CHECK_EQ(wait_timer(c, first, 3000000000u), RL_OK);
    CHECK_EQ(c->r[0], CTR_OK);
    uint32_t pulse_wait_after_clear = ctr_read32(LOG + 8u);
    CHECK_EQ(pulse_wait_after_clear, CTR_OK);
    CHECK(armed_after_clear);
    CHECK(timer_waiter_is_parked(c, next, timer, 1));
    CHECK(make_pending_timer_due_now(c, timer));
    CHECK_EQ(wait_timer(c, next, 3000000000u), RL_OK);
    CHECK_EQ(c->r[0], CTR_OK);
    CHECK_EQ(ctr_read32(LOG + 24u), CTR_OK);
}

TEST(clear_timer_preserves_a_parked_wait_all)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = timer_waiter_caller();
    CHECK(c);
    uint32_t timer;
    CHECK(rearm_signaled_sticky_timer(c, &timer));
    c->r[1] = CTR_RESET_STICKY;
    CHECK_EQ(svc(c, 0x17), RL_OK);
    CHECK_EQ(c->r[0], CTR_OK);
    uint32_t event = c->r[1];
    CHECK(event);
    uint32_t worker = start_timer_waiter(c, LOG, timer, event);
    CHECK(timer_waiter_is_parked(c, worker, timer, 2));
    c->r[0] = timer;
    CHECK_EQ(svc(c, 0x1D), RL_OK);
    CHECK_EQ(c->r[0], CTR_OK);
    bool waiter_still_parked_after_clear = timer_waiter_is_parked(c, worker, timer, 2);
    CHECK(waiter_still_parked_after_clear);
    c->r[0] = event;
    CHECK_EQ(svc(c, 0x18), RL_OK);
    CHECK_EQ(c->r[0], CTR_OK);
    CHECK(timer_waiter_is_parked(c, worker, timer, 2));
    CHECK(make_pending_timer_due_now(c, timer));
    CHECK_EQ(wait_timer(c, worker, 3000000000u), RL_OK);
    CHECK_EQ(c->r[0], CTR_OK);
    CHECK_EQ(ctr_read32(LOG + 8u), CTR_OK);
}

TEST(a_periodic_pulse_wakes_only_one_waiter_per_expiry)
{
    if (!T_FIXTURE(boot()))
        return;
    ctr_thread *high = NULL, *low = NULL;
    ctr_lock();
    uint32_t h = ctr_thread_create(TEXT, 0, CTR_STACK_TOP, 0x28, 0, &high);
    uint32_t l = ctr_thread_create(TEXT, 0, CTR_STACK_TOP, 0x38, 0, &low);
    ctr_unlock();
    CHECK_EQ(h, CTR_OK);
    CHECK_EQ(l, CTR_OK);
    ctr_event timer = { .o = { .kind = CTR_K_TIMER }, .reset = CTR_RESET_PULSE };
    ctr_lock();
    high->wn = low->wn = 1;
    high->wobj[0] = low->wobj[0] = &timer.o;
    high->wdone = low->wdone = false;
    timer.signaled = true;
    ctr_obj_signaled(&timer.o);
    bool first_high = high->wdone, first_low = low->wdone, first_reset = !timer.signaled;
    timer.signaled = true;
    ctr_obj_signaled(&timer.o);
    bool second_low = low->wdone, second_reset = !timer.signaled;
    ctr_unlock();
    CHECK(first_high);
    CHECK(!first_low);
    CHECK(first_reset);
    CHECK(second_low);
    CHECK(second_reset);
}

TEST(resource_limits_and_ids_answer)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    CHECK(c);
    c->r[1] = CTR_CUR_PROCESS;
    CHECK_EQ(svc(c, 0x38), RL_OK);
    CHECK_EQ(c->r[0], CTR_OK);
    uint32_t rl = c->r[1];
    ctr_write32(LOG + 0x10u, 1);
    c->r[0] = LOG + 0x20u;
    c->r[1] = rl;
    c->r[2] = LOG + 0x10u;
    c->r[3] = 1;
    CHECK_EQ(svc(c, 0x39), RL_OK);
    CHECK_EQ(c->r[0], CTR_OK);
    CHECK_EQ(ctr_read32(LOG + 0x20u), 0x04000000u);
    c->r[0] = LOG + 0x20u;
    c->r[1] = rl;
    c->r[2] = LOG + 0x10u;
    c->r[3] = 1;
    CHECK_EQ(svc(c, 0x3A), RL_OK);
    CHECK_EQ(ctr_read32(LOG + 0x20u), 0x12000u);
    c->r[1] = CTR_CUR_THREAD;
    CHECK_EQ(svc(c, 0x37), RL_OK);
    CHECK_EQ(c->r[1], 0x20u);
    c->r[1] = CTR_CUR_PROCESS;
    CHECK_EQ(svc(c, 0x35), RL_OK);
    CHECK_EQ(c->r[1], ctr_p.pid);
    c->r[1] = 0x10000;
    c->r[2] = 0;
    CHECK_EQ(svc(c, 0x2A), RL_OK);
    CHECK_EQ(c->r[0], CTR_INVALID_ENUM);
}

TEST(thread_info_distinguishes_bad_handles_from_bad_selectors)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    CHECK(c);
    c->r[1] = CTR_CUR_THREAD;
    CHECK_EQ(svc(c, 0x27), RL_OK);
    CHECK_EQ(c->r[0], CTR_OK);
    uint32_t thread = c->r[1];
    c->r[1] = thread;
    c->r[2] = 0xFFFFFFFFu;
    int status = svc(c, 0x2C);
    CHECK_EQ(status, RL_OK);
    if (status != RL_OK)
        return;
    CHECK_EQ(c->r[0], 0xD8E007EDu);
    c->r[0] = thread;
    CHECK_EQ(svc(c, 0x23), RL_OK);
    CHECK_EQ(c->r[0], CTR_OK);
    c->r[1] = thread;
    c->r[2] = 0;
    CHECK_EQ(svc(c, 0x2C), RL_OK);
    CHECK_EQ(c->r[0], 0xD8E007F7u);
}

TEST(thread_affinity_and_ideal_processor_reflect_creation)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    CHECK(c);
    const int32_t modes[] = { 0, 1, -1, -2 };
    const uint8_t second_cpu[] = { 0, 1, 1, 0 };
    for (size_t i = 0; i < sizeof modes / sizeof modes[0]; ++i) {
        ctr_thread *thread = NULL;
        uint32_t handle = 0;
        ctr_lock();
        uint32_t r = ctr_thread_create(TEXT, 0, CTR_STACK_TOP, 0x30, modes[i], &thread);
        if (r == CTR_OK) {
            r = ctr_handle_add(&thread->o, &handle);
            ctr_obj_unref(&thread->o);
        }
        ctr_unlock();
        CHECK_EQ(r, CTR_OK);
        c->r[0] = LOG;
        c->r[1] = handle;
        c->r[2] = 2;
        ctr_write32(LOG, 0xA5A5A5A5u);
        int status = svc(c, 0x0D);
        CHECK_EQ(status, RL_OK);
        if (status != RL_OK)
            return;
        CHECK_EQ(c->r[0], CTR_OK);
        CHECK_EQ(ctr_read32(LOG), 0xA5A50001u | (uint32_t)second_cpu[i] << 8);
        c->r[1] = handle;
        CHECK_EQ(svc(c, 0x0F), RL_OK);
        CHECK_EQ(c->r[0], CTR_OK);
        CHECK_EQ(c->r[1], (uint32_t)modes[i]);
    }
    c->r[0] = LOG;
    c->r[1] = CTR_CUR_PROCESS;
    c->r[2] = 2;
    ctr_write32(LOG, 0xA5A5A5A5u);
    CHECK_EQ(svc(c, 0x0D), RL_OK);
    CHECK_EQ(c->r[0], CTR_INVALID_HANDLE);
    CHECK_EQ(ctr_read32(LOG), 0xA5A5A5A5u);
    c->r[1] = CTR_CUR_PROCESS;
    CHECK_EQ(svc(c, 0x0F), RL_OK);
    CHECK_EQ(c->r[0], CTR_INVALID_HANDLE);
}

TEST(thread_exit_releases_every_level_of_an_owned_mutex)
{
    if (!T_FIXTURE(boot()))
        return;
    uint32_t code = 0;
    CHECK_EQ(ctr_run_main(TEXT + 0x400u, 0x30, &code), 0);
    CHECK_EQ(code, 0);
    char log[8];
    log_text(log, sizeof log);
    CHECK_EQ(log[0], 'B');
    CHECK_EQ(log[1], 'A');
}

TEST(documented_native_firmware_stubs_return_an_error_without_stopping)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    CHECK(c);
    const uint32_t calls[] = { 0x0E, 0x10, 0x26, 0x2E, 0x2F, 0x30, 0x31, 0x3B, 0x4B, 0x4C, 0x4D, 0x4E, 0x74 };
    ctr_write32(LOG, 0xA5A5A5A5u);
    for (size_t i = 0; i < sizeof calls / sizeof calls[0]; ++i) {
        c->r[0] = LOG;
        c->r[1] = CTR_CUR_THREAD;
        c->r[2] = 2;
        int status = svc(c, calls[i]);
        CHECK_EQ(status, RL_OK);
        if (status != RL_OK)
            return;
        CHECK_EQ(c->r[0], 0xF8C007F4u);
    }
    CHECK_EQ(ctr_read32(LOG), 0xA5A5A5A5u);
    CHECK(!ctr_p.exiting);
}

TEST(process_and_thread_ids_open_owned_handles)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    CHECK(c);
    c->r[1] = CTR_CUR_PROCESS;
    CHECK_EQ(svc(c, 0x35), RL_OK);
    CHECK_EQ(c->r[0], CTR_OK);
    uint32_t pid = c->r[1];
    c->r[1] = CTR_CUR_THREAD;
    CHECK_EQ(svc(c, 0x37), RL_OK);
    CHECK_EQ(c->r[0], CTR_OK);
    uint32_t tid = c->r[1];
    c->r[1] = pid;
    int status = svc(c, 0x33);
    CHECK_EQ(status, RL_OK);
    if (status != RL_OK)
        return;
    CHECK_EQ(c->r[0], CTR_OK);
    uint32_t process = c->r[1];
    CHECK(process != CTR_CUR_PROCESS);
    c->r[1] = process;
    c->r[2] = tid;
    status = svc(c, 0x34);
    CHECK_EQ(status, RL_OK);
    if (status != RL_OK)
        return;
    CHECK_EQ(c->r[0], CTR_OK);
    uint32_t thread = c->r[1];
    CHECK(thread != CTR_CUR_THREAD);
    c->r[1] = thread;
    CHECK_EQ(svc(c, 0x37), RL_OK);
    CHECK_EQ(c->r[0], CTR_OK);
    CHECK_EQ(c->r[1], tid);
    c->r[0] = thread;
    CHECK_EQ(svc(c, 0x23), RL_OK);
    CHECK_EQ(c->r[0], CTR_OK);
    c->r[1] = thread;
    CHECK_EQ(svc(c, 0x37), RL_OK);
    CHECK_EQ(c->r[0], CTR_INVALID_HANDLE);
    c->r[1] = process;
    c->r[2] = UINT32_MAX;
    CHECK_EQ(svc(c, 0x34), RL_OK);
    CHECK_EQ(c->r[0], 0xD9001819u);
    c->r[1] = CTR_CUR_THREAD;
    c->r[2] = tid;
    CHECK_EQ(svc(c, 0x34), RL_OK);
    CHECK_EQ(c->r[0], CTR_INVALID_HANDLE);
    c->r[1] = UINT32_MAX;
    CHECK_EQ(svc(c, 0x33), RL_OK);
    CHECK_EQ(c->r[0], 0xD9001818u);
}

TEST(open_process_repeated_lookup_returns_independently_owned_handles)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    CHECK(c);
    c->r[1] = CTR_CUR_PROCESS;
    CHECK_EQ(svc(c, 0x35), RL_OK);
    CHECK_EQ(c->r[0], CTR_OK);
    const uint32_t pid = c->r[1];
    CHECK_EQ(svc(c, 0x33), RL_OK);
    CHECK_EQ(c->r[0], CTR_OK);
    const uint32_t first = c->r[1];
    c->r[1] = pid;
    CHECK_EQ(svc(c, 0x33), RL_OK);
    CHECK_EQ(c->r[0], CTR_OK);
    const uint32_t second = c->r[1];
    CHECK(first != second);
    c->r[0] = first;
    CHECK_EQ(svc(c, 0x23), RL_OK);
    CHECK_EQ(c->r[0], CTR_OK);
    c->r[1] = second;
    CHECK_EQ(svc(c, 0x35), RL_OK);
    CHECK_EQ(c->r[0], CTR_OK);
    CHECK_EQ(c->r[1], pid);
}

TEST(process_list_writes_only_running_process_ids_up_to_capacity)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    CHECK(c);
    c->r[1] = CTR_CUR_PROCESS;
    CHECK_EQ(svc(c, 0x35), RL_OK);
    CHECK_EQ(c->r[0], CTR_OK);
    const uint32_t pid = c->r[1], buf = LOG + 0x20u, sentinel = 0x498C7A36u;
    ctr_write32(buf, sentinel);
    ctr_write32(buf + 4u, sentinel);
    c->r[1] = buf;
    c->r[2] = 0;
    CHECK_EQ(svc(c, 0x65), RL_OK);
    CHECK_EQ(c->r[0], CTR_OK);
    CHECK_EQ(c->r[1], 0);
    CHECK_EQ(ctr_read32(buf), sentinel);
    c->r[1] = buf;
    c->r[2] = 2;
    CHECK_EQ(svc(c, 0x65), RL_OK);
    CHECK_EQ(c->r[0], CTR_OK);
    CHECK_EQ(c->r[1], 1);
    CHECK_EQ(ctr_read32(buf), pid);
    CHECK_EQ(ctr_read32(buf + 4u), sentinel);
}

TEST(process_list_rejects_an_unwritable_result_pointer)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    CHECK(c);
    c->r[1] = TEXT;
    c->r[2] = 1;
    CHECK_EQ(svc(c, 0x65), RL_OK);
    CHECK_EQ(c->r[0], 0xD8E007F6u);
}

TEST(system_memory_info_stops_for_an_undocumented_region)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    CHECK(c);
    c->r[1] = 0;
    c->r[2] = 4;
    CHECK_EQ(svc(c, 0x2A), RL_PENDING);
    CHECK_EQ(ctr_p.exit_code, RL_EXIT_SOFTWARE);
}

TEST(process_memory_query_uses_the_requested_process_and_range)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    CHECK(c);
    c->r[2] = CTR_CUR_PROCESS;
    c->r[3] = TEXT + 0x34u;
    int status = svc(c, 0x7D);
    CHECK_EQ(status, RL_OK);
    if (status != RL_OK)
        return;
    CHECK_EQ(c->r[0], CTR_OK);
    CHECK_EQ(c->r[1], TEXT);
    CHECK_EQ(c->r[2], CTR_PAGE);
    CHECK_EQ(c->r[3], CTR_PERM_R | CTR_PERM_X);
    CHECK_EQ(c->r[4], CTR_MS_CODE);
    CHECK_EQ(c->r[5], 0);
    c->r[2] = CTR_CUR_THREAD;
    c->r[3] = TEXT;
    CHECK_EQ(svc(c, 0x7D), RL_OK);
    CHECK_EQ(c->r[0], CTR_INVALID_HANDLE);
}

TEST(information_selectors_return_values_or_documented_errors)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    CHECK(c);
    c->r[1] = CTR_CUR_PROCESS;
    CHECK_EQ(svc(c, 0x27), RL_OK);
    CHECK_EQ(c->r[0], CTR_OK);
    uint32_t process = c->r[1];
    c->r[1] = 0;
    CHECK_EQ(svc(c, 0x17), RL_OK);
    CHECK_EQ(c->r[0], CTR_OK);
    uint32_t event = c->r[1];
    c->r[1] = event;
    CHECK_EQ(svc(c, 0x27), RL_OK);
    CHECK_EQ(c->r[0], CTR_OK);
    uint32_t closed = c->r[1];
    c->r[0] = closed;
    CHECK_EQ(svc(c, 0x23), RL_OK);
    CHECK_EQ(c->r[0], CTR_OK);

    const struct { uint32_t svc, r1, r2, result; uint64_t value; } cases[] = {
        { 0x29, CTR_CUR_PROCESS, 1, CTR_OK, 2 },
        { 0x29, event, 1, CTR_OK, 1 },
        { 0x29, closed, 0x32107, CTR_INVALID_HANDLE, 0 },
        { 0x2A, 0, 0, CTR_OK, 0x12000 },
        { 0x2A, 0, 1, CTR_OK, 0x12000 },
        { 0x2A, 0, 2, CTR_OK, 0 },
        { 0x2A, 0, 3, CTR_OK, 0 },
        { 0x2A, 26, UINT32_MAX, CTR_OK, 5 },
        { 0x2B, process, 4, CTR_OK, 2 },
        { 0x2B, process, 5, CTR_OK, 3 },
        { 0x2B, process, 6, CTR_OK, 0 },
        { 0x2B, process, 7, CTR_OK, 1 },
        { 0x2B, process, 8, CTR_OK, 0 },
        { 0x2B, process, 9, 0xD8E007EDu, 0 },
        { 0x2B, process, 10, 0xD8E007EDu, 0 },
        { 0x2B, process, 11, 0xD8E007EDu, 0 },
        { 0x2B, process, 12, 0xD8E007EDu, 0 },
        { 0x2B, process, 13, 0xD8E007EDu, 0 },
        { 0x2B, process, 14, 0xD8E007EDu, 0 },
        { 0x2B, process, 15, 0xD8E007EDu, 0 },
        { 0x2B, process, 16, 0xD8E007EDu, 0 },
        { 0x2B, process, 17, 0xD8E007EDu, 0 },
        { 0x2B, process, 18, 0xD8E007EDu, 0 },
        { 0x2B, process, 19, CTR_OK, 0x100 },
        { 0x2B, process, 20, CTR_OK, 0x0C000000 },
        { 0x2B, event, 20, CTR_INVALID_HANDLE, 0 },
        { 0x29, CTR_CUR_PROCESS, 0, CTR_OK, 0 },
        { 0x29, process, 0, CTR_OK, 0 },
        { 0x29, process, 0x32107, CTR_OK, 0 },
        { 0x29, event, 0x32107, CTR_OK, 0 },
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        c->r[0] = UINT32_MAX;
        c->r[1] = cases[i].r1;
        c->r[2] = cases[i].r2;
        int status = svc(c, cases[i].svc);
        CHECK_EQ(status, RL_OK);
        if (status != RL_OK)
            return;
        CHECK_EQ(c->r[0], cases[i].result);
        if (cases[i].result == CTR_OK) {
            uint64_t value = ((uint64_t)c->r[2] << 32) | c->r[1];
            CHECK_EQ(value, cases[i].value);
        }
    }
}

static bool expect_process_info(rl_ctx *c, uint32_t selector, uint32_t result, uint32_t value)
{
    c->r[1] = CTR_CUR_PROCESS;
    c->r[2] = selector;
    return svc(c, 0x2B) == RL_OK && c->r[0] == result &&
           (result != CTR_OK || (c->r[1] == value && c->r[2] == 0));
}

TEST(process_info_reports_live_and_peak_handle_counts)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    CHECK(c);
    CHECK(expect_process_info(c, 4, CTR_OK, 0));
    c->r[1] = CTR_CUR_THREAD;
    CHECK_EQ(svc(c, 0x27), RL_OK);
    CHECK_EQ(c->r[0], CTR_OK);
    uint32_t one = c->r[1];
    c->r[1] = CTR_CUR_PROCESS;
    CHECK_EQ(svc(c, 0x27), RL_OK);
    CHECK_EQ(c->r[0], CTR_OK);
    uint32_t two = c->r[1];
    c->r[0] = one;
    CHECK_EQ(svc(c, 0x23), RL_OK);
    CHECK_EQ(c->r[0], CTR_OK);
    CHECK(expect_process_info(c, 4, CTR_OK, 1));
    CHECK(expect_process_info(c, 5, CTR_OK, 2));
    c->r[0] = two;
    CHECK_EQ(svc(c, 0x23), RL_OK);
    CHECK_EQ(c->r[0], CTR_OK);
    CHECK(expect_process_info(c, 4, CTR_OK, 0));
    CHECK(expect_process_info(c, 5, CTR_OK, 2));
}

TEST(process_info_reports_threads_and_documented_kernel_selectors)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    CHECK(c);
    CHECK(expect_process_info(c, 6, CTR_OK, 0));
    CHECK(expect_process_info(c, 7, CTR_OK, 1));
    CHECK(expect_process_info(c, 8, CTR_OK, 0));
    for (uint32_t selector = 9; selector <= 18; ++selector)
        CHECK(expect_process_info(c, selector, 0xD8E007EDu, 0));
    CHECK(expect_process_info(c, 19, CTR_OK, 0x100));
}

TEST(control_process_memory_protects_existing_heap_bytes)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    CHECK(c);
    c->r[1] = CTR_CUR_PROCESS;
    CHECK_EQ(svc(c, 0x27), RL_OK);
    CHECK_EQ(c->r[0], CTR_OK);
    uint32_t process = c->r[1];
    uint32_t a = CTR_HEAP_BASE;
    c->r[0] = 3;
    c->r[1] = a;
    c->r[2] = 0;
    c->r[3] = CTR_PAGE;
    c->r[4] = CTR_PERM_R | CTR_PERM_W;
    CHECK_EQ(svc(c, 0x01), RL_OK);
    CHECK_EQ(c->r[0], CTR_OK);
    ctr_write32(a, 0x4B45524Eu);
    for (uint32_t perm = 1; perm <= 3; perm += 2) {
        c->r[0] = process;
        c->r[1] = a;
        c->r[2] = 0;
        c->r[3] = CTR_PAGE;
        c->r[4] = 6;
        c->r[5] = perm;
        CHECK_EQ(svc(c, 0x70), RL_OK);
        CHECK_EQ(c->r[0], CTR_OK);
        CHECK_EQ(ctr_read32(a), 0x4B45524Eu);
        CHECK_EQ(ctr_mem_ok(a, 4, true), perm == 3);
        c->r[2] = a;
        CHECK_EQ(svc(c, 0x02), RL_OK);
        CHECK_EQ(c->r[3], perm);
        CHECK_EQ(c->r[4], CTR_MS_PRIVATE);
    }
}

TEST(control_process_memory_maps_private_heap_with_a_real_shared_backing)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    CHECK(c);
    const uint32_t src = CTR_HEAP_BASE, dst = CTR_SHARED_BASE, size = 0x10000u;
    c->r[1] = CTR_CUR_PROCESS;
    CHECK_EQ(svc(c, 0x27), RL_OK);
    CHECK_EQ(c->r[0], CTR_OK);
    uint32_t process = c->r[1];
    c->r[0] = 3;
    c->r[1] = src;
    c->r[2] = 0;
    c->r[3] = size;
    c->r[4] = CTR_PERM_R | CTR_PERM_W;
    CHECK_EQ(svc(c, 0x01), RL_OK);
    CHECK_EQ(c->r[0], CTR_OK);
    ctr_write32(src + size - 4, 0x01234567u);
    c->r[0] = process;
    c->r[1] = dst;
    c->r[2] = src;
    c->r[3] = size;
    c->r[4] = 4;
    c->r[5] = CTR_PERM_R | CTR_PERM_W;
    CHECK_EQ(svc(c, 0x70), RL_OK);
    CHECK_EQ(c->r[0], CTR_OK);
    CHECK(!ctr_mem_ok(src, 4, false));
    CHECK_EQ(ctr_read32(dst + size - 4), 0x01234567u);
    ctr_write32(dst + size - 4, 0x89ABCDEFu);
    uint32_t backing = 0;
    CHECK_EQ(rl_vm_kernel_read_checked(&ctr_p.vm, &backing, src + size - 4, 4), 0);
    CHECK_EQ(rl_guest_order32(backing), 0x89ABCDEFu);
    c->r[0] = 1;
    c->r[1] = src;
    c->r[2] = 0;
    c->r[3] = size;
    c->r[4] = 0;
    CHECK_EQ(svc(c, 0x01), RL_OK);
    CHECK(c->r[0] != CTR_OK);
    c->r[0] = process;
    c->r[1] = dst;
    c->r[2] = src;
    c->r[3] = size;
    c->r[4] = 5;
    c->r[5] = 0;
    CHECK_EQ(svc(c, 0x70), RL_OK);
    CHECK_EQ(c->r[0], CTR_OK);
    CHECK(ctr_mem_ok(src, size, true));
    CHECK(!ctr_mem_ok(dst, 4, false));
    CHECK_EQ(ctr_read32(src + size - 4), 0x89ABCDEFu);
}

TEST(an_unimplemented_svc_stops_the_program)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    CHECK(c);
    CHECK_EQ(svc(c, 0x12), RL_PENDING);
    CHECK(ctr_p.exiting);
    CHECK_EQ(ctr_p.exit_code, RL_EXIT_SOFTWARE);
    CHECK_EQ(rl_common(c)->pend.kind, RL_PEND_EXIT_PROCESS);
}

TEST(ipc_descriptors_take_handles_pid_and_buffers)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    ctr_thread *t = ctr_self(c);
    ctr_event *e = ctr_obj_new(CTR_K_EVENT, sizeof *e);
    uint32_t h1 = 0, h2 = 0;
    CHECK_EQ(ctr_handle_add(&e->o, &h1), CTR_OK);
    CHECK_EQ(ctr_handle_add(&e->o, &h2), CTR_OK);
    uint32_t cmd[64] = { 0 };
    cmd[0] = ctr_ipc_header(0x12, 1, 10);
    cmd[1] = 7;
    cmd[2] = 0x20;
    cmd[3] = 0;
    cmd[4] = 0x0;
    cmd[5] = h1;
    cmd[6] = 0x10;
    cmd[7] = h2;
    cmd[8] = 0x2u | 3u << 10 | 0x40u << 14;
    cmd[9] = LOG;
    cmd[10] = 0x8u | 2u << 1 | 0x100u << 4;
    cmd[11] = LOG + 0x100u;
    ctr_ipc_req r;
    const char *why = NULL;
    CHECK_EQ(ctr_ipc_parse(t, cmd, &r, &why), CTR_OK);
    CHECK_EQ(r.id, 0x12);
    CHECK(r.has_pid);
    CHECK_EQ(cmd[3], ctr_p.pid);
    CHECK_EQ(r.handle_count, 2);
    CHECK(r.handles[0] == &e->o && r.handles[1] == &e->o);
    CHECK(ctr_handle_get(t, h1) != NULL);
    CHECK(ctr_handle_get(t, h2) == NULL);
    CHECK_EQ(r.static_count, 1);
    CHECK_EQ(r.statics[0].index, 3);
    CHECK_EQ(r.statics[0].size, 0x40);
    CHECK_EQ(r.mapped_count, 1);
    CHECK_EQ(r.mapped[0].perm, CTR_PERM_W);
    ctr_ipc_req_free(&r);
    cmd[0] = ctr_ipc_header(0x12, 0, 2);
    cmd[1] = 0x8u | 2u << 1 | 0x100u << 4;
    cmd[2] = TEXT;
    CHECK_EQ(ctr_ipc_parse(t, cmd, &r, &why), CTR_INVALID_ADDRESS);
    CHECK(why != NULL);
    cmd[0] = ctr_ipc_header(0x12, 60, 10);
    CHECK_EQ(ctr_ipc_parse(t, cmd, &r, &why), CTR_WRONG_ARG);
    ctr_obj_unref(&e->o);
}

/** @brief Puts words in t's command buffer and sends them on session h; the reply words in out. */
static int request(rl_ctx *c, uint32_t h, const uint32_t *words, uint32_t n, uint32_t *out)
{
    ctr_thread *t = ctr_self(c);
    for (uint32_t i = 0; i < n; i++)
        ctr_write32(ctr_cmdbuf(t) + 4u * i, words[i]);
    c->r[0] = h;
    int r = svc(c, 0x32);
    for (uint32_t i = 0; i < 8; i++)
        out[i] = ctr_read32(ctr_cmdbuf(t) + 4u * i);
    return r;
}

TEST(srv_registers_the_client_and_stops_at_a_missing_service)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    CHECK(c);
    static const char port[] = "srv:";
    ctr_write(LOG + 0x40u, port, sizeof port);
    c->r[1] = LOG + 0x40u;
    CHECK_EQ(svc(c, 0x2D), RL_OK);
    CHECK_EQ(c->r[0], CTR_OK);
    uint32_t srv = c->r[1];
    uint32_t out[8];
    uint32_t reg[] = { 0x00010002u, 0x20u, 0 };
    CHECK_EQ(request(c, srv, reg, 3, out), RL_OK);
    CHECK_EQ(c->r[0], CTR_OK);
    CHECK_EQ(out[0], 0x00010040u);
    CHECK_EQ(out[1], CTR_OK);
    uint32_t note[] = { 0x00020000u };
    CHECK_EQ(request(c, srv, note, 1, out), RL_OK);
    CHECK_EQ(out[0], 0x00020042u);
    CHECK_EQ(out[1], CTR_OK);
    CHECK(ctr_handle_kind(ctr_self(c), out[3], CTR_K_SEMAPHORE) != NULL);
    uint32_t get[] = { 0x00050100u, 0x3A545041u, 0x00000055u, 5, 0 };
    CHECK_EQ(request(c, srv, get, 5, out), RL_PENDING);
    CHECK(ctr_p.exiting);
    CHECK_EQ(ctr_p.exit_code, RL_EXIT_SOFTWARE);
}

TEST(srv_stops_at_an_unknown_command)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    static const char port[] = "srv:";
    ctr_write(LOG + 0x40u, port, sizeof port);
    c->r[1] = LOG + 0x40u;
    CHECK_EQ(svc(c, 0x2D), RL_OK);
    uint32_t srv = c->r[1], out[8];
    uint32_t unknown[] = { 0x00FF0000u };
    CHECK_EQ(request(c, srv, unknown, 1, out), RL_PENDING);
    CHECK_EQ(ctr_p.exit_code, RL_EXIT_SOFTWARE);
    static const char other[] = "err:f";
    ctr_write(LOG + 0x40u, other, sizeof other);
}

TEST(connect_to_an_unknown_port_stops_the_program)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    static const char other[] = "err:f";
    ctr_write(LOG + 0x40u, other, sizeof other);
    c->r[1] = LOG + 0x40u;
    CHECK_EQ(svc(c, 0x2D), RL_PENDING);
    CHECK(ctr_p.exiting);
}

TEST(guest_session_copies_a_request_and_reply_between_threads)
{
    if (!T_FIXTURE(boot()))
        return;
    uint32_t code = 0;
    CHECK_EQ(ctr_run_main(TEXT + 0x600u, 0x30, &code), 0);
    CHECK_EQ(code, 0);
    CHECK_EQ(ctr_read32(LOG), 1);
    CHECK_EQ(ctr_read32(LOG + 4), 'I');
}

#if defined(__linux__)
TEST(guest_memory_propagates_host_transfer_failure)
{
    if (!T_FIXTURE(boot()))
        return;
    uint32_t value = 0x12345678u;
    CHECK_EQ(rl_vm_set(&ctr_p.vm, LOG, CTR_PAGE, RL_VM_R, ctr_tag(CTR_MS_PRIVATE, CTR_PERM_R), RL_VM_KEEP), 0);
    CHECK_EQ(munmap((uint8_t *)ctr_p.vm.base + LOG, CTR_PAGE), 0);
    CHECK(ctr_mem_ok(LOG, sizeof value, false));
    CHECK(!ctr_read(LOG, &value, sizeof value));
    CHECK_EQ(value, 0x12345678u);
}
#endif

static uint32_t heap_page_desc(void) { return (CTR_PAGE << 4) | 0xEu; }

TEST(heap_commit_protect_free_and_recommit_keep_accounting_and_zero_fill)
{
    if (!T_FIXTURE(boot()))
        return;
    uint32_t out, src = CTR_HEAP_BASE;
    uint64_t initial = ctr_p.committed;
    CHECK_EQ(ctr_control_memory(3, src, 0, CTR_PAGE, 3, &out), CTR_OK);
    CHECK_EQ(out, src);
    CHECK_EQ(ctr_p.committed, initial + CTR_PAGE);
    CHECK_EQ(ctr_read32(src), 0);
    ctr_write32(src, 0x12345678u);
    CHECK_EQ(ctr_control_memory(6, src, 0, CTR_PAGE, 1, &out), CTR_OK);
    CHECK_EQ(ctr_p.committed, initial + CTR_PAGE);
    CHECK(!ctr_mem_ok(src, 4, true));
    CHECK_EQ(ctr_read32(src), 0x12345678u);
    CHECK_EQ(ctr_control_memory(1, src, 0, CTR_PAGE, 0, &out), CTR_OK);
    CHECK_EQ(ctr_p.committed, initial);
    CHECK(!ctr_mem_ok(src, 4, false));
    CHECK_EQ(ctr_control_memory(3, src, 0, CTR_PAGE, 3, &out), CTR_OK);
    CHECK_EQ(ctr_p.committed, initial + CTR_PAGE);
    CHECK_EQ(ctr_read32(src), 0);
}

static bool host_page_4k(void)
{
    const char *reason = "3DS kernel fixture requires 4 KiB host pages";
    if (ctr_p.vm.host_page == CTR_PAGE)
        return true;
    if (getenv("RELIFT_CTR_REQUIRE_4K")) {
        t_fail(__FILE__, __LINE__, reason, 0, 0, 0);
        return false;
    }
    return T_PREREQUISITE(reason, false);
}

TEST(heap_free_recommit_and_rebind_never_reuse_a_live_ipc_receivers_backing)
{
    if (!T_FIXTURE(boot()))
        return;
    if (!host_page_4k())
        return;
    CHECK(caller());
    uint32_t out, src = CTR_HEAP_BASE, dst = CTR_SHARED_BASE;
    ctr_ipc_mapping old = {0}, current = {0}, rejected = {0};
    CHECK_EQ(ctr_control_memory(3, src, 0, CTR_PAGE, 3, &out), CTR_OK);
    ctr_write32(src, 0x11u);
    CHECK(ctr_ipc_map(&old, src, heap_page_desc()));
    CHECK_EQ(ctr_control_memory(1, src, 0, CTR_PAGE, 0, &out), CTR_OK);
    CHECK(!ctr_ipc_map(&rejected, src, heap_page_desc()));
    CHECK_EQ(ctr_read32(old.target), 0x11u);
    CHECK_EQ(ctr_control_memory(3, src, 0, CTR_PAGE, 3, &out), CTR_OK);
    CHECK_EQ(ctr_read32(src), 0);
    CHECK(ctr_ipc_map(&current, src, heap_page_desc()));
    ctr_write32(src, 0x22u);
    CHECK_EQ(ctr_read32(current.target), 0x22u);
    CHECK_EQ(ctr_read32(old.target), 0x11u);
    CHECK(ctr_heap_alias_change(4, dst, src, CTR_PAGE, 3));
    CHECK(!ctr_ipc_map(&rejected, src, heap_page_desc()));
    CHECK(!ctr_ipc_map(&rejected, dst, heap_page_desc()));
    ctr_write32(dst, 0x33u);
    CHECK_EQ(ctr_read32(current.target), 0x22u);
    CHECK_EQ(ctr_read32(old.target), 0x11u);
    CHECK(ctr_heap_alias_change(5, dst, src, CTR_PAGE, 0));
    CHECK_EQ(ctr_read32(src), 0x33u);
    CHECK(!ctr_ipc_map(&rejected, src, heap_page_desc()));
    CHECK(ctr_ipc_unmap(&current));
    CHECK(ctr_ipc_unmap(&old));
}

#if defined(__linux__) && !defined(__ANDROID__)
enum alias_failure { ALIAS_OK, ALIAS_CREATE, ALIAS_READ, ALIAS_MAP_DST, ALIAS_MAP_SRC, ALIAS_SET_DST, ALIAS_SET_SRC };
static enum alias_failure alias_fault;

enum block_map_fault { BLOCK_MAP_NONE, BLOCK_MAP_TAG, BLOCK_MAP_COPY };
static enum block_map_fault block_fault;

static bool fail_ipc_once(enum ipc_map_fault fault)
{
    if (ipc_fault != fault)
        return false;
    ipc_fault = IPC_FAULT_NONE;
    return true;
}

static bool fail_alias_once(enum alias_failure step)
{
    if (alias_fault != step)
        return false;
    alias_fault = ALIAS_OK;
    return true;
}

int __real_rl_shm_create(rl_shm *, uint64_t);
int __wrap_rl_shm_create(rl_shm *, uint64_t);
int __wrap_rl_shm_create(rl_shm *s, uint64_t size)
{
    return fail_alias_once(ALIAS_CREATE) ? -1 : __real_rl_shm_create(s, size);
}

int __real_rl_vm_kernel_read_checked(rl_vm *, void *, uint64_t, uint64_t);
int __wrap_rl_vm_kernel_read_checked(rl_vm *, void *, uint64_t, uint64_t);
int __wrap_rl_vm_kernel_read_checked(rl_vm *vm, void *dst, uint64_t src, uint64_t size)
{
    if (src == IPC_PRIVATE_TEST + 2u * CTR_PAGE && size == 4u && fail_ipc_once(IPC_FAULT_TAIL_READ))
        return -1;
    return src == CTR_HEAP_BASE && fail_alias_once(ALIAS_READ) ? -1 :
           __real_rl_vm_kernel_read_checked(vm, dst, src, size);
}

int __real_rl_vm_map_shm(rl_vm *, uint64_t, uint64_t, const rl_shm *);
int __wrap_rl_vm_map_shm(rl_vm *, uint64_t, uint64_t, const rl_shm *);
int __wrap_rl_vm_map_shm(rl_vm *vm, uint64_t addr, uint64_t size, const rl_shm *s)
{
    if (addr == CTR_SHARED_BASE && block_fault == BLOCK_MAP_COPY)
        return -1;
    if ((addr == CTR_SHARED_BASE && fail_alias_once(ALIAS_MAP_DST)) ||
        (addr == CTR_HEAP_BASE && fail_alias_once(ALIAS_MAP_SRC)))
        return -1;
    return __real_rl_vm_map_shm(vm, addr, size, s);
}

int __real_rl_vm_kernel_write_checked(rl_vm *, uint64_t, const void *, uint64_t);
int __wrap_rl_vm_kernel_write_checked(rl_vm *, uint64_t, const void *, uint64_t);
int __wrap_rl_vm_kernel_write_checked(rl_vm *vm, uint64_t addr, const void *src, uint64_t size)
{
    if (addr == CTR_SHARED_BASE && block_fault == BLOCK_MAP_COPY) {
        block_fault = BLOCK_MAP_NONE;
        return -1;
    }
    return __real_rl_vm_kernel_write_checked(vm, addr, src, size);
}

int __real_rl_vm_set(rl_vm *, uint64_t, uint64_t, uint32_t, uint64_t, int);
int __wrap_rl_vm_set(rl_vm *, uint64_t, uint64_t, uint32_t, uint64_t, int);
int __wrap_rl_vm_set(rl_vm *vm, uint64_t addr, uint64_t size, uint32_t perm, uint64_t tag, int content)
{
    if (addr == CTR_SHARED_BASE && content == RL_VM_KEEP && block_fault == BLOCK_MAP_TAG) {
        block_fault = BLOCK_MAP_NONE;
        return -1;
    }
    if (addr == 0x04002000u && content == RL_VM_KEEP && fail_ipc_once(IPC_FAULT_RETAG))
        return -1;
    if (((tag & 0xffu) == CTR_MS_ALIAS && fail_alias_once(ALIAS_SET_DST)) ||
        ((tag & 0xffu) == CTR_MS_ALIASED && fail_alias_once(ALIAS_SET_SRC)))
        return -1;
    return __real_rl_vm_set(vm, addr, size, perm, tag, content);
}

static void check_ipc_map_rollback(enum ipc_map_fault fault)
{
    if (!T_FIXTURE(boot_segments(3)) || !host_page_4k())
        return;
    const uint32_t first = 0x04001000u, source = ipc_mixed_source();
    uint32_t before[4], after[4];
    uint8_t seed[CTR_PAGE + 8u], copied[sizeof seed];
    for (uint32_t i = 0; i < sizeof seed; i++)
        seed[i] = (uint8_t)(i ^ (i >> 8));
    CHECK(ctr_write(source, seed, sizeof seed));
    CHECK_EQ(ctr_query_memory(first, before), CTR_OK);
    CHECK_EQ(before[3], CTR_MS_FREE);
    ctr_ipc_mapping m = {0};
    ipc_fault = fault;
    bool mapped = ctr_ipc_map(&m, source, ipc_mixed_desc());
    bool injected = ipc_fault == IPC_FAULT_NONE;
    ipc_fault = IPC_FAULT_NONE;
    CHECK(injected);
    CHECK(!mapped);
    CHECK_EQ(ctr_query_memory(first, after), CTR_OK);
    CHECK(!memcmp(before, after, sizeof before));
    CHECK_EQ(ctr_query_memory(first + 2u * CTR_PAGE, after), CTR_OK);
    CHECK(!memcmp(before, after, sizeof before));
    CHECK(ctr_read(source, copied, sizeof copied));
    CHECK(!memcmp(seed, copied, sizeof seed));
    CHECK_EQ(m.target, 0);
    const char *failure = fault == IPC_FAULT_RETAG ? "cannot tag IPC whole pages" : "cannot copy IPC tail page";
    CHECK(m.failure && !strcmp(m.failure, failure));
    CHECK(ctr_ipc_map(&m, source, ipc_mixed_desc()));
    CHECK_EQ(m.target, first + CTR_PAGE - 4u);
    CHECK(ctr_read(m.target, copied, sizeof copied));
    CHECK(!memcmp(seed, copied, sizeof seed));
    CHECK(ctr_ipc_unmap(&m));
}

TEST(guest_ipc_mapping_rolls_back_after_whole_page_retag_fails) { check_ipc_map_rollback(IPC_FAULT_RETAG); }
TEST(guest_ipc_mapping_rolls_back_after_tail_copy_fails) { check_ipc_map_rollback(IPC_FAULT_TAIL_READ); }

TEST(guest_ipc_receive_stops_when_it_cannot_prepare_the_tail_copy)
{
    if (!T_FIXTURE(boot_segments(3)) || !host_page_4k())
        return;
    uint32_t code = UINT32_MAX;
    ipc_fault = IPC_FAULT_TAIL_READ;
    int rc = ctr_run_main(TEXT + 0xFF0u, 0x30, &code);
    ipc_fault = IPC_FAULT_NONE;
    CHECK_EQ(rc, 0);
    CHECK_EQ(code, RL_EXIT_SOFTWARE);
    char got[8];
    log_text(got, sizeof got);
    CHECK(!strcmp(got, "E"));
}

static void check_failed_block_map(enum block_map_fault fault)
{
    if (!T_FIXTURE(boot()) || !host_page_4k())
        return;
    rl_ctx *c = caller();
    CHECK(c);
    c->r[0] = 3;
    c->r[1] = 0;
    c->r[2] = CTR_PAGE;
    c->r[3] = 3;
    CHECK_EQ(svc(c, 0x1E), RL_OK);
    CHECK_EQ(c->r[0], CTR_OK);
    const uint32_t h = c->r[1];
    ctr_memblock *block = ctr_handle_kind(ctr_self(c), h, CTR_K_MEMBLOCK);
    CHECK(block);
    uint32_t tag_before[4], tag_after[4];
    CHECK_EQ(ctr_query_memory(CTR_SHARED_BASE, tag_before), CTR_OK);
    const uint8_t expected[] = { 0x31, 0x49, 0x5C, 0x71 };
    memcpy(ctr_memblock_host(block), expected, sizeof expected);
    ctr_obj_ref(&block->o);
    c->r[0] = h;
    c->r[1] = CTR_SHARED_BASE;
    c->r[2] = 3;
    block_fault = fault;
    int rc = svc(c, 0x1F);
    bool hit = block_fault == BLOCK_MAP_NONE;
    block_fault = BLOCK_MAP_NONE;
    const bool unpublished = !block->mapped && !block->private_map && ctr_p.mapped_blocks != block;
    const bool pristine = !memcmp(ctr_memblock_host(block), expected, sizeof expected);
    ctr_obj_unref(&block->o);
    CHECK(hit);
    CHECK_EQ(rc, RL_PENDING);
    CHECK_EQ(ctr_p.exit_code, RL_EXIT_SOFTWARE);
    CHECK(unpublished);
    CHECK(pristine);
    CHECK_EQ(ctr_query_memory(CTR_SHARED_BASE, tag_after), CTR_OK);
    CHECK(!memcmp(tag_before, tag_after, sizeof tag_before));
}

TEST(map_memory_block_does_not_publish_after_failed_shared_retag) { check_failed_block_map(BLOCK_MAP_TAG); }
TEST(map_memory_block_does_not_publish_after_failed_private_init) { check_failed_block_map(BLOCK_MAP_COPY); }

TEST(heap_rebind_failure_never_publishes_a_stale_ipc_backing)
{
    if (!T_FIXTURE(boot()))
        return;
    if (!host_page_4k())
        return;
    CHECK(caller());
    const uint32_t src0 = CTR_HEAP_BASE, dst0 = CTR_SHARED_BASE;
    for (enum alias_failure step = ALIAS_CREATE; step <= ALIAS_SET_SRC; ++step) {
        uint32_t out;
        ctr_ipc_mapping old = {0}, fresh = {0};
        CHECK_EQ(ctr_control_memory(3, src0, 0, CTR_PAGE, 3, &out), CTR_OK);
        ctr_write32(src0, 0x11u);
        CHECK(ctr_ipc_map(&old, src0, heap_page_desc()));
        alias_fault = step;
        bool mapped = ctr_heap_alias_change(4, dst0, src0, CTR_PAGE, 3);
        enum alias_failure remaining = alias_fault;
        alias_fault = ALIAS_OK;
        CHECK_EQ(remaining, ALIAS_OK);
        CHECK(!mapped);
        CHECK(!ctr_mem_ok(dst0, 4, false));
        CHECK(ctr_mem_ok(src0, 4, true));
        uint32_t value;
        CHECK(ctr_read(src0, &value, sizeof value));
        CHECK_EQ(rl_guest_order32(value), 0x11u);
        CHECK(ctr_write(src0, &(uint32_t){rl_guest_order32(0x22u)}, sizeof value));
        if (ctr_ipc_map(&fresh, src0, heap_page_desc())) {
            CHECK_EQ(ctr_read32(fresh.target), 0x22u);
            CHECK(ctr_ipc_unmap(&fresh));
        }
        CHECK_EQ(ctr_read32(old.target), step == ALIAS_SET_SRC ? 0x11u : 0x22u);
        CHECK(ctr_ipc_unmap(&old));
        CHECK_EQ(ctr_control_memory(1, src0, 0, CTR_PAGE, 0, &out), CTR_OK);
    }
}
#endif

static void check_ipc_pages(uint32_t entry, const char *expected)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "ctr-ipc-XXXXXX"));
    rl_report_set_dir(dir.path);
    uint32_t code = UINT32_MAX;
    int rc = ctr_run_main(entry, 0x30, &code);
    rl_report_set_dir("");
    CHECK_EQ(rc, 0);
    char got[8];
    log_text(got, sizeof got);
    if (ctr_p.vm.host_page == CTR_PAGE) {
        CHECK_EQ(code, 0);
        CHECK(!strcmp(got, expected));
        return;
    }
    CHECK_EQ(code, RL_EXIT_SOFTWARE);
    CHECK_EQ(got[0], 0);
    DIR *files = opendir(dir.path);
    CHECK(files != NULL);
    struct dirent *file;
    unsigned reports = 0;
    while ((file = readdir(files))) {
        if (strncmp(file->d_name, "relift-stop-", 12))
            continue;
        char path[PATH_MAX + 256], header[256];
        snprintf(path, sizeof path, "%s/%s", dir.path, file->d_name);
        FILE *f = fopen(path, "rb");
        CHECK(f != NULL);
        header[fread(header, 1, sizeof header - 1, f)] = 0;
        fclose(f);
        const char reason[] = "relift stop report 1\nkind: 3ds\nsummary: svcReplyAndReceive: "
                              "mapped IPC buffers require 4 KiB host pages\n";
        CHECK(!strncmp(header, reason, sizeof reason - 1));
        reports++;
    }
    closedir(files);
    CHECK_EQ(reports, 1);
}

TEST(guest_ipc_complete_shared_pages_alias_storage_before_reply)
{
    if (!T_FIXTURE(boot()))
        return;
    check_ipc_pages(TEXT + 0xFC0u, "S");
}

TEST(guest_ipc_complete_private_data_pages_keep_live_source_storage)
{
    if (!T_FIXTURE(boot_segments(3)))
        return;
    check_ipc_pages(TEXT + 0xFE0u, "S");
}

TEST(guest_ipc_complete_stack_pages_keep_live_source_storage)
{
    if (!T_FIXTURE(boot()))
        return;
    check_ipc_pages(TEXT + 0xFE4u, "S");
}

TEST(guest_ipc_complete_heap_pages_keep_live_source_storage)
{
    if (!T_FIXTURE(boot()))
        return;
    check_ipc_pages(TEXT + 0xFE8u, "S");
}

TEST(guest_ipc_mixed_range_aliases_the_middle_and_copies_only_edge_bytes)
{
    if (!T_FIXTURE(boot_segments(3)))
        return;
    if (!host_page_4k())
        return;
    uint32_t code = UINT32_MAX;
    int rc = ctr_run_main(TEXT + 0xFF0u, 0x30, &code);
    CHECK_EQ(rc, 0);
    CHECK_EQ(code, 0);
    char got[8];
    log_text(got, sizeof got);
    CHECK(!strcmp(got, "X"));
}

TEST(guest_ipc_mixed_reply_accepts_a_shared_mapping_after_last_handle_close)
{
    if (!T_FIXTURE(boot()) || !host_page_4k())
        return;
    uint32_t h;
    CHECK_EQ(ctr_memblock_create(0, 3u * CTR_PAGE, 3, 3, &h), CTR_OK);
    ctr_memblock *b = ctr_handle_kind(NULL, h, CTR_K_MEMBLOCK);
    CHECK(b != NULL);
    CHECK_EQ(ctr_memblock_map(b, CTR_SHARED_BASE, 3), CTR_OK);
    const uint32_t src = CTR_SHARED_BASE + CTR_PAGE - 4u;
    const uint32_t desc = ((CTR_PAGE + 8u) << 4) | 0xEu;
    ctr_ipc_mapping m = {0}, later = {0};
    ctr_write32(src, 0x11u);
    CHECK(ctr_ipc_map(&m, src, desc));
    CHECK_EQ(ctr_handle_close(h), CTR_OK);
    CHECK(ctr_handle_kind(NULL, h, CTR_K_MEMBLOCK) == NULL);
    ctr_write32(m.target, 0x22u);
    CHECK(ctr_ipc_can_copy_back(&m));
    CHECK(ctr_ipc_copy_back(&m));
    CHECK(ctr_ipc_unmap(&m));
    CHECK_EQ(ctr_read32(src), 0x22u);
    CHECK(ctr_ipc_map(&later, src, desc));
    CHECK_EQ(ctr_read32(later.target), 0x22u);
    CHECK(ctr_ipc_unmap(&later));
}

TEST(guest_ipc_ownerless_image_fragment_keeps_its_storage)
{
#if defined(__linux__) && !defined(__ANDROID__)
    alias_fault = ALIAS_CREATE;
    const bool ready = T_FIXTURE(boot());
    const bool used_fallback = alias_fault == ALIAS_OK;
    alias_fault = ALIAS_OK;
    if (!ready || !host_page_4k())
        return;
    CHECK(used_fallback);
#else
    if (!T_FIXTURE(boot()) || !host_page_4k())
        return;
    ctr_mem_release_backings();
#endif
    const uint32_t src = LOG + 0x20u, desc = (4u << 4) | 0xEu;
    ctr_write32(src, 0x12345678u);
    ctr_ipc_mapping m = {0};
    CHECK(ctr_ipc_map(&m, src, desc));
    CHECK(!m.shared_owner);
    CHECK_EQ(ctr_read32(m.target), 0x12345678u);
    uint32_t out;
    CHECK_EQ(ctr_control_memory(1, LOG, 0, CTR_PAGE, 0, &out), CTR_INVALID_ADDRESS);
    ctr_write32(m.target, 0x87654321u);
    CHECK(ctr_ipc_can_copy_back(&m));
    CHECK(ctr_ipc_copy_back(&m));
    CHECK(ctr_ipc_unmap(&m));
    CHECK_EQ(ctr_read32(src), 0x87654321u);
}

TEST(guest_ipc_ownerless_heap_fragment_stops_before_mapping)
{
    if (!T_FIXTURE(boot()) || !host_page_4k())
        return;
#if defined(__linux__) && !defined(__ANDROID__)
    uint32_t out;
    alias_fault = ALIAS_CREATE;
    const uint32_t rc = ctr_control_memory(3, CTR_HEAP_BASE, 0, CTR_PAGE, 3, &out);
    const bool used_fallback = alias_fault == ALIAS_OK;
    alias_fault = ALIAS_OK;
    CHECK_EQ(rc, CTR_OK);
    CHECK(used_fallback);
#else
    CHECK_EQ(rl_vm_set(&ctr_p.vm, CTR_HEAP_BASE, CTR_PAGE, RL_VM_RW,
                       ctr_tag(CTR_MS_PRIVATE, CTR_PERM_R | CTR_PERM_W), RL_VM_FRESH), 0);
#endif
    const uint32_t src = CTR_HEAP_BASE + 0x20u, desc = (4u << 4) | 0xEu;
    const uint32_t value = 0x12345678u;
    ctr_write32(src, value);
    ctr_ipc_mapping m = {0};
    CHECK(!ctr_ipc_map(&m, src, desc));
    CHECK_EQ(m.target, 0);
    CHECK_EQ(ctr_read32(src), value);
    CHECK(m.failure && strcmp(m.failure, "cannot establish backing for an IPC heap fragment") == 0);
}

TEST(guest_ipc_mixed_reply_rejects_a_changed_offset_in_the_same_shared_block)
{
    if (!T_FIXTURE(boot()) || !host_page_4k())
        return;
    uint32_t h;
    CHECK_EQ(ctr_memblock_create(0, 4u * CTR_PAGE, 3, 3, &h), CTR_OK);
    ctr_memblock *b = ctr_handle_kind(NULL, h, CTR_K_MEMBLOCK);
    CHECK(b);
    const uint32_t base = CTR_SHARED_BASE, moved = base + CTR_PAGE;
    const uint32_t src = base + 2u * CTR_PAGE - 4u, size = CTR_PAGE + 8u;
    CHECK_EQ(ctr_memblock_map(b, base, 3), CTR_OK);
    ctr_write32(src, 0x11223344u);
    ctr_write32(src - CTR_PAGE, 0x55667788u);
    ctr_ipc_mapping m = {0};
    CHECK(ctr_ipc_map(&m, src, (size << 4) | 0xEu));
    CHECK_EQ(ctr_memblock_unmap(b, base), CTR_OK);
    CHECK_EQ(ctr_memblock_map(b, base, 3), CTR_OK);
    CHECK(ctr_ipc_can_copy_back(&m));
    CHECK_EQ(ctr_memblock_unmap(b, base), CTR_OK);
    CHECK_EQ(ctr_memblock_map(b, moved, 3), CTR_OK);
    CHECK(ctr_mem_ok(src, size, true));
    CHECK_EQ(ctr_read32(src), 0x55667788u);
    CHECK_EQ(ctr_read32(src + CTR_PAGE), 0x11223344u);
    ctr_write32(m.target, 0xDEADBEEFu);
    const bool valid = ctr_ipc_can_copy_back(&m);
    CHECK(ctr_ipc_unmap(&m));
    CHECK(!valid);
    CHECK_EQ(ctr_read32(src), 0x55667788u);
    CHECK_EQ(ctr_read32(src + CTR_PAGE), 0x11223344u);
}

TEST(guest_ipc_mixed_reply_accepts_surviving_pages_after_an_unrelated_heap_free)
{
    if (!T_FIXTURE(boot()) || !host_page_4k())
        return;
    const uint32_t base = CTR_HEAP_BASE, src = base + 3u * CTR_PAGE - 4u;
    const uint32_t desc = ((CTR_PAGE + 8u) << 4) | 0xEu;
    const uint32_t hole = base + CTR_PAGE;
    uint32_t out;
    CHECK_EQ(ctr_control_memory(3, base, 0, 5u * CTR_PAGE, 3, &out), CTR_OK);
    ctr_ipc_mapping m = {0};
    ctr_write32(src, 0x11u);
    CHECK(ctr_ipc_map(&m, src, desc));
    CHECK_EQ(ctr_control_memory(1, hole, 0, CTR_PAGE, 0, &out), CTR_OK);
    CHECK(!ctr_mem_ok(hole, 1, false));
    CHECK_EQ(ctr_control_memory(3, hole, 0, CTR_PAGE, 3, &out), CTR_OK);
    ctr_write32(m.target, 0x22u);
    CHECK(ctr_ipc_can_copy_back(&m));
    CHECK(ctr_ipc_copy_back(&m));
    CHECK_EQ(ctr_read32(src), 0x22u);
    CHECK_EQ(ctr_control_memory(1, src + 4u, 0, CTR_PAGE, 0, &out), CTR_OK);
    CHECK_EQ(ctr_control_memory(3, src + 4u, 0, CTR_PAGE, 3, &out), CTR_OK);
    CHECK(!ctr_ipc_can_copy_back(&m));
    CHECK(ctr_ipc_unmap(&m));
}

static void check_ipc_one_edge(uint32_t src, bool head)
{
    for (uint32_t pages = 0; pages <= 1; pages++) {
        const uint32_t size = pages * CTR_PAGE + 4u;
        const uint32_t edge = src + (head ? 0 : pages * CTR_PAGE);
        const uint32_t neighbor = head ? edge - 4u : edge + 4u;
        const uint32_t middle = head ? src + 4u : src;
        ctr_write32(edge, 0x11u);
        ctr_write32(neighbor, 0x99u);
        if (pages)
            ctr_write32(middle, 0x33u);
        ctr_ipc_mapping m = {0};
        CHECK(ctr_ipc_map(&m, src, (size << 4) | 0xEu));
        const uint32_t page = m.target & ~(CTR_PAGE - 1u);
        const uint32_t target_edge = m.target + edge - src;
        const uint32_t target_neighbor = m.target + neighbor - src;
        CHECK_EQ(m.target - page, src & (CTR_PAGE - 1u));
        CHECK(!ctr_mem_ok(page - CTR_PAGE, 1, false));
        CHECK(!ctr_mem_ok(page + (pages + 1u) * CTR_PAGE, 1, false));
        CHECK_EQ(ctr_read32(target_edge), 0x11u);
        CHECK_EQ(ctr_read32(target_neighbor), 0);
        ctr_write32(target_neighbor, 0xAAu);
        ctr_write32(target_edge, 0x22u);
        CHECK_EQ(ctr_read32(edge), 0x11u);
        if (pages) {
            CHECK_EQ(ctr_read32(m.target + middle - src), 0x33u);
            ctr_write32(m.target + middle - src, 0x44u);
            CHECK_EQ(ctr_read32(middle), 0x44u);
        }
        CHECK(ctr_ipc_can_copy_back(&m));
        CHECK(ctr_ipc_copy_back(&m));
        CHECK_EQ(ctr_read32(neighbor), 0x99u);
        CHECK_EQ(ctr_read32(edge), 0x22u);
        CHECK(ctr_ipc_unmap(&m));
        CHECK(!ctr_mem_ok(page, 1, false));
        CHECK(!ctr_mem_ok(page + pages * CTR_PAGE, 1, false));
    }
}

TEST(guest_ipc_copies_a_head_without_a_tail)
{
    if (!T_FIXTURE(boot()) || !host_page_4k())
        return;
    uint32_t h;
    CHECK_EQ(ctr_memblock_create(0, 2u * CTR_PAGE, 3, 3, &h), CTR_OK);
    ctr_memblock *b = ctr_handle_kind(NULL, h, CTR_K_MEMBLOCK);
    CHECK(b != NULL);
    CHECK_EQ(ctr_memblock_map(b, CTR_SHARED_BASE, 3), CTR_OK);
    check_ipc_one_edge(CTR_SHARED_BASE + CTR_PAGE - 4u, true);
    CHECK_EQ(ctr_memblock_unmap(b, CTR_SHARED_BASE), CTR_OK);
    CHECK_EQ(ctr_handle_close(h), CTR_OK);
}

TEST(guest_ipc_copies_a_tail_without_a_head)
{
    if (!T_FIXTURE(boot_segments(3)) || !host_page_4k())
        return;
    check_ipc_one_edge(IPC_PRIVATE_TEST, false);
}

TEST(guest_ipc_mapped_buffers_preserve_queued_and_interleaved_requests)
{
    if (!T_FIXTURE(boot()))
        return;
    check_ipc_pages(TEXT + 0xF80u, "M");
}

TEST(guest_ipc_static_buffers_copy_request_and_reply_into_the_selected_slots)
{
    if (!T_FIXTURE(boot()))
        return;
    uint32_t code = 0;
    CHECK_EQ(ctr_run_main(TEXT + 0xF00u, 0x30, &code), 0);
    CHECK_EQ(code, 0);
    CHECK_EQ(ctr_read32(LOG), 1);
    CHECK_EQ(ctr_read32(LOG + 4u), 'B');
}

TEST(guest_ipc_static_buffers_refuse_a_reply_that_exceeds_the_receiver_capacity)
{
    if (!T_FIXTURE(boot()))
        return;
    ctr_write32(LOG + 0x954u, 1);
    uint32_t code = 0;
    CHECK_EQ(ctr_run_main(TEXT + 0xF00u, 0x30, &code), 0);
    CHECK_EQ(code, 0x46);
    CHECK_EQ(ctr_read32(LOG + 0x960u), 0x10203040u);
    CHECK_EQ(ctr_read32(LOG + 0x990u), 0x5A5A5A5Au);
}

TEST(guest_ipc_translates_copy_move_null_and_pid_descriptors)
{
    if (!T_FIXTURE(boot()))
        return;
    uint32_t code = 0;
    CHECK_EQ(ctr_run_main(TEXT + 0xD00u, 0x30, &code), 0);
    CHECK_EQ(code, 0);
    CHECK_EQ(ctr_read32(LOG), 1);
    CHECK_EQ(ctr_read32(LOG + 4u), 'H');
}

TEST(guest_ipc_queue_replies_to_each_client_in_request_order)
{
    if (!T_FIXTURE(boot()))
        return;
    uint32_t code = 0;
    CHECK_EQ(ctr_run_main(TEXT + 0xB00u, 0x30, &code), 0);
    CHECK_EQ(code, 0);
    char log[8];
    log_text(log, sizeof log);
    CHECK(strcmp(log, "12SAB") == 0 || strcmp(log, "12SBA") == 0);
}

TEST(guest_ipc_queue_disconnect_releases_active_and_waiting_clients)
{
    if (!T_FIXTURE(boot()))
        return;
    ctr_write32(LOG + 0x914u, 1);
    uint32_t code = 0;
    CHECK_EQ(ctr_run_main(TEXT + 0xB00u, 0x30, &code), 0);
    CHECK_EQ(code, 0);
    char log[8];
    log_text(log, sizeof log);
    CHECK(strcmp(log, "12SAB") == 0 || strcmp(log, "12SBA") == 0);
}

TEST(guest_reply_receive_copies_the_request_from_a_nonfirst_wait_handle)
{
    if (!T_FIXTURE(boot()))
        return;
    uint32_t code = 0;
    CHECK_EQ(ctr_run_main(TEXT + 0x800u, 0x30, &code), 0);
    CHECK_EQ(code, 0);
    CHECK_EQ(ctr_read32(LOG), 1);
    CHECK_EQ(ctr_read32(LOG + 4), 'I');
}

TEST(guest_reply_receive_selects_a_ready_port_or_reports_the_session_index)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    CHECK(c);
    const uint32_t handles = LOG + 0x908u;
    uint32_t ports[2], clients[2];
    for (unsigned i = 0; i < 2; i++) {
        c->r[2] = 0;
        c->r[3] = 1;
        CHECK_EQ(svc(c, 0x47), RL_OK);
        CHECK_EQ(c->r[0], CTR_OK);
        ports[i] = c->r[1];
        clients[i] = c->r[2];
        ctr_write32(handles + i * 4u, ports[i]);
    }

    for (unsigned remaining = 2; remaining; --remaining) {
        const unsigned i = remaining - 1u;
        c->r[1] = clients[i];
        CHECK_EQ(svc(c, 0x48), RL_OK);
        CHECK_EQ(c->r[0], CTR_OK);
        c->r[1] = handles;
        c->r[2] = 2;
        c->r[3] = 0;
        CHECK_EQ(svc(c, 0x4F), RL_OK);
        CHECK_EQ(c->r[0], CTR_OK);
        CHECK_EQ(c->r[1], i);
    }

    c->r[1] = ports[0];
    CHECK_EQ(svc(c, 0x4A), RL_OK);
    CHECK_EQ(c->r[0], CTR_OK);
    CHECK_EQ(svc(c, 0x49), RL_OK);
    CHECK_EQ(c->r[0], CTR_OK);
    ctr_write32(handles + 4u, c->r[1]);
    c->r[0] = c->r[2];
    CHECK_EQ(svc(c, 0x23), RL_OK);
    CHECK_EQ(c->r[0], CTR_OK);
    c->r[1] = handles;
    c->r[2] = 2;
    c->r[3] = 0;
    CHECK_EQ(svc(c, 0x4F), RL_OK);
    CHECK_EQ(c->r[0], 0xC920181Au);
    CHECK_EQ(c->r[1], 1);
}

TEST(guest_ports_queue_connections_and_accept_only_on_the_server_end)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    CHECK(c);
    CHECK(ctr_write(LOG + 0x900u, "rl:test", 8));
    for (uint32_t name = 0;; name = LOG + 0x900u) {
        c->r[2] = name;
        c->r[3] = 1;
        CHECK_EQ(svc(c, 0x47), RL_OK);
        CHECK_EQ(c->r[0], CTR_OK);
        uint32_t server = c->r[1], client = c->r[2];
        CHECK(server && client && server != client);
        c->r[1] = client;
        CHECK_EQ(svc(c, 0x4A), RL_OK);
        CHECK_EQ(c->r[0], CTR_INVALID_HANDLE);
        c->r[1] = server;
        CHECK_EQ(svc(c, 0x4A), RL_OK);
        CHECK_EQ(c->r[0], 0xD8401823u);
        c->r[1] = name ? name : client;
        CHECK_EQ(svc(c, name ? 0x2D : 0x48), RL_OK);
        CHECK_EQ(c->r[0], CTR_OK);
        uint32_t connection = c->r[1];
        c->r[1] = client;
        CHECK_EQ(svc(c, 0x48), RL_OK);
        CHECK_EQ(c->r[0], 0xD0401834u);
        ctr_write32(LOG + 0x908u, server);
        c->r[1] = LOG + 0x908u;
        c->r[2] = 1;
        c->r[3] = 0;
        CHECK_EQ(svc(c, 0x4F), RL_OK);
        CHECK_EQ(c->r[0], CTR_OK);
        CHECK_EQ(c->r[1], 0);
        c->r[1] = server;
        CHECK_EQ(svc(c, 0x4A), RL_OK);
        CHECK_EQ(c->r[0], CTR_OK);
        uint32_t accepted = c->r[1];
        CHECK(accepted && accepted != connection);
        c->r[0] = accepted;
        CHECK_EQ(svc(c, 0x23), RL_OK);
        CHECK_EQ(c->r[0], CTR_OK);
        c->r[0] = connection;
        CHECK_EQ(svc(c, 0x32), RL_OK);
        CHECK_EQ(c->r[0], 0xC920181Au);
        c->r[0] = connection;
        CHECK_EQ(svc(c, 0x23), RL_OK);
        c->r[1] = client;
        CHECK_EQ(svc(c, 0x48), RL_OK);
        CHECK_EQ(c->r[0], CTR_OK);
        c->r[0] = c->r[1];
        CHECK_EQ(svc(c, 0x23), RL_OK);
        c->r[0] = server;
        CHECK_EQ(svc(c, 0x23), RL_OK);
        c->r[0] = client;
        CHECK_EQ(svc(c, 0x23), RL_OK);
        if (name)
            break;
    }
}

TEST(wait_sets_reject_nonwaitable_handles_before_consuming_a_signal)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    c->r[1] = CTR_RESET_ONESHOT;
    CHECK_EQ(svc(c, 0x17), RL_OK);
    CHECK_EQ(c->r[0], CTR_OK);
    uint32_t event = c->r[1];
    c->r[0] = event;
    CHECK_EQ(svc(c, 0x18), RL_OK);
    CHECK_EQ(c->r[0], CTR_OK);
    CHECK_EQ(svc(c, 0x21), RL_OK);
    CHECK_EQ(c->r[0], CTR_OK);
    ctr_write32(LOG, event);
    ctr_write32(LOG + 4u, c->r[1]);
    for (uint32_t all = 0; all <= 1; all++) {
        c->r[0] = 0;
        c->r[1] = LOG;
        c->r[2] = 2;
        c->r[3] = all;
        c->r[4] = 0;
        CHECK_EQ(svc(c, 0x25), RL_OK);
        CHECK_EQ(c->r[0], CTR_INVALID_HANDLE);
    }
    c->r[0] = event;
    c->r[2] = 0;
    c->r[3] = 0;
    CHECK_EQ(svc(c, 0x24), RL_OK);
    CHECK_EQ(c->r[0], CTR_OK);
}

TEST(wait_all_with_an_empty_set_succeeds_without_waiting)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    c->r[0] = 0;
    c->r[1] = LOG;
    c->r[2] = 0;
    c->r[3] = 1;
    c->r[4] = 0;
    CHECK_EQ(svc(c, 0x25), RL_OK);
    CHECK_EQ(c->r[0], CTR_OK);
    c->r[0] = 0;
    c->r[1] = LOG;
    c->r[3] = 0;
    CHECK_EQ(svc(c, 0x25), RL_OK);
    CHECK_EQ(c->r[0], CTR_TIMEOUT);
}

TEST(the_exclusive_monitor_fails_after_another_store)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    uint8_t *mem = rl_mem_base();
    ctr_write32(LOG + 0x10u, 5);
    CHECK_EQ(rl_3ds_excl_load(c, mem, LOG + 0x10u, 4), 5);
    CHECK_EQ(rl_3ds_excl_store(c, mem, LOG + 0x10u, 4, 6), 0);
    CHECK_EQ(ctr_read32(LOG + 0x10u), 6);
    CHECK_EQ(rl_3ds_excl_store(c, mem, LOG + 0x10u, 4, 7), 1);
    CHECK_EQ(rl_3ds_excl_load(c, mem, LOG + 0x10u, 4), 6);
    ctr_write32(LOG + 0x10u, 9);
    CHECK_EQ(rl_3ds_excl_store(c, mem, LOG + 0x10u, 4, 7), 1);
    CHECK_EQ(ctr_read32(LOG + 0x10u), 9);
    CHECK_EQ(rl_3ds_excl_load(c, mem, LOG + 0x10u, 1), 9);
    rl_3ds_clrex(c, 1);
    CHECK_EQ(rl_3ds_excl_store(c, mem, LOG + 0x10u, 1, 1), 1);
}

TEST(cp15_gives_the_thread_registers_and_barriers)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    ctr_thread *t = ctr_self(c);
    CHECK_EQ(rl_3ds_tls(c), CTR_TLS_BASE);
    CHECK_EQ(t->tls, CTR_TLS_BASE);
    CHECK(ctr_mem_ok(CTR_TLS_BASE + CTR_CMDBUF, 0x100, true));
    rl_3ds_cp_write(c, 1u << 14 | 13u << 7 | 2u, 0xABCDu, 1);
    CHECK_EQ(rl_3ds_cp_read(c, 1u << 14 | 13u << 7 | 2u), 0xABCDu);
    CHECK_EQ(rl_3ds_cp_read(c, 1u << 14 | 13u << 7 | 3u), CTR_TLS_BASE);
    rl_3ds_cp_write(c, 1u << 14 | 7u << 7 | 10u << 3 | 5u, 0, 1);
    rl_3ds_cp_write(c, 1u << 14 | 1u << 7, 0, 0);
}

static void run_wait(int32_t prio, const char *want)
{
    if (!T_FIXTURE(boot()))
        return;
    ctr_write32(LOG + 0x804u, (uint32_t)prio);
    uint32_t code = 99;
    CHECK_EQ(ctr_run_main(TEXT, 0x30, &code), 0);
    CHECK_EQ(code, 0);
    char got[16];
    log_text(got, sizeof got);
    CHECK(!strcmp(got, want));
}

TEST(a_higher_priority_thread_runs_at_once)
{
    run_wait(0x20, "BMW");
}

TEST(a_lower_priority_thread_runs_when_main_blocks)
{
    run_wait(0x38, "MBW");
}

TEST(an_arbiter_wait_ends_at_the_signal)
{
    if (!T_FIXTURE(boot()))
        return;
    uint32_t code = 99;
    CHECK_EQ(ctr_run_main(TEXT + 0x200u, 0x30, &code), 0);
    CHECK_EQ(code, 0);
    char got[16];
    log_text(got, sizeof got);
    CHECK(!strcmp(got, "MBA"));
}

TEST(a_thread_returning_from_its_entry_stops_the_program)
{
    if (!T_FIXTURE(boot()))
        return;
    uint32_t code = 0;
    CHECK_EQ(ctr_run_main(TEXT + 0x300u, 0x30, &code), 0);
    CHECK_EQ(code, RL_EXIT_SOFTWARE);
}
