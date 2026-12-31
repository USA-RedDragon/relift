#include "ps_answer.h"
#include <sys/types.h>

extern _Thread_local ssize_t (*test_orbis_pread_size)(size_t, off_t);
static _Thread_local size_t answer_reads;

static ssize_t answer_trace(size_t bytes, off_t offset)
{
    (void)offset;
    answer_reads += bytes;
    return (ssize_t)bytes;
}

static bool answer_setup(rl_ps_draw_owner *owner)
{
    ps_writer writer = { ps_refill_setup(), { 11, 22, 33 } };
    if (!writer.io || ps_write_alias(&writer) ||
        ps_map(writer.io, owner_ranges[2].addr, 4 * page_bytes, 1, RL_ORBIS_PROT_GPU_READ | RL_ORBIS_PROT_GPU_WRITE) ||
        !rl_ps_versions_lock())
        return false;
    answer_reads = 0;
    test_orbis_pread_size = answer_trace;
    return !rl_ps_draw_own_locked(owner, owner_ranges + 2, 1);
}

static rl_ps_launch answer_launch(const rl_ps_draw_owner *owner)
{
    return (rl_ps_launch){ .ownership = RL_PS_ISOLATED_FIXTURE, .owner = owner,
                           .user = { 0, 0, (uint32_t)ps_gpu, (uint32_t)(ps_gpu >> 32) },
                           .users = 4, .written = 12, .root = 2, .offset = RL_ORBIS_PAGE - 4, .words = 2,
                           .extent = 3 * RL_ORBIS_PAGE, .version = 5, .epoch = UINT64_C(0x300000007),
                           .attempt = 2, .repeats = 6 };
}

static rl_ps_request answer_demand(const rl_ps_launch *l)
{
    uint64_t va = (((uint64_t)l->user[3] << 32) | l->user[2]) + l->offset;
    return (rl_ps_request){ 1, 1, 7, 3, l->attempt, 0, 2, 5, l->offset, (uint32_t)va, (uint32_t)(va >> 32), l->words };
}

static bool answer_refused(const rl_ps_launch *l, const rl_ps_request *q, const char *reason)
{
    rl_ps_reply result = rl_ps_answer_locked(l, q, &ps_clean);
    return result.action == RL_PS_STOP && same_reason(result.stop, reason) && !result.receipt.token;
}

TEST(orbis_ps_answer_fields)
{
    rl_ps_draw_owner owner;
    CHECK(answer_setup(&owner));
    rl_ps_launch l = answer_launch(&owner);
    rl_ps_request q = answer_demand(&l), bad = q;
    bad.lo += 4;
    CHECK(answer_refused(&l, &bad, "PS retry address"));
    bad = q;
    bad.words = 1;
    CHECK(answer_refused(&l, &bad, "PS retry count"));
    bad = q;
    bad.epoch_hi++;
    CHECK(answer_refused(&l, &bad, "PS answer epoch"));
    bad = q;
    bad.attempt = 0;
    CHECK(answer_refused(&l, &bad, "PS answer attempt"));
    bad = q;
    bad.claimed = 0;
    CHECK(answer_refused(&l, &bad, "PS answer request"));
    bad = q;
    bad.version++;
    CHECK(answer_refused(&l, &bad, "PS retry source mismatch"));
    uint32_t fault = 1;
    CHECK(same_reason(rl_ps_answer_locked(&l, &q, &fault).stop, "PS read shader fault"));
    l.repeats = RL_PS_REPEATS;
    CHECK(answer_refused(&l, &q, "PS retry limit 32"));
    l.repeats = 6;
    l.written = 4;
    CHECK(answer_refused(&l, &q, "PS answer launch"));
    l.written = 12;
    l.ownership = RL_PS_UNPROVEN;
    CHECK(answer_refused(&l, &q, "PS answer ownership"));
    CHECK_EQ(answer_reads, 0);
    test_orbis_pread_size = NULL;
    rl_ps_versions_unlock();
}

TEST(orbis_ps_answer_bounds)
{
    rl_ps_draw_owner owner;
    CHECK(answer_setup(&owner));
    rl_ps_launch l = answer_launch(&owner);
    l.offset = 2 * RL_ORBIS_PAGE;
    rl_ps_request q = answer_demand(&l);
    CHECK_EQ(rl_ps_answer_locked(&l, &ps_empty, &ps_clean).action, RL_PS_COMPLETE);
    CHECK(answer_refused(&l, &q, "PS read unmapped"));
    l.offset -= 4;
    q = answer_demand(&l);
    CHECK(answer_refused(&l, &q, "PS read unmapped"));
    l.extent = l.offset + 4;
    CHECK(answer_refused(&l, &q, "PS read bounds"));
    l.extent = 4 * RL_ORBIS_PAGE;
    l.offset = 3 * RL_ORBIS_PAGE;
    q = answer_demand(&l);
    CHECK(answer_refused(&l, &q, "PS read target alias"));
    l.offset = 0;
    l.user[2] = UINT32_MAX - 3;
    l.user[3] = 65535;
    q = answer_demand(&l);
    CHECK(answer_refused(&l, &q, "PS read wrap"));
    CHECK_EQ(answer_reads, 0);
    l = answer_launch(&owner);
    l.offset = 2 * RL_ORBIS_PAGE - 4;
    l.words = 1;
    q = answer_demand(&l);
    CHECK_EQ(rl_ps_answer_locked(&l, &q, &ps_clean).action, RL_PS_REPEAT);
    CHECK_EQ(answer_reads, 4);
    test_orbis_pread_size = NULL;
    rl_ps_versions_unlock();
}

TEST(orbis_ps_answer_remap)
{
    ps_writer writer = { ps_refill_setup(), { 44, 55, 66 } };
    CHECK(writer.io && rl_ps_versions_lock());
    rl_ps_draw_owner owner;
    rl_ps_draw_range range = { ps_gpu, 4, false };
    CHECK(!rl_ps_draw_own_locked(&owner, &range, 1));
    rl_ps_launch l = answer_launch(&owner);
    rl_ps_request q = answer_demand(&l);
    const rl_ps_reply result = rl_ps_answer_locked(&l, &q, &ps_clean);
    CHECK_EQ(result.action, RL_PS_REPEAT);
    rl_ps_versions_unlock();
    CHECK(!ps_write_alias(&writer));
    uint32_t changed;
    CHECK(rl_orbis_agc_read(ps_gpu + RL_ORBIS_PAGE, &changed, sizeof changed));
    CHECK_EQ(changed, 55);
    CHECK_EQ(result.receipt.answer.data[1], 0);
    l.resident = &result.receipt;
    l.attempt++;
    l.repeats++;
    CHECK(rl_ps_versions_lock());
    CHECK(answer_refused(&l, &ps_empty, "PS owner mapping changed"));
    rl_ps_versions_unlock();
}

TEST(orbis_ps_answer_history)
{
    rl_ps_draw_owner owner;
    CHECK(answer_setup(&owner));
    rl_ps_launch l = answer_launch(&owner);
    rl_ps_request q = answer_demand(&l);
    uint32_t view[33], expected[33] = { 7, 3, 2, 5, 3 * RL_ORBIS_PAGE };
    CHECK(!rl_ps_answer_view_locked(&l, view));
    CHECK(!memcmp(view, expected, sizeof view));
    CHECK_EQ(rl_ps_answer_locked(&l, &ps_empty, &ps_clean).action, RL_PS_COMPLETE);
    CHECK_EQ(answer_reads, 0);
    const rl_ps_reply result = rl_ps_answer_locked(&l, &q, &ps_clean);
    CHECK_EQ(result.action, RL_PS_REPEAT);
    CHECK(result.receipt.token && !result.stop);
    CHECK_EQ(answer_reads, 8);
    rl_ps_versions_unlock();
    l.resident = &result.receipt;
    l.attempt++;
    l.repeats++;
    q.attempt++;
    expected[2]++;
    memcpy(expected + 5, &q, sizeof q);
    expected[17] = 11;
    expected[18] = 22;
    CHECK(rl_ps_versions_lock());
    CHECK(!rl_ps_answer_view_locked(&l, view));
    CHECK(!memcmp(view, expected, sizeof view));
    CHECK_EQ(result.receipt.answer.request.attempt, 2);
    CHECK(answer_refused(&l, &q, "PS retry no progress"));
    CHECK_EQ(rl_ps_answer_locked(&l, &ps_empty, &ps_clean).action, RL_PS_COMPLETE);
    rl_versions_write_locked(ps_gpu + RL_ORBIS_PAGE, 1);
    CHECK(answer_refused(&l, &ps_empty, "PS answer changed"));
    CHECK(same_reason(rl_ps_answer_view_locked(&l, view), "PS answer changed"));
    CHECK_EQ(answer_reads, 8);
    test_orbis_pread_size = NULL;
    rl_ps_versions_unlock();
}
