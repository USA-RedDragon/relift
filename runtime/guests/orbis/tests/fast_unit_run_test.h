/** @file fast_unit_run_test.h
 * @brief Gate-only, after fast_unit_match_test.inc. Disturb actual private
 * llvmpipe readback after the real wait, never the pin or submitted code. */
#include "fast_unit_run.h"
#include "unchanged.h"

void orbis_ci_test_device(const rlvk_dev *device);
rlvk_result __real_rl_vkdev_read_begin(const rlvk_dev *device, const rlvk_buf *buf);
rlvk_result __wrap_rl_vkdev_read_begin(const rlvk_dev *device, const rlvk_buf *buf);

static const uint64_t ur_span = UINT64_C(0x200010000);
static struct {
    const rlvk_dev *real;
    rlvk_dev device;
    uint64_t io;
    unsigned calls, waits, reads, target, word, value, record_words;
    bool bad, waited, inject, change, changed, timeout;
} ur;

static bool ur_seed(uint32_t value)
{
    uint64_t alias = ur_span + 4 * RL_ORBIS_PAGE;
    uint32_t rw = RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE | RL_ORBIS_PROT_GPU_READ | RL_ORBIS_PROT_GPU_WRITE;
    return rl_orbis_write(ur.io, &alias, sizeof alias) &&
           !rl_orbis_direct_map2_inferred(ur.io, RL_ORBIS_PAGE, rw, RL_ORBIS_MAP_FIXED, 65536, RL_ORBIS_PAGE) &&
           rl_orbis_write(alias, &value, sizeof value) && !rl_orbis_munmap(alias, RL_ORBIS_PAGE);
}

static void RLVK_CALL ur_dispatch(rlvk_handle cmd, uint32_t x, uint32_t y, uint32_t z)
{
    ++ur.calls;
    ur.bad |= x != 1 || y != 1 || z != 1;
    ur.waited = false;
    ur.real->vkCmdDispatch(cmd, x, y, z);
}

static rlvk_result RLVK_CALL ur_wait(rlvk_handle dev, uint32_t n, const rlvk_handle *fences,
                                      uint32_t all, uint64_t timeout)
{
    ++ur.waits;
    rlvk_result rc = ur.real->checked_WaitForFences(dev, n, fences, all, timeout);
    if (rc)
        return rc;
    if (ur.change)
        ur.changed = ur_seed(42);
    ur.waited = true;
    return ur.timeout ? VK_TIMEOUT : rc;
}

rlvk_result __wrap_rl_vkdev_read_begin(const rlvk_dev *device, const rlvk_buf *buf)
{
    rlvk_result rc = __real_rl_vkdev_read_begin(device, buf);
    if (rc || device != &ur.device)
        return rc;
    ur.bad |= !ur.waited || ur.timeout;
    ++ur.reads;
    unsigned words = ur.record_words ? ur.record_words : 901;
    if (ur.target == ur.reads && buf && buf->size == (ur.target == 1 ? 7696u : words) * 4 &&
        ur.word < buf->size / 4) {
        uint32_t *p = buf->map;
        ur.inject = p[ur.word] != ur.value;
        if (ur.target == 2 && ur.word == 513) {
            ur.inject &= p[513] == 1 && p[514] == 2;
            p[514] = p[513];
        }
        p[ur.word] = ur.value;
    }
    return rc;
}

static bool ur_refuse(const rl_fast_unit_match *m, const rl_fast_inputs *in, const char *want,
                      unsigned dispatches, unsigned reads)
{
    uint32_t guard = 123;
    rl_fast_token out = { .candidate = &unit_build.candidate, .variant = m->variant,
                          .data = &guard, .words = 1, .version = { 1 } };
    unsigned before = ur.calls;
    ur.reads = 0;
    ur.inject = false;
    const char *why = rl_fast_unit_run(m, in, &out);
    bool ok = why && !strcmp(why, want) && !out.data && !out.words && !out.candidate && !out.variant &&
              !ur.bad && ur.calls == before + dispatches && ur.waits == ur.calls && ur.reads == reads &&
              (!ur.target || ur.inject);
    for (unsigned i = 0; i < 64; ++i)
        ok &= !out.version[i];
    if (out.data != &guard)
        free(out.data);
    fprintf(stderr, "UNITRUN %s: %s (%s)\n", want, why ? why : "accepted", ok ? "empty" : "failed");
    return ok;
}

TEST(orbis_fast_unit_private)
{
    um_case f = { 0 };
    CHECK(rl_orbis_compute_require());
    g_c = boot_profile(NULL, true);
    CHECK(g_c);
    ur.io = rl_orbis_kernel_alloc(RL_ORBIS_PAGE);
    CHECK(ur.io && !rl_orbis_direct_allocate(65536, 131072, 65536, 65536, 12, ur.io));
    CHECK(rl_orbis_write(ur.io, &ur_span, sizeof ur_span));
    CHECK(!rl_orbis_direct_map2_inferred(ur.io, RL_ORBIS_PAGE, RL_ORBIS_PROT_GPU_READ,
                                         RL_ORBIS_MAP_FIXED, 65536, RL_ORBIS_PAGE));
    rl_orbis_versions_enable(true);
    CHECK(ur_seed(41));
    CHECK(um_prefix_booted(&f) && um_replay(&f));
    if (f.stop)
        fprintf(stderr, "UNITRUN match: %s\n", f.stop);
    CHECK(!f.stop);
    ur.real = rl_vkdev();
    CHECK(ur.real && strstr(ur.real->name, "llvmpipe"));
    fprintf(stderr, "UNITRUN_DEVICE %s\n", ur.real->name);
    ur.device = *ur.real;
    ur.device.vkCmdDispatch = ur_dispatch;
    ur.device.checked_WaitForFences = ur_wait;
    orbis_ci_test_device(&ur.device);
    atomic_bool cancelled = false;
    rl_fast_inputs in = { .count = 1, .cancelled = &cancelled, .span = { { ur_span, 4 } } };
    rl_fast_token out;
    const char *why = rl_fast_unit_run(&f.out, &in, &out);
    if (why)
        fprintf(stderr, "UNITRUN exact: %s\n", why);
    CHECK(!why && out.data && out.words == 901 && out.version[0]);
    CHECK(out.candidate == &unit_build.candidate && out.variant == f.out.variant);
    CHECK(!ur.bad && ur.calls == 1 && ur.waits == 1 && ur.reads == 2);
    const uint32_t expected[901] = {
        0xbf800000, 0xbf800000, 0x3e800000, 0x3f800000,
        0, 0xbf800000, 0x3e800000, 0x3f800000,
        0xbf800000, 0x3f800000, 0x3e800000, 0x3f800000,
        [512] = 0, 1, 2, [896] = 3, 1, 0, 0, 0,
    };
    CHECK(!memcmp(out.data, expected, sizeof expected));
    free(out.data);
    uint32_t seen;
    CHECK(rl_orbis_agc_read(ur_span, &seen, sizeof seen) && seen == 41);
    in.count = 2;
    CHECK(ur_refuse(&f.out, &in, "FAST unit span count", 0, 0));
    in.count = 1;
    in.span[0].addr += RL_ORBIS_PAGE;
    CHECK(ur_refuse(&f.out, &in, "FAST span denied", 0, 0));
    in.span[0].addr = ur_span;
    rl_fast_unit_match changed = f.out;
    changed.open = 0;
    CHECK(ur_refuse(&changed, &in, "FAST unit request", 0, 0));
    changed = f.out;
    ++changed.snapshot.launch.vertex_limit;
    CHECK(ur_refuse(&changed, &in, "unit vertex limit", 0, 0));
    changed = f.out;
    ++changed.snapshot.launch.primitive_limit;
    CHECK(ur_refuse(&changed, &in, "unit primitive limit", 0, 0));
    changed = f.out;
    changed.variant = &unit_build.candidate.variants[1];
    CHECK(ur_refuse(&changed, &in, "FAST unit wave", 0, 0));
    changed = f.out;
    changed.snapshot.launch.count = 1;
    CHECK(ur_refuse(&changed, &in, "FAST unit launch", 0, 0));
    changed = f.out;
    rl_fast_unit_pin pin = unit_build;
    changed.pin = &pin;
    changed.variant = &pin.candidate.variants[0];
    for (unsigned i = 0; i < 2; ++i) {
        for (unsigned axis = 0; axis < 2; ++axis) {
            ++pin.slots[i].declared[axis];
            CHECK(ur_refuse(&changed, &in, "FAST unit slot key", 0, 0));
            --pin.slots[i].declared[axis];
            ++pin.slots[i].reserved[axis];
            CHECK(ur_refuse(&changed, &in, "FAST unit slot key", 0, 0));
            --pin.slots[i].reserved[axis];
        }
    }
    pin.candidate.math_abi = 3;
    CHECK(ur_refuse(&changed, &in, "FAST unit unsupported math table", 0, 0));
    pin.candidate.math_required = true;
    CHECK(ur_refuse(&changed, &in, "FAST unit missing math table", 0, 0));
    pin = unit_build;
    pin.candidate.images = 1;
    CHECK(ur_refuse(&changed, &in, "FAST image bindings", 0, 0));
    static const struct {
        unsigned read, word, value;
        const char *reason;
    } cases[] = {
        { 1, 6, 4, "FAST unit vertex limit" },
        { 1, 8, 2, "FAST unit primitive limit" },
        { 1, 6, 2, "FAST unit count" },
        { 1, 16 + 64 * 5, 1, "FAST unit nonleader export" },
        { 1, 656 + 64 * 5, 15, "FAST unit nonleader export" },
        { 1, 1, 1u << 27, "FAST unit nonleader export" },
        { 1, 3, 1, "FAST unit extra worker" },
        { 1, 0, 1, "FAST worker 0 fault" },
        { 1, 0, 1u << 11, "FAST unit arithmetic NaN" },
        { 1, 2, 0, "FAST worker END" },
        { 1, 4, 0, "FAST allocation" },
        { 1, 10, 2, "FAST group status" },
        { 1, 11, 2, "FAST group status" },
        { 1, 656, 0, "FAST unit slot mask" },
        { 2, 12, 1, "FAST unit stray output" },
        { 1, 17, 2u << 10 | 1u << 20, "FAST unit packed order" },
        { 2, 896, 6, "FAST indirect record" },
        { 2, 514, 3, "FAST index" },
        { 2, 0, 0, "FAST unit position" },
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        ur.target = cases[i].read;
        ur.word = cases[i].word;
        ur.value = cases[i].value;
        CHECK(ur_refuse(&f.out, &in, cases[i].reason, 1, ur.target));
    }
    ur.target = 2;
    ur.word = 513;
    ur.value = 2;
    bool ordered = ur_refuse(&f.out, &in, "FAST unit index order", 1, 2);
    CHECK(ordered);
    ur.target = 0;
    ur.timeout = true;
    CHECK(ur_refuse(&f.out, &in, "FAST fence", 1, 0));
    CHECK(ur.waited);
    ur.timeout = false;
    rl_vkdev_reap();
    ur.change = true;
    CHECK(ur_refuse(&f.out, &in, "FAST input changed", 1, 2));
    CHECK(ur.changed && rl_orbis_agc_read(ur_span, &seen, sizeof seen) && seen == 42);
    orbis_ci_test_device(NULL);
    um_end(&f);
}
