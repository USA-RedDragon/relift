#include "fast_store_owner.h"
#include "runner.h"

#if defined(__linux__) && defined(__x86_64__) && !defined(__ANDROID__)
#include "orbis_int.h"
#include "vkdev.h"
#include <pthread.h>
#include <string.h>

static const uint64_t buffer = UINT64_C(0x200010000), picture = UINT64_C(0x200020000);
static const uint32_t rw = RL_ORBIS_PROT_GPU_READ | RL_ORBIS_PROT_GPU_WRITE;
static uint8_t expected[2][RL_ORBIS_PAGE], seen[RL_ORBIS_PAGE];
static uint32_t pixels[4] = { 101, 102, 103, 104 }, tail[1 + 128 * 11];
static rl_fast_store_plan plan;
static rl_ps_draw_range ranges[3];
static rl_fast_store_owner *handle;
static atomic_bool cancelled;

static bool mapping(uint64_t io, uint64_t addr, uint64_t offset, uint32_t rights)
{
    return rl_orbis_write(io, &addr, sizeof addr) &&
           !rl_orbis_direct_map2_inferred(io, RL_ORBIS_PAGE, rights, RL_ORBIS_MAP_FIXED, offset, RL_ORBIS_PAGE);
}

static bool intact(void)
{
    return rl_orbis_agc_read(buffer, seen, sizeof seen) && !memcmp(seen, expected[0], sizeof seen) &&
           rl_orbis_agc_read(picture, seen, sizeof seen) && !memcmp(seen, expected[1], sizeof seen);
}

static void issue(unsigned slot, unsigned index)
{
    plan.mask[slot / 64] |= UINT64_C(1) << (slot % 64);
    plan.issue[slot] = (rl_fast_issue){ index, { 1 + slot, 2 + slot, 3 + slot } };
    uint32_t *row = tail + 1 + 11 * tail[0]++;
    row[0] = 1;
    memcpy(row + 1, plan.descriptor, 16);
    row[5] = index;
    memcpy(row + 6, plan.issue[slot].data, 12);
    row[9] = slot / 64;
    row[10] = slot % 64;
}

static uint64_t setup_views(bool warm_buffer, bool warm_picture)
{
    rl_orbis_set_bits(34);
    if (rl_orbis_init_ps5_space(NULL, false, 0))
        return 0;
    uint64_t io = rl_orbis_kernel_alloc(RL_ORBIS_PAGE);
    if (!io)
        return 0;
    for (unsigned i = 0; i < 2; ++i) {
        uint64_t offset = (i + 1) * 65536, addr = i ? picture : buffer;
        memset(expected[i], 0xa5, sizeof seen);
        if (rl_orbis_direct_allocate(offset, offset + 65536, 65536, 65536, 12, io) ||
            !mapping(io, addr, offset, rw) || !rl_orbis_agc_write(addr, expected[i], sizeof seen))
            return 0;
        if (i ? warm_picture : warm_buffer) {
            uint8_t before[4];
            memcpy(before, expected[i], 4);
            expected[i][0] ^= 1;
            if (rl_orbis_draw_publish(addr, before, expected[i], 4, false))
                return 0;
        }
    }
    rl_orbis_versions_enable(true);
    ranges[0] = (rl_ps_draw_range){ buffer, 128 * 16, true };
    ranges[1] = (rl_ps_draw_range){ buffer + 2048, 16, false };
    ranges[2] = (rl_ps_draw_range){ picture, sizeof pixels, true };
    plan = (rl_fast_store_plan){ .groups = 1, .waves = 2, .capacity = 128,
        .descriptor = { (uint32_t)buffer, (uint32_t)(buffer >> 32) | (16u << 16), 128, 0x14fac },
        .picture = picture, .bytes = sizeof pixels };
    return intact() ? io : 0;
}

static uint64_t setup(bool warm_picture)
{
    return setup_views(true, warm_picture);
}

static const char *begin(void)
{
    return rl_fast_store_begin(&handle, RL_PS_ISOLATED_FIXTURE, &plan, ranges, 3);
}

static const char *finish(void)
{
    return rl_fast_store_finish(&handle, true, &cancelled, tail, sizeof tail / sizeof *tail, pixels, sizeof pixels);
}

static bool is(const char *reason, const char *name)
{
    return reason && !strcmp(reason, name);
}

TEST(orbis_store_owner_cold_buffer)
{
    CHECK(setup_views(false, true));
    issue(63, 127);
    CHECK(!begin());
    uint64_t second = rl_orbis_before_copy(picture, sizeof pixels);
    CHECK(second && is(finish(), "FAST store cold buffer"));
    CHECK(!handle && intact() && rl_orbis_unchanged(picture, sizeof pixels, second));
}

TEST(orbis_store_owner_second)
{
    CHECK(setup(false));
    issue(63, 127);
    CHECK(!begin());
    uint64_t first = rl_orbis_before_copy(buffer, 2048);
    CHECK(first);
    CHECK(is(finish(), "FAST store cold picture"));
    bool neither_written = intact() && rl_orbis_unchanged(buffer, 2048, first);
    CHECK(neither_written);
    CHECK(!handle && is(finish(), "FAST store closed"));
}

TEST(orbis_store_owner_full)
{
    CHECK(setup(true));
    for (unsigned i = 0; i < 128; ++i)
        issue(i, 127 - i);
    CHECK(!begin());
    CHECK(!finish() && !handle);
    for (unsigned i = 0; i < 128; ++i) {
        uint32_t xyz[] = { i + 1, i + 2, i + 3 };
        memcpy(expected[0] + (127 - i) * 16, xyz, 12);
    }
    memcpy(expected[1], pixels, sizeof pixels);
    CHECK(intact());
    CHECK(is(finish(), "FAST store closed") && intact());
}

TEST(orbis_store_owner_empty)
{
    CHECK(setup(true));
    uint64_t first = rl_orbis_before_copy(buffer, 2048);
    CHECK(first && !begin() && !finish());
    memcpy(expected[1], pixels, sizeof pixels);
    CHECK(intact() && rl_orbis_unchanged(buffer, 2048, first));
    issue(67, 3);
    CHECK(!begin() && !finish());
    memcpy(expected[0] + 48, plan.issue[67].data, 12);
    CHECK(intact() && !rl_orbis_unchanged(buffer, 2048, first));
    uint64_t same = rl_orbis_before_copy(buffer + 48, 12);
    CHECK(same && !begin() && !finish() && intact());
    CHECK(!rl_orbis_unchanged(buffer + 48, 12, same));
}

TEST(orbis_store_owner_one_wave)
{
    CHECK(setup(true));
    plan.waves = plan.capacity = 1;
    issue(63, 127);
    CHECK(!begin());
    CHECK(!rl_fast_store_finish(&handle, true, &cancelled, tail, 12, pixels, sizeof pixels));
    uint32_t xyz[] = { 64, 65, 66 };
    memcpy(expected[0] + 127 * 16, xyz, 12);
    memcpy(expected[1], pixels, sizeof pixels);
    CHECK(intact() && !handle);
}

TEST(orbis_store_owner_cancel)
{
    CHECK(setup(true));
    issue(0, 0);
    CHECK(!begin());
    atomic_store(&cancelled, true);
    CHECK(is(finish(), "FAST store cancelled") && intact());
    atomic_store(&cancelled, false);
    CHECK(is(finish(), "FAST store closed") && intact());
    CHECK(!begin());
    CHECK(rl_fast_store_finish(&handle, false, &cancelled, tail, 1409, pixels, sizeof pixels));
    CHECK(!handle && intact());
}

extern _Thread_local void (*rl_test_on_vm_query)(void);

static void cancel_query(void)
{
    atomic_store(&cancelled, true);
}

static void lose_device(void)
{
    rl_vkdev_result(RLVK_ERROR_DEVICE_LOST);
}

TEST(orbis_store_owner_late_cancel)
{
    CHECK(setup(true));
    issue(0, 0);
    CHECK(!begin() && !atomic_load(&cancelled));
    rl_test_on_vm_query = cancel_query;
    const char *why = finish();
    CHECK(!rl_test_on_vm_query && atomic_load(&cancelled));
    CHECK(is(why, "FAST store cancelled") && !handle && intact());
}

TEST(orbis_store_owner_loss)
{
    CHECK(setup(true));
    issue(0, 0);
    CHECK(!begin());
    CHECK(!rl_vkdev_lost());
    rl_test_on_vm_query = lose_device;
    const char *why = finish();
    CHECK(!rl_test_on_vm_query && rl_vkdev_lost() && is(why, "FAST store device lost"));
    CHECK(!handle && intact());
}

TEST(orbis_store_owner_picture_alias)
{
    uint64_t io = setup(true);
    CHECK(io);
    issue(0, 127);
    CHECK_EQ(rl_orbis_munmap(picture, RL_ORBIS_PAGE), 0);
    CHECK(mapping(io, picture, 65536, rw));
    memcpy(expected[1], expected[0], sizeof seen);
    plan.picture = ranges[2].addr = picture + 127 * 16;
    CHECK(intact());
    CHECK(is(begin(), "PS owner alias") && !handle && intact());
}

TEST(orbis_store_owner_alias)
{
    uint64_t io = setup(true);
    CHECK(io);
    issue(0, 0);
    ranges[1].addr = buffer + 2044;
    CHECK(is(begin(), "PS owner overlap or order") && !handle && intact());
    ranges[1].addr = buffer + 2048;
    ranges[2].addr = plan.picture = buffer + 2044;
    CHECK(is(begin(), "PS owner overlap or order") && !handle && intact());
    ranges[2].addr = plan.picture = picture;
    ranges[1].addr = buffer + 32768;
    CHECK(mapping(io, ranges[1].addr, 65536, rw));
    CHECK(is(begin(), "PS owner alias") && !handle && intact());
}

TEST(orbis_store_owner_remap)
{
    uint64_t io = setup(true);
    CHECK(io);
    issue(0, 0);
    CHECK(!begin());
    CHECK_EQ(rl_orbis_munmap(buffer, RL_ORBIS_PAGE), 0);
    CHECK(mapping(io, buffer, 65536, rw));
    CHECK(finish() && !handle && intact());
    CHECK(!begin());
    CHECK_EQ(rl_orbis_munmap(picture, RL_ORBIS_PAGE), 0);
    CHECK(mapping(io, picture, 131072, RL_ORBIS_PROT_GPU_READ));
    CHECK(finish() && !handle && intact());
    CHECK(is(begin(), "PS owner rights") && !handle && intact());
}

TEST(orbis_store_owner_picture_changed)
{
    CHECK(setup(true));
    issue(2, 24);
    CHECK(!begin());
    expected[1][15] ^= 1;
    CHECK(rl_orbis_agc_write(picture + 15, expected[1] + 15, 1));
    CHECK(is(finish(), "PIX1 stale version") && !handle && intact());
}

TEST(orbis_store_owner_stale)
{
    CHECK(setup(true));
    issue(2, 24);
    for (unsigned i = 0; i < 3; ++i) {
        CHECK(!begin());
        CHECK(rl_orbis_agc_write(ranges[i].addr, expected[i == 2] + (i == 1 ? 2048 : 0), 4));
        CHECK(is(finish(), "PIX1 stale version") && !handle && intact());
    }
}

TEST(orbis_store_owner_records)
{
    CHECK(setup(true));
    issue(0, 1);
    issue(127, 2);
    for (unsigned i = 0; i < 11; ++i) {
        CHECK(!begin());
        tail[12 + i] ^= 1;
        CHECK(finish() && !handle && intact());
        tail[12 + i] ^= 1;
    }
    CHECK(!begin());
    tail[0] = 129;
    CHECK(finish() && !handle && intact());
    CHECK(!begin());
    tail[0] = 1;
    CHECK(finish() && !handle && intact());
    tail[0] = 2;
    CHECK(!begin());
    CHECK(rl_fast_store_finish(&handle, true, &cancelled, tail, 1408, pixels, sizeof pixels));
    CHECK(!handle && intact());
    CHECK(!begin());
    CHECK(rl_fast_store_finish(&handle, true, &cancelled, tail, 1409, pixels, sizeof pixels - 1));
    CHECK(!handle && intact());
    plan.issue[127].index = tail[17] = 1;
    CHECK(!begin() && is(finish(), "FAST store collision") && intact());
    plan.issue[127].index = tail[17] = 128;
    CHECK(!begin() && is(finish(), "FAST store index") && intact());
}

TEST(orbis_store_owner_grants)
{
    CHECK(setup(true));
    CHECK(rl_fast_store_begin(&handle, RL_PS_UNPROVEN, &plan, ranges, 3));
    rl_fast_store_plan good = plan;
    for (unsigned i = 0; i < 13; ++i) {
        plan = good;
        switch (i) {
        case 0: plan.groups = 2; break;
        case 1: plan.waves = 3; break;
        case 2: plan.capacity = 0; break;
        case 3: plan.capacity = 129; break;
        case 4: plan.descriptor[0] |= 1; break;
        case 5: plan.descriptor[1] |= 1u << 16; break;
        case 6: plan.descriptor[1] |= 1u << 30; break;
        case 7: plan.descriptor[2] = 129; break;
        case 8: plan.descriptor[3] |= 1u << 28; break;
        case 9: plan.picture += 4; break;
        case 10: plan.bytes -= 1; break;
        case 11: plan.waves = 1; plan.mask[1] = 1; break;
        case 12: plan.descriptor[0] = UINT32_MAX - 3; plan.descriptor[1] |= 65535; break;
        }
        CHECK(begin() && !handle && intact());
    }
}

static pthread_barrier_t start;

static void *writer(void *arg)
{
    uint32_t *pair = arg;
    int rc = pthread_barrier_wait(&start);
    if ((rc && rc != PTHREAD_BARRIER_SERIAL_THREAD) || !rl_ps_versions_lock())
        return arg;
    bool ok = rl_orbis_compute_view_read_locked(buffer, pair, 4) &&
              rl_orbis_compute_view_read_locked(picture, pair + 1, 4) &&
              rl_orbis_compute_view_write_locked(picture, pair + 2, 4);
    rl_ps_versions_unlock();
    return ok ? NULL : arg;
}

TEST(orbis_store_owner_writer)
{
    CHECK(setup(true));
    issue(0, 0);
    CHECK_EQ(pthread_barrier_init(&start, NULL, 2), 0);
    for (unsigned i = 0; i < 32; ++i) {
        uint32_t pair[3] = { 0, 0, 200 + i }, before[2];
        memcpy(before, expected[0], 4);
        memcpy(before + 1, expected[1], 4);
        plan.issue[0].data[0] = tail[7] = 300 + i;
        pixels[0] = 400 + i;
        CHECK(!begin());
        pthread_t thread;
        CHECK_EQ(pthread_create(&thread, NULL, writer, pair), 0);
        int rc = pthread_barrier_wait(&start);
        const char *reason = finish();
        void *failed;
        CHECK_EQ(pthread_join(thread, &failed), 0);
        CHECK(!rc || rc == PTHREAD_BARRIER_SERIAL_THREAD);
        CHECK(!failed && !handle);
        if (reason) {
            CHECK(is(reason, "PIX1 stale version") && !memcmp(pair, before, sizeof before));
        } else {
            CHECK_EQ(pair[0], 300 + i);
            CHECK_EQ(pair[1], 400 + i);
            memcpy(expected[0], plan.issue[0].data, 12);
            memcpy(expected[1], pixels, sizeof pixels);
        }
        memcpy(expected[1], pair + 2, 4);
        CHECK(intact());
    }
    CHECK_EQ(pthread_barrier_destroy(&start), 0);
}
#endif
