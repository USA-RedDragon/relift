#include "runner.h"
#include "gbmain.h"
#include "relift/pad_audio.h"

static uint8_t motors[2];
static unsigned motor_events;

static rl_pad_output_result capture_motor(uint32_t player, rl_pad_output_kind kind, const uint8_t *value, size_t bytes)
{
    if (player != 0 || kind != RL_PAD_OUTPUT_RUMBLE || bytes != sizeof motors)
        return RL_PAD_OUTPUT_UNSUPPORTED;
    motors[0] = value[0];
    motors[1] = value[1];
    motor_events++;
    return RL_PAD_OUTPUT_ACCEPTED;
}

#if defined(__linux__)
int __wrap_rl_gbx_run(rl_ctx *c, uint8_t *mem, uint16_t pc);
int __wrap_rl_gbx_run(rl_ctx *c, uint8_t *mem, uint16_t pc)
{
    (void)c;
    (void)mem;
    (void)pc;
    return 0;
}

static bool fail_thread;
struct rl_thread *__real_rl_thread_alloc(void);
struct rl_thread *__wrap_rl_thread_alloc(void);
struct rl_thread *__wrap_rl_thread_alloc(void)
{
    if (fail_thread) {
        fail_thread = false;
        return NULL;
    }
    return __real_rl_thread_alloc();
}
#endif

#include "../exact.c"

TEST(gbx_mbc5_motor_writes_reach_host_output)
{
    static const rl_pad_hw host = {.output = capture_motor};
    static const uint8_t rom[0x8000] = {[0x147] = 0x1c};
    const uint8_t values[] = {0x08, 0x09, 0x01};
    uint8_t low[sizeof values];
    uint8_t high[sizeof values];
    unsigned events[sizeof values];
    rl_ctx c = {0};
    c.time.budget = -4;
    G.h = rlgbd_new(0, rom, sizeof rom);
    CHECK(G.h != NULL);
    rl_pad_hw_set(&host);
    for (size_t i = 0; i < sizeof values; i++) {
        (void)rlgbd_begin(G.h);
        G.off = 4;
        rl_gb_io_write(&c, NULL, 0x4000, 1, values[i]);
        rlgbd_end(G.h, 8);
        low[i] = motors[0];
        high[i] = motors[1];
        events[i] = motor_events;
    }
    rlgbd_free(G.h);
    G.h = NULL;
    rl_pad_hw_set(NULL);
    CHECK(low[0] > 0 || high[0] > 0);
    CHECK_EQ(events[0], 1u);
    CHECK_EQ(events[1], 1u);
    CHECK_EQ(events[2], 2u);
    CHECK_EQ(low[2], 0u);
    CHECK_EQ(high[2], 0u);
}

static uint64_t bank_entry(rl_ctx *c, uint8_t *mem)
{
    (void)c;
    (void)mem;
    return RL_OK;
}

#if defined(__linux__)
TEST(gbx_start_can_retry_after_thread_failure)
{
    static const rl_fn_entry fn = {0x4001, 1, 0, bank_entry};
    static const rl_fn_info info = {0x4001, 0x4001, 1, 0, bank_entry, "bank", "bank"};
    static const rl_fn_map map = {RL_FN_MAP_VERSION, 1, &info, "bank", "bank", 0x4001, NULL, NULL};
    static const rl_fn_map *maps[] = {&map};
    const rl_unit u = {.abi_version = RL_ABI_VERSION, .ctx_size = sizeof(rl_ctx), .fn_count = 1,
                       .fns = &fn, .maps = maps, .map_count = 1};
    const rl_gb_unit units[] = {{&u, 1}};
    static const uint8_t rom[0x8000] = {[0x100] = 0x18, [0x101] = 0xfe};
    const rl_gb_program p = {.rom = rom, .rom_len = sizeof rom, .model = "dmg", .units = units, .unit_count = 1};
    char *args[] = {"gb", "--headless", "--no-audio"};
    fail_thread = true;
    CHECK_EQ(rl_gb_main(&p, 3, args), 1);
    CHECK(!fail_thread);
    rl_fn_hit hit;
    CHECK(!rl_dispatch_find(WINDOW) && !bank_fn(1, 0x4001) && !rl_fn_find_guest(0x4001, &hit));
    CHECK_EQ(rl_dispatch_set(0, bank_entry), -1);
    CHECK_EQ(rl_gb_main(&p, 3, args), 0);
    CHECK(rl_dispatch_find(WINDOW) && bank_fn(1, 0x4001) == bank_entry && rl_fn_find_guest(0x4001, &hit));
}
#endif

static int register_bank(const rl_unit *u, uint32_t bank)
{
    rl_startup *tx = rl_startup_begin();
    if (add_unit(tx, &G, u, bank) != 0) {
        rl_startup_abort(tx);
        return -1;
    }
    return rl_startup_commit(tx);
}

static void check_failed_bank_registration(bool populated)
{
    const uint32_t bank = 1;
    const uint16_t pc = 0x4001;
    rl_fn_entry entry = {pc, 1, 0, bank_entry};
    rl_fn_info info = {pc, pc, 1, 0, bank_entry, "bank_entry", "bank_entry"};
    rl_fn_map first = {RL_FN_MAP_VERSION, 1, &info, "bank", "bank", pc, NULL, NULL};
    rl_fn_map second = {0, 0, NULL, "later", "later", pc, NULL, NULL};
    const rl_fn_map *maps[] = {&first, &second};
    const rl_unit unit = {.abi_version = RL_ABI_VERSION, .ctx_size = sizeof(rl_ctx), .fn_count = 1,
                          .fns = &entry, .map_count = 2, .maps = maps};
    rl_fn_entry old_entry = {pc - 1, 1, 0, bank_entry};
    const rl_unit old = {.abi_version = RL_ABI_VERSION, .ctx_size = sizeof(rl_ctx), .fn_count = 1, .fns = &old_entry};
    if (populated)
        CHECK_EQ(register_bank(&old, bank), 0);
    rl_fn *slots = G.banks[bank];
    CHECK_EQ(register_bank(&unit, bank), -1);
    rl_fn_hit hit;
    CHECK(!rl_fn_find_guest(pc, &hit));
    CHECK(bank_fn(bank, pc) == NULL);
    CHECK_EQ(report_find(pc, &hit), 0);
    CHECK(G.banks[bank] == slots);
    CHECK(G.bank_units[bank] == (populated ? &old : NULL));
    CHECK(bank_fn(bank, pc - 1) == (populated ? bank_entry : NULL));
    second.version = RL_FN_MAP_VERSION;
    CHECK_EQ(register_bank(&unit, bank), 0);
    CHECK(bank_fn(bank, pc) == bank_entry);
    CHECK_EQ(report_find(pc, &hit), 1);
    CHECK(hit.map == &first);
    CHECK(rl_fn_find_guest(pc, &hit) && hit.map == &first);
    free(G.banks[bank]);
    G.banks[bank] = NULL;
    G.bank_units[bank] = NULL;
    rl_fn_maps_reset();
}

TEST(gbx_failed_registration_leaves_an_empty_bank_untouched)
{
    check_failed_bank_registration(false);
}

TEST(gbx_failed_registration_leaves_a_populated_bank_untouched)
{
    check_failed_bank_registration(true);
}
