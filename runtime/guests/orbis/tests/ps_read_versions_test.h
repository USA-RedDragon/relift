#include "unchanged.h"
#include <relift/settings.h>

#if defined(__linux__) && defined(__x86_64__) && !defined(__ANDROID__)
TEST(orbis_ps_version_admission)
{
    uint64_t io = ps_setup(), alias = ps_gpu + 4 * page_bytes;
    CHECK(io);
    rl_orbis_versions_enable(false);
    CHECK(!rl_ps_versions_lock());
    rl_orbis_versions_enable(true);
    CHECK(!rl_ps_read_record_locked(ps_gpu, 4));
    CHECK(!rl_orbis_before_copy(ps_gpu, 4));
    CHECK(rl_ps_versions_lock());
    CHECK(!rl_ps_versions_lock());
    uint64_t version = rl_ps_read_record_locked(ps_gpu, 4);
    CHECK(version && rl_ps_read_match_locked(ps_gpu, 4, version));
    CHECK(!rl_ps_read_match_locked(ps_gpu, 4, 0));
    CHECK(!rl_ps_read_match_locked(ps_gpu + 4, 4, version));
    CHECK(!rl_ps_read_match_locked(ps_gpu, 8, version));
    CHECK(!rl_ps_read_record_locked(ps_gpu + 2 * page_bytes - 4, 8));
    CHECK(!rl_ps_read_record_locked(ps_gpu, 12));
    rl_ps_versions_unlock();
    CHECK(!rl_ps_read_match_locked(ps_gpu, 4, version));
    CHECK_EQ(rl_settings_set("debug.gdb", "1234"), RL_SETTING_OK);
    CHECK(!rl_ps_versions_lock());
    CHECK_EQ(rl_settings_set("debug.gdb", "0"), RL_SETTING_OK);
    CHECK_EQ(rl_settings_set("renderdoc.capture", "1"), RL_SETTING_OK);
    CHECK(!rl_ps_versions_lock());
    CHECK_EQ(rl_settings_set("renderdoc.capture", ""), RL_SETTING_OK);
    CHECK(rl_ps_versions_lock());
    __atomic_store_n(&rl_orbis_vm()->host_import_hook, ps_import, __ATOMIC_RELEASE);
    CHECK(!rl_ps_read_record_locked(ps_gpu, 4));
    CHECK(!rl_ps_read_match_locked(ps_gpu, 4, version));
    __atomic_store_n(&rl_orbis_vm()->host_import_hook, NULL, __ATOMIC_RELEASE);
    version = rl_ps_read_record_locked(ps_gpu, 4);
    CHECK(version);
    rl_ps_versions_unlock();
    CHECK_EQ(ps_map(io, alias, 2 * page_bytes, 1, rw), 0);
    CHECK(rl_ps_versions_lock());
    CHECK(!rl_ps_read_record_locked(ps_gpu, 4));
    CHECK(!rl_ps_read_record_locked(alias, 4));
    CHECK(!rl_ps_read_match_locked(ps_gpu, 4, version));
    rl_ps_versions_unlock();
}

TEST(orbis_ps_version_protect)
{
    CHECK(ps_setup());
    rl_orbis_versions_enable(true);
    uint64_t at = ps_gpu + page_bytes - 4;
    rl_vm_block original = rl_vm_query(rl_orbis_vm(), ps_gpu + page_bytes);
    CHECK(rl_ps_versions_lock());
    uint64_t old = rl_ps_read_record_locked(at, 8);
    CHECK(old);
    rl_ps_versions_unlock();
    const char *kind = NULL, *reason = NULL;
    CHECK_EQ(rl_orbis_ps5_mprotect(ps_gpu + page_bytes, page_bytes,
                                    RL_ORBIS_PROT_GPU_READ | RL_ORBIS_PROT_GPU_WRITE, &kind, &reason), 0);
    CHECK_EQ(rl_vm_set(rl_orbis_vm(), ps_gpu + page_bytes, page_bytes, original.perm, original.tag, RL_VM_KEEP), 0);
    CHECK(rl_ps_versions_lock());
    CHECK(!rl_ps_read_match_locked(at, 8, old));
    CHECK(rl_ps_read_record_locked(at, 8));
    rl_ps_versions_unlock();
    CHECK_EQ(rl_orbis_ps5_mprotect(ps_gpu + page_bytes, page_bytes,
                                    RL_ORBIS_PROT_GPU_READ | RL_ORBIS_PROT_GPU_WRITE, &kind, &reason), 0);
    CHECK(rl_ps_versions_lock());
    CHECK(!rl_ps_read_record_locked(at, 8));
    CHECK(!rl_ps_read_record_locked(at + 4, 4));
    CHECK(rl_ps_read_record_locked(at, 4));
    rl_ps_versions_unlock();
}

TEST(orbis_ps_version_remap)
{
    uint64_t io = ps_setup();
    CHECK(io);
    rl_orbis_versions_enable(true);
    uint32_t before, after;
    CHECK(rl_orbis_agc_read(ps_gpu, &before, sizeof before));
    CHECK(rl_ps_versions_lock());
    uint64_t old = rl_ps_read_record_locked(ps_gpu, 4);
    CHECK(old);
    rl_ps_versions_unlock();
    CHECK_EQ(rl_orbis_munmap(ps_gpu, 2 * page_bytes), 0);
    CHECK_EQ(rl_orbis_direct_allocate(5 * page_bytes, 7 * page_bytes, 2 * page_bytes, page_bytes, 12, io), 0);
    CHECK_EQ(ps_map(io, ps_gpu, 5 * page_bytes, 2, RL_ORBIS_PROT_GPU_READ), 0);
    CHECK(rl_orbis_agc_read(ps_gpu, &after, sizeof after));
    CHECK_EQ(before, after);
    CHECK(rl_ps_versions_lock());
    CHECK(!rl_ps_read_match_locked(ps_gpu, 4, old));
    old = rl_ps_read_record_locked(ps_gpu, 4);
    CHECK(old);
    rl_ps_versions_unlock();
    CHECK_EQ(rl_orbis_munmap(ps_gpu, 2 * page_bytes), 0);
    CHECK_EQ(ps_map(io, ps_gpu, 5 * page_bytes, 2, RL_ORBIS_PROT_GPU_READ), 0);
    CHECK(rl_ps_versions_lock());
    CHECK(!rl_ps_read_match_locked(ps_gpu, 4, old));
    rl_ps_versions_unlock();
}

TEST(orbis_ps_version_window)
{
    CHECK(ps_setup());
    rl_orbis_versions_enable(true);
    CHECK(rl_ps_versions_lock());
    uint64_t first = rl_ps_read_record_locked(ps_gpu, 4);
    CHECK(first);
    for (unsigned i = 1; i < 4096; ++i)
        CHECK(rl_ps_read_record_locked(ps_gpu, 4));
    CHECK(rl_ps_read_match_locked(ps_gpu, 4, first));
    uint64_t last = rl_ps_read_record_locked(ps_gpu, 4);
    CHECK(last && !rl_ps_read_match_locked(ps_gpu, 4, first));
    CHECK(rl_ps_read_match_locked(ps_gpu, 4, last));
    rl_versions_write_locked(ps_gpu + 4, 1);
    CHECK(rl_ps_read_match_locked(ps_gpu, 4, last));
    rl_versions_write_locked(ps_gpu + 3, 1);
    CHECK(!rl_ps_read_match_locked(ps_gpu, 4, last));
    last = rl_ps_read_record_locked(ps_gpu, 4);
    CHECK(last);
    rl_ps_versions_unlock();
    rl_orbis_direct_reset();
    CHECK(ps_setup());
    CHECK(rl_ps_versions_lock());
    CHECK(rl_ps_read_record_locked(ps_gpu, 4));
    CHECK(!rl_ps_read_match_locked(ps_gpu, 4, last));
    rl_ps_versions_unlock();
}

TEST(orbis_ps_version_writer)
{
    ps_writer w = { ps_setup(), { 11, 22, 33 } };
    CHECK(w.io && !ps_write_alias(&w));
    rl_orbis_versions_enable(true);
    uint64_t at = ps_gpu + page_bytes - 4;
    CHECK(rl_ps_versions_lock());
    uint64_t old = rl_ps_read_record_locked(at, 8);
    CHECK(old);
    w.value[1] = 42;
    pthread_t writer;
    CHECK_EQ(pthread_create(&writer, NULL, ps_write_alias, &w), 0);
    bool held = rl_ps_read_match_locked(at, 8, old);
    rl_ps_versions_unlock();
    void *result;
    CHECK_EQ(pthread_join(writer, &result), 0);
    CHECK(held && !result);
    uint32_t data[2];
    CHECK(rl_orbis_agc_read(at, data, sizeof data));
    CHECK_EQ(data[0], 11);
    CHECK_EQ(data[1], 42);
    CHECK(rl_ps_versions_lock());
    CHECK(!rl_ps_read_match_locked(at, 8, old));
    CHECK(rl_ps_read_record_locked(at, 8));
    rl_ps_versions_unlock();
}
#endif
