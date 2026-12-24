/**
 * @file main_test.c
 * @brief The program layer's code in work RAM: dispatch finds the group
 * whose bytes are in RAM at the address, and a group's sync point lets its
 * code go on only while RAM holds the bytes it was lifted from; a return
 * that does not go back to its call redirects there.
 */
#include "runner.h"
#include "ngpmain.h"
#include "core.h"
#include "ngprun.h"
#include "tlcs900h.h"

#include <string.h>

static uint64_t fn_a(rl_ctx *c, uint8_t *mem)
{
    (void)c;
    (void)mem;
    return 1;
}

static uint64_t fn_b(rl_ctx *c, uint8_t *mem)
{
    (void)c;
    (void)mem;
    return 2;
}

static const rl_fn_entry fns_a[] = {{0x6000u, 1u, RL_FN_FRAGMENT, fn_a}};
static const rl_fn_entry fns_b[] = {{0x6000u, 1u, RL_FN_FRAGMENT, fn_b}};
static const rl_unit unit_a = {.fn_count = 1, .fns = fns_a, .name = "r0"};
static const rl_unit unit_b = {.fn_count = 1, .fns = fns_b, .name = "r1"};
static const rl_ngp_ram_insn insns_a[] = {{0x6000u, 1u, {0x0E}}};
static const rl_ngp_ram_insn insns_b[] = {{0x6000u, 2u, {0x68, 0xFE}}};
static const rl_ngp_ram_group groups[] = {{insns_a, 1u, &unit_a}, {insns_b, 1u, &unit_b}};
static const rl_ngp_program prog = {.title = "t", .rams = groups, .ram_count = 2};

static uint8_t mem[0x1000000];

TEST(ram_dispatch_takes_the_group_whose_bytes_are_in_ram)
{
    rl_ngp_ram_install(&prog);
    memset(mem, 0, sizeof mem);
    mem[0x6000] = 0x0E;
    CHECK(rl_ngp_ram_find(mem, 0x6000) == fn_a);
    mem[0x6000] = 0x68;
    mem[0x6001] = 0xFE;
    CHECK(rl_ngp_ram_find(mem, 0x6000) == fn_b);
    mem[0x6001] = 0xFF;
    CHECK(rl_ngp_ram_find(mem, 0x6000) == NULL);
    CHECK(rl_ngp_ram_find(mem, 0x6001) == NULL);
    CHECK(rl_ngp_ram_find(mem, 0x200000) == NULL);
}

TEST(a_return_to_another_address_than_its_call_redirects_there)
{
    (void)rl_core_init(rl_ngp_guest(), rl_tlcs900h_cpu());
    struct rl_thread *t = rl_thread_alloc();
    CHECK(t != NULL);
    rl_ctx *c = t->ctx;
    rl_ngp_ram_install(&prog);
    c->time.budget = 1000;
    rl_pending *p = &rl_common(c)->pend;
    p->kind = 0;
    CHECK_EQ(rl_ngp_sync(c, mem, 0x201000u, RL_NGP_SYNC_CALL, 0x200105u), RL_OK);
    CHECK_EQ(rl_ngp_sync(c, mem, 0xFF1000u, RL_NGP_SYNC_CALL, 0x200109u), RL_OK);
    CHECK_EQ(rl_ngp_sync(c, mem, 0x200105u, RL_NGP_SYNC_RETURN, 0), RL_OK);
    CHECK(p->kind != RL_PEND_REDIRECT);
    CHECK_EQ(rl_ngp_sync(c, mem, 0x201000u, RL_NGP_SYNC_CALL, 0x200105u), RL_OK);
    CHECK_EQ(rl_ngp_sync(c, mem, 0x200140u, RL_NGP_SYNC_RETURN, 0), RL_PENDING);
    CHECK_EQ(p->kind, RL_PEND_REDIRECT);
    CHECK_EQ(p->pc, 0x200140u);
    memset(mem + 0x6000, 0, 2);
    p->kind = 0;
    CHECK_EQ(rl_ngp_sync(c, mem, 0x6000u, RL_NGP_SYNC_RAM, 0), RL_PENDING);
    CHECK_EQ(p->pc, 0x6000u);
    mem[0x6000] = 0x0E;
    p->kind = 0;
    CHECK_EQ(rl_ngp_sync(c, mem, 0x6000u, RL_NGP_SYNC_RAM, 0), RL_OK);
    CHECK(rl_ngp_stats_get()->return_redirects >= 1);
    rl_thread_free(t);
}
