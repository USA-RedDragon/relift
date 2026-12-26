/**
 * @file test_vita.c
 * @brief The Vita layer over the core and the ARM32 layer: the memory map
 * and memory blocks, the sync objects' error codes, the import dispatch and
 * its stop report, and threads on the run token, driven by hand-written
 * lifted functions that call imports as lifted stubs do.
 */
#include "vita.h"
#include "runner.h"

#include <string.h>

#define TEXT 0x81000000u
#define DATA 0x81001000u

static uint8_t g_text[0x1000];

static const rl_vita_segment g_segs[] = {
    { TEXT, 0x1000, g_text, sizeof g_text, 1 },
    { DATA, 0x2000, NULL, 0, 0 },
};

static const rl_vita_program g_prog = { "vita-test", NULL, 0, g_segs, 2, TEXT, NULL, 0 };

static int call(rl_ctx *c, uint32_t lib, uint32_t fn) { return rl_vita_import(c, rl_mem_base(), lib, fn, TEXT); }

#define K VITA_LIB_SCELIBKERNEL
#define T VITA_LIB_SCETHREADMGR
#define S VITA_LIB_SCESYSMEM

/** @brief Appends ch to the log at DATA (its length in the first word). */
static void log_ch(char ch)
{
    uint32_t n = vita_read32(DATA);
    uint8_t b = (uint8_t)ch;
    vita_write(DATA + 4u + n, &b, 1);
    vita_write32(DATA, n + 1u);
}

/** @brief A worker: waits on the semaphore at DATA + 0x800, logs 'W', signals the event flag at DATA + 0x804, exits with 7. */
static uint64_t worker(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    c->r[0] = vita_read32(DATA + 0x800u);
    c->r[1] = 1;
    c->r[2] = 0;
    if (call(c, K, 0x0C7B834Bu))
        return RL_PENDING;
    log_ch(c->r[0] == SCE_OK ? 'W' : '!');
    c->r[0] = vita_read32(DATA + 0x804u);
    c->r[1] = 2;
    if (call(c, T, 0xEC94DFF7u))
        return RL_PENDING;
    c->r[0] = 7;
    if (call(c, 0x5E8D0E22u, 0x0C8A38E1u))
        return RL_PENDING;
    return RL_OK;
}

/** @brief The main thread: makes the semaphore, flag and worker, logs 'M', signals, waits on the flag and for the end, exits with the status. */
static uint64_t main_thread(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    c->r[0] = 0;
    c->r[1] = 0;
    c->r[2] = 0;
    c->r[3] = 1;
    if (call(c, K, 0x1BD67366u))
        return RL_PENDING;
    vita_write32(DATA + 0x800u, c->r[0]);
    c->r[0] = 0;
    c->r[1] = 0;
    c->r[2] = 0;
    c->r[3] = 0;
    if (call(c, K, 0x8516D040u))
        return RL_PENDING;
    vita_write32(DATA + 0x804u, c->r[0]);
    c->r[0] = 0;
    c->r[1] = TEXT + 0x100u;
    c->r[2] = VITA_PRIO_HIGHEST;
    c->r[3] = 0x4000;
    if (call(c, K, 0xC5C11EE7u))
        return RL_PENDING;
    uint32_t th = c->r[0];
    c->r[0] = th;
    c->r[1] = 0;
    c->r[2] = 0;
    if (call(c, K, 0xF08DE149u))
        return RL_PENDING;
    log_ch('M');
    c->r[0] = vita_read32(DATA + 0x800u);
    c->r[1] = 1;
    if (call(c, T, 0xE6B761D1u))
        return RL_PENDING;
    c->r[0] = vita_read32(DATA + 0x804u);
    c->r[1] = 2;
    c->r[2] = 2;
    c->r[3] = 0;
    if (call(c, K, 0x83C0E2AFu))
        return RL_PENDING;
    log_ch(c->r[0] == SCE_OK ? 'F' : '!');
    c->r[0] = th;
    c->r[1] = DATA + 0x808u;
    c->r[2] = 0;
    if (call(c, K, 0xDDB395A9u))
        return RL_PENDING;
    log_ch(c->r[0] == SCE_OK ? 'E' : '!');
    c->r[0] = vita_read32(DATA + 0x808u);
    if (call(c, K, 0x7595D9AAu))
        return RL_PENDING;
    return RL_OK;
}

/** @brief A main thread that calls an import the layer does not implement. */
static uint64_t main_missing(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    if (call(c, 0xD197E3C7u, 0xA9C3CED6u))
        return RL_PENDING;
    return RL_OK;
}

static const rl_fn_entry g_fns[] = {
    { TEXT + 0x000u, 4, RL_FN_MAY_UNWIND, main_thread },
    { TEXT + 0x100u, 4, RL_FN_MAY_UNWIND, worker },
    { TEXT + 0x200u, 4, RL_FN_MAY_UNWIND, main_missing },
};

/** @brief A fresh process with the segments above and their lifted functions in the dispatch table. */
static bool boot(void)
{
    static const rl_guest_desc guest = { .name = "vita-test", .page_size = VITA_PAGE, .address_bits = 32, .tick_hz = 1000000 };
    if (rl_core_init(&guest, rl_arm32_cpu()) != 0)
        return false;
    rl_units_reset();
    static rl_unit u;
    memset(&u, 0, sizeof u);
    u.abi_version = RL_ABI_VERSION;
    u.ctx_size = sizeof(rl_ctx);
    u.fn_count = (uint32_t)(sizeof g_fns / sizeof g_fns[0]);
    u.fns = g_fns;
    u.name = "vita-test";
    const rl_unit *list[] = { &u };
    if (rl_units_register(list, 1) != 0)
        return false;
    if (vita_p.vm_ready)
        rl_vm_destroy(&vita_p.vm);
    vita_process_init(&g_prog);
    if (vita_mem_init(g_segs, 2) != 0)
        return false;
    rl_set_mem_base(vita_p.vm.base);
    return true;
}

/** @brief A thread that never runs, whose context calls imports from the test's own host thread. */
static rl_ctx *caller(void)
{
    vita_thread *t = NULL;
    vita_lock();
    uint32_t r = vita_thread_create(0, TEXT, VITA_PRIO_DEFAULT, 0x4000, 0, &t);
    vita_unlock();
    if (r & 0x80000000u)
        return NULL;
    struct rl_thread *rt = rl_thread_alloc();
    if (!rt)
        return NULL;
    t->rt = rt;
    t->c = rt->ctx;
    rt->guest = t;
    rl_thread_bind(rt);
    vita_p.holder = t;
    t->state = VITA_TS_RUNNING;
    return t->c;
}

TEST(the_module_maps_at_its_base_and_code_is_read_only)
{
    if (!T_FIXTURE(boot()))
        return;
    CHECK(vita_mem_ok(TEXT, 0x1000, false));
    CHECK(!vita_mem_ok(TEXT, 4, true));
    CHECK(vita_mem_ok(DATA, 0x2000, true));
    CHECK(!vita_mem_ok(VITA_ARENA_BASE, 4, false));
}

TEST(memory_blocks_take_whole_pages_from_the_arena)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    if (!T_FIXTURE(c))
        return;
    c->r[0] = 0;
    c->r[1] = 0x0C20D060u;
    c->r[2] = 0x1001;
    CHECK_EQ(call(c, S, 0xB9D5EBDEu), RL_OK);
    CHECK_EQ(c->r[0], SCE_KERNEL_ERROR_ILLEGAL_MEMBLOCK_SIZE);
    c->r[0] = 0;
    c->r[1] = 0x12345678u;
    c->r[2] = 0x1000;
    CHECK_EQ(call(c, S, 0xB9D5EBDEu), RL_OK);
    CHECK_EQ(c->r[0], SCE_KERNEL_ERROR_ILLEGAL_MEMBLOCK_TYPE);
    c->r[0] = 0;
    c->r[1] = 0x0C20D060u;
    c->r[2] = 0x2000;
    CHECK_EQ(call(c, S, 0xB9D5EBDEu), RL_OK);
    uint32_t uid = c->r[0];
    CHECK(!(uid & 0x80000000u));
    c->r[0] = uid;
    c->r[1] = DATA + 0x100u;
    CHECK_EQ(call(c, S, 0xB8EF5818u), RL_OK);
    CHECK_EQ(c->r[0], SCE_OK);
    uint32_t base = vita_read32(DATA + 0x100u);
    CHECK(base >= VITA_ARENA_BASE && base < VITA_ARENA_END);
    CHECK(vita_mem_ok(base, 0x2000, true));
    c->r[0] = uid;
    CHECK_EQ(call(c, S, 0xA91E15EEu), RL_OK);
    CHECK_EQ(c->r[0], SCE_OK);
    CHECK(!vita_mem_ok(base, 4, false));
    c->r[0] = uid;
    CHECK_EQ(call(c, S, 0xA91E15EEu), RL_OK);
    CHECK_EQ(c->r[0], SCE_KERNEL_ERROR_INVALID_UID);
}

TEST(sync_objects_return_the_firmware_error_codes)
{
    if (!T_FIXTURE(boot()))
        return;
    rl_ctx *c = caller();
    if (!T_FIXTURE(c))
        return;
    c->r[0] = 0;
    c->r[1] = 0;
    c->r[2] = 1;
    c->r[3] = 1;
    CHECK_EQ(call(c, K, 0x1BD67366u), RL_OK);
    uint32_t sema = c->r[0];
    c->r[0] = sema;
    c->r[1] = 1;
    CHECK_EQ(call(c, T, 0xE6B761D1u), RL_OK);
    CHECK_EQ(c->r[0], SCE_KERNEL_ERROR_SEMA_OVF);
    c->r[0] = sema + 2u;
    c->r[1] = 1;
    CHECK_EQ(call(c, T, 0xE6B761D1u), RL_OK);
    CHECK_EQ(c->r[0], SCE_KERNEL_ERROR_UNKNOWN_SEMA_ID);
    c->r[0] = sema;
    c->r[1] = 1;
    c->r[2] = DATA + 0x10u;
    vita_write32(DATA + 0x10u, 0);
    CHECK_EQ(call(c, K, 0x0C7B834Bu), RL_OK);
    CHECK_EQ(c->r[0], SCE_OK);
    c->r[0] = sema;
    c->r[1] = 1;
    c->r[2] = DATA + 0x10u;
    vita_write32(DATA + 0x10u, 1000);
    CHECK_EQ(call(c, K, 0x0C7B834Bu), RL_OK);
    CHECK_EQ(c->r[0], SCE_KERNEL_ERROR_WAIT_TIMEOUT);
    CHECK_EQ(vita_read32(DATA + 0x10u), 0u);
    c->r[0] = 0;
    c->r[1] = 0;
    c->r[2] = 0;
    CHECK_EQ(call(c, K, 0xED53334Au), RL_OK);
    uint32_t mutex = c->r[0];
    c->r[0] = mutex;
    c->r[1] = 1;
    CHECK_EQ(call(c, T, 0x1A372EC8u), RL_OK);
    CHECK_EQ(c->r[0], SCE_KERNEL_ERROR_MUTEX_NOT_OWNED);
    c->r[0] = mutex;
    c->r[1] = 1;
    c->r[2] = 0;
    CHECK_EQ(call(c, K, 0x1D8D7945u), RL_OK);
    CHECK_EQ(c->r[0], SCE_OK);
    c->r[0] = mutex;
    c->r[1] = 1;
    c->r[2] = 0;
    CHECK_EQ(call(c, K, 0x1D8D7945u), RL_OK);
    CHECK_EQ(c->r[0], SCE_KERNEL_ERROR_MUTEX_RECURSIVE);
    c->r[0] = DATA + 0x40u;
    c->r[1] = 0;
    c->r[2] = 0;
    c->r[3] = 0;
    CHECK_EQ(call(c, K, 0xDA6EC8EFu), RL_OK);
    CHECK_EQ(c->r[0], SCE_OK);
    c->r[0] = DATA + 0x40u;
    c->r[1] = 1;
    CHECK_EQ(call(c, K, 0x91FA6614u), RL_OK);
    CHECK_EQ(c->r[0], SCE_KERNEL_ERROR_LW_MUTEX_NOT_OWNED);
    c->r[0] = 0;
    c->r[1] = 0;
    c->r[2] = 5;
    c->r[3] = 0;
    CHECK_EQ(call(c, K, 0x8516D040u), RL_OK);
    uint32_t evf = c->r[0];
    c->r[0] = evf;
    c->r[1] = 0;
    c->r[2] = 0;
    c->r[3] = 0;
    CHECK_EQ(call(c, K, 0x83C0E2AFu), RL_OK);
    CHECK_EQ(c->r[0], SCE_KERNEL_ERROR_ILLEGAL_PATTERN);
    c->r[0] = evf;
    c->r[1] = 4;
    c->r[2] = 4;
    c->r[3] = DATA + 0x14u;
    CHECK_EQ(call(c, K, 0x83C0E2AFu), RL_OK);
    CHECK_EQ(c->r[0], SCE_OK);
    CHECK_EQ(vita_read32(DATA + 0x14u), 5u);
    c->r[0] = evf;
    c->r[1] = 4;
    c->r[2] = 1;
    c->r[3] = 0;
    c->r[13] = DATA + 0x18u;
    vita_write32(DATA + 0x18u, DATA + 0x1Cu);
    vita_write32(DATA + 0x1Cu, 0);
    CHECK_EQ(call(c, K, 0x83C0E2AFu), RL_OK);
    CHECK_EQ(c->r[0], SCE_KERNEL_ERROR_WAIT_TIMEOUT);
}

TEST(a_higher_priority_worker_runs_as_main_signals)
{
    if (!T_FIXTURE(boot()))
        return;
    uint32_t code = 99;
    CHECK_EQ(vita_run_main(TEXT, &code), 0);
    CHECK_EQ(code, 7u);
    char got[8] = { 0 };
    vita_read(DATA + 4u, got, vita_read32(DATA) < 7u ? vita_read32(DATA) : 7u);
    CHECK(!strcmp(got, "MWFE"));
}

TEST(an_unimplemented_import_stops_the_program)
{
    if (!T_FIXTURE(boot()))
        return;
    uint32_t code = 0;
    CHECK_EQ(vita_run_main(TEXT + 0x200u, &code), 0);
    CHECK_EQ(code, RL_EXIT_SOFTWARE);
}
