/** @file runner_test.c
 * @brief Exercises native banked boot, redispatch and timed frame exit with synthetic lifted functions.
 */
#include "m6809.h"
#include "runner.h"
#include "vectrexmain.h"

#define ENTRY 0x20u

static uint8_t bank_bytes[2];
static uint16_t boot_s;
static uint8_t boot_dp;

static uint64_t bank_zero(rl_ctx *c, uint8_t *mem)
{
    bank_bytes[0] = (uint8_t)rl_io_read(c, mem, ENTRY, 1);
    rl_sched_stall(c->thread->clock, 30000);
    return (uint64_t)rl_sync(c, mem, ENTRY);
}

static uint64_t bank_one(rl_ctx *c, uint8_t *mem)
{
    bank_bytes[1] = (uint8_t)rl_io_read(c, mem, ENTRY, 1);
    boot_s = c->s;
    boot_dp = c->dp;
    rl_io_write(c, mem, 0xD000u, 1, 0x81u);
    rl_io_write(c, mem, 0xD002u, 1, 0xFFu);
    c->pend.kind = RL_PEND_REDIRECT;
    c->pend.pc = ENTRY;
    return RL_PENDING;
}

TEST(vectrex_boots_the_pb6_bank_and_reselects_it_on_redirect)
{
    static const uint8_t cart[VECTREX_CART_MAX] = {[ENTRY] = 0x11u, [0x8000u + ENTRY] = 0x22u};
    static const rl_fn_entry fn[] = {{ENTRY, 1, 0, bank_zero}, {ENTRY, 1, 0, bank_one}};
    static const rl_unit units[] = {{.fns = fn, .fn_count = 1}, {.fns = fn + 1, .fn_count = 1}};
    static const rl_vectrex_banked banked[] = {{0, &units[0]}, {1, &units[1]}};
    static const rl_vectrex_entry entries[] = {{0, ENTRY}, {1, ENTRY}};
    const rl_vectrex_program program = {.title = "synthetic",
                                        .cart = cart,
                                        .cart_len = sizeof cart,
                                        .banked = banked,
                                        .banked_count = 2,
                                        .entries = entries,
                                        .entry_count = 2};
    char *argv[] = {"vectrex", "--headless", "--no-audio", "--frames", "1", NULL};
    CHECK_EQ(rl_vectrex_main(&program, 5, argv), 0);
    CHECK_EQ(bank_bytes[1], 0x22u);
    CHECK_EQ(bank_bytes[0], 0x11u);
    CHECK_EQ(boot_s, 0xCBEAu);
    CHECK_EQ(boot_dp, 0xD0u);
}
