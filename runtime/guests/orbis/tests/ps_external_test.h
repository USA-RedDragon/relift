#include "ps_external.h"

static rl_ps_external external_before(void)
{
    if (!rl_ps_versions_lock())
        return (rl_ps_external){0};
    rl_ps_external before = rl_ps_external_snapshot_locked();
    rl_ps_versions_unlock();
    return before;
}

static bool external_stop(rl_ps_external before, const char *expected)
{
    if (!rl_ps_versions_lock())
        return false;
    const char *reason = rl_ps_external_refusal_locked(before);
    rl_ps_versions_unlock();
    if (!same_reason(reason, expected)) {
        fprintf(stderr, "external expected %s, got %s\n", expected, reason ? reason : "grant");
        return false;
    }
    return true;
}

static void *external_borrow(void *arg)
{
    uint32_t value;
    for (unsigned i = 0; i < 256; ++i)
        if (!rl_orbis_agc_read(owner_ranges[2].addr, &value, sizeof value) || value != 17)
            return arg;
    return NULL;
}

TEST(orbis_ps_external_borrow)
{
    uint32_t seed = 17;
    CHECK(owner_setup());
    CHECK(rl_orbis_agc_write(owner_ranges[2].addr, &seed, sizeof seed));
    rl_ps_draw_owner owner;
    CHECK(rl_ps_versions_lock());
    CHECK(!rl_ps_draw_own_locked(&owner, owner_ranges, 3));
    rl_ps_external before = rl_ps_external_snapshot_locked();
    rl_ps_versions_unlock();
    pthread_t worker;
    void *result;
    CHECK_EQ(pthread_create(&worker, NULL, external_borrow, &seed), 0);
    for (unsigned i = 0; i < 64; ++i)
        CHECK(external_before().map);
    CHECK_EQ(pthread_join(worker, &result), 0);
    CHECK(!result);
    CHECK(rl_ps_versions_lock());
    CHECK(!rl_ps_draw_owned_locked(&owner));
    rl_ps_versions_unlock();
    CHECK(external_stop(before, "PS external read"));
}

TEST(orbis_ps_external_label_read)
{
    uint64_t io = owner_setup();
    uint32_t seed = 71, got = 0;
    CHECK(io && rl_orbis_write(io, &seed, sizeof seed));
    rl_ps_external before = external_before();
    CHECK(before.map);
    CHECK(rl_orbis_queue_label(io, &got, NULL, sizeof got));
    CHECK_EQ(got, seed);
    CHECK(external_stop(before, "PS external read"));
    CHECK_EQ(external_before().reads, before.reads + 1);
}

TEST(orbis_ps_external_label_attempt)
{
    CHECK(owner_setup());
    uint32_t seed = 73, got = 51;
    CHECK(rl_orbis_agc_write(owner_ranges[2].addr, &seed, sizeof seed));
    rl_ps_external before = external_before();
    CHECK(before.map);
    CHECK(!rl_orbis_queue_label(owner_ranges[2].addr, &got, NULL, sizeof got));
    CHECK_EQ(got, 51);
    CHECK(external_stop(before, "PS external read"));
    CHECK_EQ(external_before().reads, before.reads + 1);
}

TEST(orbis_ps_external_pin)
{
    CHECK(owner_setup());
    rl_ps_external before = external_before();
    rl_orbis_direct_run run;
    size_t count;
    uint64_t token;
    CHECK_EQ(rl_orbis_direct_pin(owner_ranges[2].addr, 4, &run, 1, &count, &token), RL_DIRECT_OK);
    CHECK(!rl_ps_versions_lock());
    CHECK(rl_orbis_direct_unpin(token));
    CHECK(external_stop(before, "PS external pin"));
}

TEST(orbis_ps_external_video)
{
    CHECK(owner_setup());
    rl_ps_external before = external_before();
    rl_video_range range = { owner_ranges[2].addr, 4 };
    CHECK(rl_orbis_video_register(1, 0, 1, &range));
    CHECK(rl_orbis_video_enqueue(1, 0, 0));
    CHECK(rl_orbis_video_begin(1, 0, 0));
    CHECK(rl_orbis_video_cancel(1));
    CHECK(external_stop(external_before(), "PS external video"));
    CHECK(rl_orbis_video_end(1, 0));
    CHECK(external_stop(before, "PS external video"));
}

TEST(orbis_ps_external_alias)
{
    uint64_t io = owner_setup(), alias = ps_gpu + 5 * page_bytes;
    CHECK(io);
    rl_ps_external before = external_before();
    CHECK_EQ(ps_map(io, alias, 4 * page_bytes, 1, rw), 0);
    uint32_t value = 41;
    CHECK(rl_orbis_write(alias, &value, sizeof value));
    CHECK_EQ(rl_orbis_munmap(alias, page_bytes), 0);
    CHECK(external_stop(before, "PS external topology"));
    uint32_t got;
    CHECK(rl_orbis_agc_read(owner_ranges[2].addr, &got, sizeof got));
    CHECK_EQ(got, value);
}

TEST(orbis_ps_external_remap)
{
    uint64_t io = owner_setup();
    CHECK(io);
    rl_ps_external before = external_before();
    CHECK_EQ(rl_orbis_munmap(ps_gpu, 2 * page_bytes), 0);
    CHECK(!rl_orbis_mapped(ps_gpu, 4));
    CHECK_EQ(ps_map(io, ps_gpu, 2 * page_bytes, 2, RL_ORBIS_PROT_GPU_READ), 0);
    CHECK(rl_orbis_mapped(ps_gpu, 4));
    CHECK(external_stop(before, "PS external topology"));
}

TEST(orbis_ps_external_core_map)
{
    uint64_t io = owner_setup();
    CHECK(io);
    rl_ps_external before = external_before();
    rl_vm *vm = rl_orbis_vm();
    rl_vm_block original = rl_vm_query(vm, io);
    CHECK_EQ(rl_vm_set(vm, io, page_bytes, RL_VM_R, original.tag, RL_VM_KEEP), 0);
    CHECK_EQ(rl_vm_set(vm, io, page_bytes, original.perm, original.tag, RL_VM_KEEP), 0);
    CHECK_EQ(external_before().topology, before.topology);
    CHECK(external_stop(before, "PS external map"));
}

TEST(orbis_ps_external_first_touch)
{
    CHECK(owner_setup());
    rl_ps_external before = external_before();
    uint32_t value = 19;
    CHECK(rl_orbis_agc_write(owner_ranges[1].addr, &value, sizeof value));
    value = 0;
    CHECK(rl_orbis_agc_write(owner_ranges[1].addr, &value, sizeof value));
    CHECK(external_stop(before, "PS external write"));
    uint32_t target;
    CHECK(rl_orbis_agc_read(owner_ranges[2].addr, &target, sizeof target));
    CHECK_EQ(target, 0);
}

TEST(orbis_ps_external_mode)
{
    CHECK(owner_setup());
    rl_ps_external before = external_before();
    rl_orbis_versions_enable(false);
    CHECK(!rl_ps_versions_lock());
    rl_orbis_versions_enable(true);
    CHECK(external_stop(before, "PS external mode"));
}

TEST(orbis_ps_external_unsealed)
{
    uint64_t io = owner_setup();
    CHECK(io);
    uint8_t *borrowed = rl_orbis_mem() + io;
    rl_ps_external before = external_before();
    CHECK(before.map);
    *borrowed = 83;
    uint8_t observed;
    CHECK(rl_orbis_read(io, &observed, 1));
    CHECK_EQ(observed, 83);
    CHECK(same_reason(rl_ps_external_refusal_locked(before), "PS external unlocked"));
    CHECK_EQ(setenv("RELIFT_ORBIS_CALLS", "1", 1), 0);
    CHECK(!rl_ps_versions_lock());
    CHECK_EQ(unsetenv("RELIFT_ORBIS_CALLS"), 0);
    CHECK(external_stop(before, "PS external unsealed"));
    before.reads = UINT64_MAX;
    CHECK(external_stop(before, "PS external exhausted"));
}

TEST(orbis_ps_external_loss)
{
    CHECK(owner_setup());
    rl_ps_external before = external_before();
    CHECK(before.map);
    CHECK_EQ(rl_vkdev_result(RLVK_ERROR_DEVICE_LOST), RLVK_ERROR_DEVICE_LOST);
    CHECK(!rl_ps_versions_lock());
    CHECK(same_reason(rl_ps_external_refusal_locked(before), "PS external lost"));
}

static bool seal_expected(const char *got, const char *expected)
{
    if (same_reason(got, expected))
        return true;
    fprintf(stderr, "seal expected %s, got %s\n", expected, got ? got : "grant");
    return false;
}

static rl_orbis_direct_result seal_pin(uint64_t *token)
{
    rl_orbis_direct_run run;
    size_t count;
    return rl_orbis_direct_pin(owner_ranges[2].addr, 4, &run, 1, &count, token);
}

TEST(orbis_ps_seal_early)
{
    CHECK(owner_setup());
    CHECK(submit_value(0));
    CHECK(!rl_ps_seal_reads());
    CHECK(submit_value(0));
    CHECK(seal_expected(rl_ps_seal_reads(), "PS seal armed"));
    rl_ps_submit s = {0};
    CHECK(seal_expected(submit_begin(&s), "PS seal read"));
    rl_ps_submit next = {0};
    CHECK(seal_expected(submit_begin(&next), "PS seal read"));
}

TEST(orbis_ps_seal_short)
{
    CHECK(owner_setup());
    CHECK(!rl_ps_seal_reads());
    rl_ps_submit s = {0};
    CHECK(!submit_begin(&s));
    uint64_t token;
    CHECK_EQ(seal_pin(&token), RL_DIRECT_OK);
    CHECK(rl_orbis_direct_unpin(token));
    CHECK(seal_expected(rl_ps_submit_recheck(&s, RL_PS_REPEAT), "PS seal pin"));
    CHECK_EQ(s.action, RL_PS_STOP);
    CHECK(submit_value(0));
}

TEST(orbis_ps_seal_between)
{
    CHECK(owner_setup());
    CHECK(!rl_ps_seal_reads());
    rl_ps_submit s = {0};
    CHECK(!submit_begin(&s));
    CHECK(!rl_ps_submit_recheck(&s, RL_PS_REPEAT));
    CHECK(submit_value(0));
    CHECK(seal_expected(rl_ps_submit_recheck(&s, RL_PS_COMPLETE), "PS seal read"));
    CHECK_EQ(s.action, RL_PS_STOP);
    rl_ps_submit next = {0};
    CHECK(seal_expected(submit_begin(&next), "PS seal read"));
}

TEST(orbis_ps_seal_nested)
{
    CHECK(owner_setup());
    CHECK(!rl_ps_seal_reads());
    rl_ps_submit s = {0};
    CHECK(!submit_begin(&s));
    rl_ps_external before = external_before();
    uint64_t token, nested;
    CHECK_EQ(seal_pin(&token), RL_DIRECT_OK);
    CHECK_EQ(seal_pin(&nested), RL_DIRECT_BUSY);
    CHECK(!nested);
    CHECK(submit_value(0));
    CHECK(submit_value(0));
    CHECK(rl_orbis_direct_unpin(token));
    rl_ps_external after = external_before();
    CHECK_EQ(after.reads, before.reads + 2);
    CHECK_EQ(after.pins, before.pins + 1);
    CHECK(seal_expected(rl_ps_submit_recheck(&s, RL_PS_COMPLETE), "PS seal pin"));
}

static void *seal_worker(void *arg)
{
    uint64_t *token = arg;
    if (seal_pin(token) != RL_DIRECT_OK)
        return arg;
    return NULL;
}

static void *seal_short_worker(void *arg)
{
    uint64_t token;
    return seal_pin(&token) == RL_DIRECT_OK && rl_orbis_direct_unpin(token) ? NULL : arg;
}

TEST(orbis_ps_seal_remote)
{
    CHECK(owner_setup());
    CHECK(!rl_ps_seal_reads());
    rl_ps_submit s = {0};
    CHECK(!submit_begin(&s));
    CHECK(!rl_ps_submit_recheck(&s, RL_PS_REPEAT));
    pthread_t worker;
    void *failed;
    CHECK_EQ(pthread_create(&worker, NULL, seal_short_worker, &s), 0);
    CHECK_EQ(pthread_join(worker, &failed), 0);
    CHECK(!failed);
    CHECK(seal_expected(rl_ps_submit_recheck(&s, RL_PS_COMPLETE), "PS seal pin"));
    CHECK_EQ(s.action, RL_PS_STOP);
}

TEST(orbis_ps_seal_abandoned)
{
    CHECK(owner_setup());
    CHECK(!rl_ps_seal_reads());
    rl_ps_submit s = {0};
    CHECK(!submit_begin(&s));
    pthread_t worker;
    uint64_t token = 0;
    void *failed;
    CHECK_EQ(pthread_create(&worker, NULL, seal_worker, &token), 0);
    CHECK_EQ(pthread_join(worker, &failed), 0);
    CHECK(!failed && token);
    CHECK(seal_expected(rl_ps_submit_recheck(&s, RL_PS_COMPLETE), "PS retry writers"));
    rl_ps_submit next = {0};
    CHECK(seal_expected(submit_begin(&next), "PS retry writers"));
    CHECK(rl_orbis_direct_unpin(token));
    CHECK(seal_expected(submit_begin(&next), "PS seal pin"));
}

TEST(orbis_ps_seal_publish)
{
    uint32_t seed = 17;
    CHECK(owner_setup());
    CHECK(rl_orbis_agc_write(owner_ranges[2].addr, &seed, sizeof seed));
    CHECK(!rl_ps_seal_reads());
    rl_ps_submit s = {0};
    CHECK(!submit_begin(&s));
    rl_ps_spans *out = submit_output(53, owner_ranges[2].addr);
    CHECK(out);
    CHECK(!rl_ps_submit_recheck(&s, RL_PS_COMPLETE));
    pthread_t worker;
    void *failed;
    CHECK_EQ(pthread_create(&worker, NULL, external_borrow, &seed), 0);
    for (unsigned i = 0; i < 64; ++i)
        CHECK(external_before().map);
    CHECK_EQ(pthread_join(worker, &failed), 0);
    CHECK(!failed);
    CHECK(seal_expected(rl_ps_submit_publish(&s, rl_ps_spans_publish_locked, out), "PS seal read"));
    CHECK_EQ(s.action, RL_PS_STOP);
    CHECK(submit_value(seed));
    rl_ps_spans_free(out);
}

TEST(orbis_ps_seal_restart)
{
    CHECK(owner_setup());
    CHECK(!rl_ps_seal_reads());
    rl_ps_submit s = {0};
    CHECK(!submit_begin(&s));
    uint32_t change = 7;
    CHECK(rl_orbis_agc_write(owner_ranges[1].addr, &change, sizeof change));
    CHECK(!rl_ps_submit_recheck(&s, RL_PS_COMPLETE));
    CHECK_EQ(s.action, RL_PS_RESTART);
    uint64_t token;
    CHECK_EQ(seal_pin(&token), RL_DIRECT_OK);
    CHECK(rl_orbis_direct_unpin(token));
    CHECK(seal_expected(submit_begin(&s), "PS seal pin"));
    CHECK_EQ(s.action, RL_PS_STOP);
}

TEST(orbis_ps_seal_limits)
{
    rl_ps_external sample = { .reads = UINT64_MAX };
    CHECK(seal_expected(rl_ps_seal_changed(sample, sample), "PS seal exhausted"));
    sample = (rl_ps_external){ .pins = UINT64_MAX };
    CHECK(seal_expected(rl_ps_seal_changed(sample, sample), "PS seal exhausted"));
}

TEST(orbis_ps_seal_quiet)
{
    CHECK(owner_setup());
    rl_ps_submit old = {0}, s = {0};
    CHECK(!submit_begin(&old));
    CHECK(seal_expected(rl_ps_seal_reads(), "PS seal busy"));
    CHECK(same_reason(rl_ps_submit_recheck(&old, RL_PS_STOP), "PS submit aborted"));
    uint64_t token;
    CHECK_EQ(seal_pin(&token), RL_DIRECT_OK);
    CHECK(seal_expected(rl_ps_seal_reads(), "PS retry writers"));
    CHECK(rl_orbis_direct_unpin(token));
    CHECK(!rl_ps_seal_reads());
    CHECK(external_stop(external_before(), "PS external unsealed"));
    CHECK(seal_expected(rl_ps_submit_begin(&s, RL_PS_UNPROVEN, owner_ranges, 3, &submit_pending, &submit_cancel),
                        "PS submit isolation"));
    CHECK(!submit_begin(&s));
    rl_ps_spans *out = submit_output(53, owner_ranges[2].addr);
    CHECK(out);
    CHECK(!rl_ps_submit_recheck(&s, RL_PS_COMPLETE));
    CHECK(!rl_ps_submit_publish(&s, rl_ps_spans_publish_locked, out));
    CHECK_EQ(s.action, RL_PS_COMMITTED);
    CHECK(submit_value(53));
    rl_ps_spans_free(out);
}
