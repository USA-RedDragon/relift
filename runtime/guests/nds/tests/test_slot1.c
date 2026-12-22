/**
 * @file test_slot1.c
 * @brief A synthetic full-duplex Slot-1 peripheral driven through the MMIO bus.
 */
#include "slot1.h"
#include "ndst.h"
#include "nds_int.h"

#define AUXCNT 0x040001A0u
#define AUXDATA 0x040001A2u

typedef struct probe {
    unsigned count;
    char events[16];
    uint64_t ticks[16];
} probe;

static void record(probe *p, char event, uint64_t tick)
{
    if (p->count < sizeof p->events) {
        p->events[p->count] = event;
        p->ticks[p->count] = tick;
    }
    p->count++;
}

static void edge(void *opaque, bool selected, uint64_t tick) { record(opaque, selected ? '[' : ']', tick); }

static uint8_t exchange(void *opaque, uint8_t tx, uint64_t tick)
{
    record(opaque, (char)tx, tick);
    return (uint8_t)~tx;
}

static rl_nds_slot1_device device(probe *p)
{
    return (rl_nds_slot1_device){.opaque = p, .select = edge, .transfer = exchange};
}

TEST(slot1_hold_covers_the_final_byte_and_busy_writes_do_not_clock)
{
    ndst *t = ndst_new();
    ndst_to(t, RL_NDS_ARM7, 10000);
    probe p = {0};
    rl_nds_slot1_device d = device(&p);
    CHECK_EQ(rl_nds_slot1_install(t->m, &d), 0);
    CHECK(rl_nds_slot1_install(t->m, &d) != 0);
    d.transfer = NULL;
    w9(t, AUXDATA, 1, 'x');
    w9(t, AUXCNT, 2, 0xA040);
    w9(t, AUXDATA + 1, 1, 'x');
    CHECK_EQ(p.count, 0);
    ndst_to(t, RL_NDS_ARM9, 10);
    w9(t, AUXDATA, 2, 'a');
    CHECK_EQ(p.count, 2);
    CHECK_EQ(p.ticks[0], 10);
    CHECK_EQ(p.ticks[1], 10);
    CHECK_EQ(r9(t, AUXDATA, 1), (uint8_t)~'a');
    ndst_to(t, RL_NDS_ARM9, 142);
    CHECK(r9(t, AUXCNT, 2) & 0x80);
    w9(t, AUXDATA, 1, 'x');
    ndst_to(t, RL_NDS_ARM9, 144);
    CHECK(!(r9(t, AUXCNT, 2) & 0x80));
    w9(t, AUXCNT, 2, 0xA000);
    CHECK_EQ(p.count, 2);
    w9(t, AUXDATA, 1, 'b');
    CHECK_EQ(r9(t, AUXDATA, 2), (uint8_t)~'b');
    CHECK_EQ(p.count, 4);
    CHECK(!memcmp(p.events, "[ab]", 4));
    CHECK_EQ(p.ticks[2], 144);
    CHECK_EQ(p.ticks[3], 144);
}

static void reset(void *opaque, uint64_t tick) { record(opaque, 'R', tick); }
static void destroy(void *opaque) { record(opaque, 'D', 0); }

TEST(slot1_disable_mode_change_reset_and_teardown)
{
    ndst *t = ndst_new();
    ndst_to(t, RL_NDS_ARM7, 10000);
    probe p = {0};
    rl_nds_slot1_device d = device(&p);
    d.reset = reset;
    d.destroy = destroy;
    CHECK_EQ(rl_nds_slot1_install(t->m, &d), 0);
    w9(t, AUXCNT, 4, 0x61A040);
    ndst_to(t, RL_NDS_ARM9, 200);
    w9(t, AUXCNT + 1, 1, 0x80);
    w9(t, AUXCNT, 2, 0);
    CHECK_EQ(p.count, 4);
    CHECK_EQ(p.ticks[3], 200);
    w9(t, AUXCNT, 4, 0x62A040);
    w9(t, AUXCNT, 2, 0);
    CHECK_EQ(p.count, 7);
    ndst_to(t, RL_NDS_ARM9, 400);
    w9(t, AUXCNT, 4, 0x63A040);
    nds_cart_reset(t->m);
    CHECK_EQ(p.count, 11);
    CHECK_EQ(p.ticks[10], 400);
    rl_sched_destroy(t->s);
    rl_nds_destroy(t->m);
    CHECK_EQ(p.count, 12);
    CHECK(!memcmp(p.events, "R[a][b][c]RD", 12));
}

TEST(slot1_ireq_routes_at_delivery_and_can_be_cancelled)
{
    ndst *t = ndst_new();
    probe p = {0};
    rl_nds_slot1_device d = device(&p);
    CHECK(rl_nds_slot1_ireq(t->m, 1) != 0);
    CHECK_EQ(rl_nds_slot1_install(t->m, &d), 0);
    CHECK_EQ(rl_nds_slot1_ireq(t->m, 10), 0);
    CHECK_EQ(rl_nds_slot1_ireq(t->m, 30), 0);
    w9(t, 0x04000204, 2, 0x0800);
    ndst_both(t, 28);
    CHECK_EQ(r7(t, 0x04000214, 4), 0);
    CHECK_EQ(r9(t, 0x04000214, 4), 0);
    ndst_both(t, 30);
    CHECK_EQ(r7(t, 0x04000214, 4), RL_NDS_IRQ_CARD_IREQ);
    CHECK_EQ(r9(t, 0x04000214, 4), RL_NDS_IRQ_CARD_IREQ);
    w7(t, 0x04000214, 4, RL_NDS_IRQ_CARD_IREQ);
    w9(t, 0x04000214, 4, RL_NDS_IRQ_CARD_IREQ);
    CHECK_EQ(rl_nds_slot1_ireq(t->m, 40), 0);
    CHECK_EQ(rl_nds_slot1_ireq(t->m, UINT64_MAX), 0);
    ndst_both(t, 50);
    CHECK_EQ(r7(t, 0x04000214, 4), 0);
    CHECK_EQ(r9(t, 0x04000214, 4), 0);
    CHECK_EQ(rl_nds_slot1_ireq(t->m, 60), 0);
    nds_cart_reset(t->m);
    ndst_both(t, 70);
    CHECK_EQ(r7(t, 0x04000214, 4), 0);
    CHECK_EQ(r9(t, 0x04000214, 4), 0);
    CHECK_EQ(rl_nds_slot1_ireq(t->m, 80), 0);
    w9(t, 0x04000204, 2, 0);
    ndst_both(t, 80);
    CHECK_EQ(r7(t, 0x04000214, 4), 0);
    CHECK_EQ(r9(t, 0x04000214, 4), RL_NDS_IRQ_CARD_IREQ);
}
