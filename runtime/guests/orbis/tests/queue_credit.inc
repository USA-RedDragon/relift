#include "ps_draw_submit.h"

enum credit_case { CREDIT_OFF, CREDIT_REMAP, CREDIT_SHUTDOWN };

static void credit_refusal(const char *expected)
{
    rl_ps_submit s = {0};
    atomic_uint pending = 0;
    atomic_bool cancelled = false;
    rl_ps_draw_range range = { FENCE, 4, true };
    const char *why = rl_ps_submit_begin(&s, RL_PS_ISOLATED_FIXTURE, &range, 1, &pending, &cancelled);
    if (!why || strcmp(why, expected)) {
        fprintf(stderr, "submit expected %s, got %s\n", expected, why ? why : "admitted");
        _exit(162);
    }
}

static enum credit_case credit_mode;
static atomic_bool credit_entered, credit_execute, credit_written, credit_release;
static atomic_uint credit_seen;

static void credit_before(uint64_t addr)
{
    if (addr == WORDS) {
        credit_entered = true;
        while (!credit_execute)
            sched_yield();
    } else if (addr == WORDS + 64) {
        credit_seen = rl_orbis_acb_outstanding();
        credit_refusal(credit_seen ? "PS submit ACB" : "PS submit DCB");
    }
}

static void credit_after(uint64_t addr)
{
    if (addr != WORDS)
        return;
    credit_written = true;
    while (!credit_release && !rl_orbis_queue_cancelled())
        sched_yield();
    if (rl_orbis_acb_outstanding() != 2)
        _exit(150);
}

static void credit_observe(unsigned expected)
{
    rl_orbis_call dcb = { .a = { DCB + 32 } };
    credit_seen = UINT32_MAX;
    if (h_sceAgcDriverSubmitDcb(&dcb) || rl_ld32(rl_orbis_mem(), FENCE) != 3)
        _exit(151);
    unsigned seen = credit_seen;
    if (seen != expected) {
        fprintf(stderr, "graphics saw %u ACB credits, expected %u\n", seen, expected);
        _exit(152);
    }
}

static void credit_start(void)
{
    const int flags = RL_ORBIS_MAP_ANON | RL_ORBIS_MAP_PRIVATE;
    const int prot = RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE | RL_ORBIS_PROT_GPU_READ | RL_ORBIS_PROT_GPU_WRITE;
    uint64_t addr;
    if (rl_orbis_map_fixed(DATA, RL_ORBIS_PAGE, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE) ||
        rl_orbis_mmap(0, RL_ORBIS_PAGE, prot, flags, -1, 0, &addr))
        _exit(153);
    uint8_t *mem = rl_orbis_mem();
    rl_st32(mem, addr, 17);
    for (unsigned i = 0; i < 3; ++i) {
        uint64_t dst = i == 2 ? FENCE : addr;
        const uint32_t words[] = { 0xc0033700, 0x100200, (uint32_t)dst, (uint32_t)(dst >> 32), i + 1 };
        memcpy(mem + WORDS + 32 * i, words, sizeof words);
        rl_st64(mem, DCB + 16 * i, WORDS + 32 * i);
        rl_st32(mem, DCB + 16 * i + 8, 5);
        rl_st32(mem, DCB + 16 * i + 12, i == 2);
    }
    credit_refusal("PS submit live");
    credit_observe(0);
    rl_orbis_call acb = { .a = { 0x20, DCB } };
    if (h_sceAgcDriverSubmitAcb(&acb))
        _exit(154);
    while (!credit_entered)
        sched_yield();
    credit_observe(1);
    acb.a[1] += 16;
    if (h_sceAgcDriverSubmitAcb(&acb))
        _exit(155);
    credit_observe(2);
    uint32_t value;
    if (!rl_orbis_read(addr, &value, sizeof value) || value != 17)
        _exit(156);
    if (credit_mode == CREDIT_REMAP) {
        uint64_t next;
        if (rl_orbis_munmap(addr, RL_ORBIS_PAGE) || rl_orbis_read(addr, &value, sizeof value) ||
            rl_orbis_acb_outstanding() != 2 ||
            rl_orbis_mmap(addr, RL_ORBIS_PAGE, prot, flags | RL_ORBIS_MAP_FIXED, -1, 0, &next) || next != addr ||
            !rl_orbis_read(next, &value, sizeof value) || value || rl_orbis_acb_outstanding() != 2)
            _exit(157);
    }
    credit_execute = true;
    while (!credit_written)
        sched_yield();
    if (!rl_orbis_read(addr, &value, sizeof value) || value != 1)
        _exit(158);
    credit_observe(2);
    if (credit_mode == CREDIT_SHUTDOWN) {
        rl_orbis_queue_shutdown();
        credit_refusal("PS submit cancelled");
    } else {
        credit_release = true;
        while (rl_orbis_acb_outstanding())
            sched_yield();
        credit_observe(0);
    }
    if (rl_orbis_acb_outstanding() || !rl_orbis_read(addr, &value, sizeof value) ||
        value != (credit_mode == CREDIT_SHUTDOWN ? 1u : 2u) || rl_orbis_munmap(addr, RL_ORBIS_PAGE))
        _exit(159);
}

static int credit_child(void *arg)
{
    alarm(15);
    credit_mode = *(enum credit_case *)arg;
    if (setenv("RELIFT_ORBIS_ASSUME", "AgcQueueWorkers", 1))
        return 160;
    rl_orbis_program p = { .name = "credit", .gfx10 = true, .import_count = 1 };
    return rl_orbis_run(&p) == 67 && credit_written && !rl_orbis_acb_outstanding() ? 0 : 161;
}

static void credit_check(enum credit_case mode)
{
    char out[4096];
    int rc = in_child(credit_child, &mode, out, sizeof out);
    if (rc)
        fprintf(stderr, "queue credit exit %d: %s\n", rc, out);
    CHECK_EQ(rc, 0);
}

TEST(orbis_queue_credit_remap) { credit_check(CREDIT_REMAP); }
TEST(orbis_queue_credit_shutdown) { credit_check(CREDIT_SHUTDOWN); }
