/**
 * @file test_spu_thread.c
 * @brief SPU threads on host threads without a lifted program: a hand-made
 * unit for a small SPU ELF whose entry blocks on the inbound mailbox, so the
 * PPE side's writes must wake it (more writes than the mailbox holds, so the
 * writer blocks too), and a sys_spu_thread_write_ls value it reads back.
 */
#include "ps3.h"
#include "spu.h"
#include "runner.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#define IMAGE 0x10000u
#define WORDS 9u

static uint64_t mbox_entry(rl_ctx *c, uint8_t *mem)
{
    uint32_t sum = 0;
    for (unsigned i = 0; i < WORDS; i++)
        sum = sum * 3u + (uint32_t)(rl_spu_rdch(c, RL_SPU_RD_IN_MBOX) >> 96);
    sum ^= (uint32_t)mem[0x100] << 24 | (uint32_t)mem[0x101] << 16 | (uint32_t)mem[0x102] << 8 | mem[0x103];
    rl_spu_wrch(c, RL_SPU_WR_OUT_MBOX, (rl_u128)sum << 96);
    rl_spu_trap(c, mem, RL_SPU_TRAP_STOP | RL_PS3_SPU_STOP_THREAD_EXIT);
    return 0;
}

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static void put16(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}

static const rl_fn_entry g_fns[] = {{.guest_addr = 0x200, .guest_size = 4, .fn = mbox_entry}};
static char g_name[32];
static rl_unit g_unit = {.fn_count = 1, .fns = g_fns, .name = g_name};

TEST(ps3_spu_threads_block_on_the_inbound_mailbox_and_the_ppe_side_wakes_them)
{
    static const rl_guest_desc guest = {.name = "ps3", .page_size = 0x1000, .address_bits = 32, .tick_hz = 79800000};
    CHECK_EQ(rl_core_init(&guest, rl_spu_cpu()), 0);
    CHECK(rl_ps3_mem_init());
    CHECK(rl_ps3_map(IMAGE, 0x1000));
    for (unsigned i = 0; i < 4; i++)
        CHECK(rl_ps3_map(RL_PS3_SPU_LS_BASE + i * RL_PS3_SPU_LS_STRIDE, RL_SPU_LS_SIZE));
    uint8_t *b = rl_ps3_mem() + IMAGE;
    memset(b, 0, 0x300);
    memcpy(b, "\x7f" "ELF\x01\x02\x01", 7);
    put16(b + 18, 23);
    put32(b + 24, 0x200);
    put32(b + 28, 52);
    put16(b + 42, 32);
    put16(b + 44, 1);
    put32(b + 52, 1);
    put32(b + 56, 0x200);
    put32(b + 60, 0x200);
    put32(b + 68, 0x10);
    snprintf(g_name, sizeof g_name, "spu_%016" PRIx64, rl_ps3_spu_hash(b, rl_ps3_spu_elf_size(IMAGE)));
    CHECK(rl_ps3_spu_add_unit(&g_unit));
    for (unsigned round = 0; round < 20; round++) {
        uint64_t args[4] = {0};
        char why[192] = "";
        for (unsigned t = 0; t < 4; t++)
            CHECK(rl_ps3_spu_start(t, IMAGE, args, why, sizeof why));
        for (unsigned t = 0; t < 4; t++)
            CHECK(rl_ps3_spu_ls_write(t, 0x100, 4, 0x5A000000u + t));
        rl_sleep_ns(round == 0 ? 20000000u : 0u);
        for (unsigned w = 0; w < WORDS; w++)
            for (unsigned t = 0; t < 4; t++)
                CHECK(rl_ps3_spu_write_mb(t, 7u * w + t));
        for (unsigned t = 0; t < 4; t++) {
            uint32_t stop = 0, status = 0, want = 0;
            CHECK(rl_ps3_spu_join(t, &stop, &status, why, sizeof why));
            for (unsigned w = 0; w < WORDS; w++)
                want = want * 3u + 7u * w + t;
            CHECK_EQ(stop, RL_PS3_SPU_STOP_THREAD_EXIT);
            CHECK_EQ(status, want ^ (0x5A000000u + t));
        }
    }
}
