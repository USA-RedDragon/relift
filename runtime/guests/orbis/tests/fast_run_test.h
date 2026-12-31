#ifdef RL_ORBIS_TEST_FAST_RUN
#include "fast_run.h"
#include "compute.h"
#include "vkdev.h"
#include "vkg_types.h"

void orbis_ci_test_device(const rlvk_dev *device);

static struct {
    const rlvk_dev *real;
    rlvk_dev device;
    uint64_t io, mask;
    float period;
    VkQueryPool pool;
    PFN_vkCmdResetQueryPool reset;
    PFN_vkCmdWriteTimestamp stamp;
    PFN_vkGetQueryPoolResults result;
    PFN_vkDestroyQueryPool destroy;
    unsigned calls, waits;
    bool change, changed, failed, shorten, bad_grid;
} fast_vk;

static void RLVK_CALL fast_dispatch(rlvk_handle cmd, uint32_t x, uint32_t y, uint32_t z)
{
    ++fast_vk.calls;
    fast_vk.bad_grid |= x != 1 || y != 1 || z != 1;
    fast_vk.reset((VkCommandBuffer)cmd, fast_vk.pool, 0, 2);
    fast_vk.stamp((VkCommandBuffer)cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, fast_vk.pool, 0);
    fast_vk.real->vkCmdDispatch(cmd, x, y, z);
    fast_vk.stamp((VkCommandBuffer)cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, fast_vk.pool, 1);
}

static void RLVK_CALL fast_descriptors(rlvk_handle dev, uint32_t count, const rlvk_write_descriptor_set *write,
                                       uint32_t copies, const void *copy)
{
    if (fast_vk.shorten && count == 1 && write->dstBinding == 3) {
        rlvk_write_descriptor_set short_write = *write;
        rlvk_descriptor_buffer_info info = *write->pBufferInfo;
        info.range -= 4;
        short_write.pBufferInfo = &info;
        fast_vk.real->vkUpdateDescriptorSets(dev, count, &short_write, copies, copy);
        return;
    }
    fast_vk.real->vkUpdateDescriptorSets(dev, count, write, copies, copy);
}

static bool fast_seed(uint32_t x)
{
    const uint32_t data[] = { x, 0xbf800000, 0, 0xbf800000, 0xbf800000, 0x3f800000, 0, 0x3f800000 };
    uint64_t alias = ps_gpu + 4 * page_bytes;
    return !ps_map(fast_vk.io, alias, 2 * page_bytes, 1, rw) && rl_orbis_write(alias, data, sizeof data) &&
           rl_orbis_write(alias + 0x1014, &data[5], sizeof data[5]) && !rl_orbis_munmap(alias, page_bytes);
}

static rlvk_result RLVK_CALL fast_wait(rlvk_handle dev, uint32_t n, const rlvk_handle *fences,
                                        uint32_t all, uint64_t timeout)
{
    ++fast_vk.waits;
    rl_vkdev_guest_queue_lock();
    rl_vkdev_guest_queue_unlock();
    if (fast_vk.change)
        fast_vk.changed = fast_seed(0x3f000000);
    rlvk_result rc = fast_vk.real->checked_WaitForFences(dev, n, fences, all, timeout);
    return !rc && fast_vk.failed ? VK_TIMEOUT : rc;
}

static void RLVK_CALL fast_small_limits(VkPhysicalDevice phys, VkPhysicalDeviceProperties2 *info)
{
    const rlvk_dev *v = fast_vk.real;
    PFN_vkGetPhysicalDeviceProperties2 props = (PFN_vkGetPhysicalDeviceProperties2)
        v->gipa(v->instance, "vkGetPhysicalDeviceProperties2");
    props(phys, info);
    info->properties.limits.maxDrawIndexedIndexValue = 126;
}

static rlvk_proc RLVK_CALL fast_resolve(rlvk_handle instance, const char *name)
{
    if (!strcmp(name, "vkGetPhysicalDeviceProperties2"))
        return (rlvk_proc)fast_small_limits;
    return fast_vk.real->gipa(instance, name);
}

static bool fast_init(void)
{
    fast_vk.io = ps_refill_setup();
    if (!fast_vk.io || !fast_seed(0xbf800000) || !rl_orbis_compute_require())
        return false;
    const rlvk_dev *v = rl_vkdev();
    if (!v || !strstr(v->name, "llvmpipe"))
        return false;
    fprintf(stderr, "FAST_DEVICE %s\n", v->name);
    fast_vk.real = v;
    fast_vk.device = *v;
    fast_vk.device.vkCmdDispatch = fast_dispatch;
    fast_vk.device.checked_WaitForFences = fast_wait;
    fast_vk.device.vkUpdateDescriptorSets = fast_descriptors;
    PFN_vkGetPhysicalDeviceProperties props = (PFN_vkGetPhysicalDeviceProperties)v->gipa(v->instance, "vkGetPhysicalDeviceProperties");
    VkPhysicalDeviceProperties info = { 0 };
    rlvk_queue_family_properties queues[32];
    uint32_t n = 32;
    v->vkGetPhysicalDeviceQueueFamilyProperties(v->phys, &n, queues);
    if (!props || v->family >= n || !queues[v->family].timestampValidBits || queues[v->family].timestampValidBits > 64)
        return false;
    fast_vk.mask = UINT64_MAX >> (64 - queues[v->family].timestampValidBits);
    props((VkPhysicalDevice)v->phys, &info);
    fast_vk.period = info.limits.timestampPeriod;
    PFN_vkCreateQueryPool create = (PFN_vkCreateQueryPool)v->vkGetDeviceProcAddr(v->device, "vkCreateQueryPool");
    fast_vk.reset = (PFN_vkCmdResetQueryPool)v->vkGetDeviceProcAddr(v->device, "vkCmdResetQueryPool");
    fast_vk.stamp = (PFN_vkCmdWriteTimestamp)v->vkGetDeviceProcAddr(v->device, "vkCmdWriteTimestamp");
    fast_vk.result = (PFN_vkGetQueryPoolResults)v->vkGetDeviceProcAddr(v->device, "vkGetQueryPoolResults");
    fast_vk.destroy = (PFN_vkDestroyQueryPool)v->vkGetDeviceProcAddr(v->device, "vkDestroyQueryPool");
    VkQueryPoolCreateInfo q = { .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
                                .queryType = VK_QUERY_TYPE_TIMESTAMP, .queryCount = 2 };
    if (!create || !fast_vk.reset || !fast_vk.stamp || !fast_vk.result || !fast_vk.destroy ||
        create((VkDevice)v->device, &q, NULL, &fast_vk.pool))
        return false;
    orbis_ci_test_device(&fast_vk.device);
    return true;
}

static void fast_finish(void)
{
    orbis_ci_test_device(NULL);
    rl_vkdev_reap();
    fast_vk.destroy((VkDevice)fast_vk.real->device, fast_vk.pool, NULL);
}

typedef struct {
    rl_fast_candidate c;
    rl_fast_match match;
    rl_fast_wave wave[2];
    rl_fast_vector vectors[2][32];
    rl_fast_row rows[32];
    rl_fast_inputs in;
    atomic_bool cancelled;
    uint32_t *program, *bank;
} fast_fixture;

static uint32_t *fast_file(const char *name, size_t *count)
{
    char path[1024];
    const char *dir = getenv("RELIFT_BODY_FIXTURES");
    if (!dir || snprintf(path, sizeof path, "%s/%s", dir, name) >= (int)sizeof path)
        return NULL;
    FILE *f = fopen(path, "rb");
    if (!f)
        return NULL;
    long size = fseek(f, 0, SEEK_END) ? -1 : ftell(f);
    rewind(f);
    uint32_t *data = size > 0 && !(size % 4) ? malloc((size_t)size) : NULL;
    if (data && fread(data, 1, (size_t)size, f) != (size_t)size) {
        free(data);
        data = NULL;
    }
    fclose(f);
    if (data)
        *count = (size_t)size / 4;
    return data;
}

static bool fast_load_named(fast_fixture *f, unsigned version, const char *stem)
{
    char name[40];
    size_t count = 0;
    snprintf(name, sizeof name, "%s.meta", stem);
    uint32_t *m = fast_file(name, &count);
    if (!m || count < 22 || m[0] != version || !m[1] || m[1] > 2 || m[2] > 32 || m[3] > 32 ||
        count != 22 + m[2] + 3 * m[3] || m[4] > 64) {
        free(m);
        return false;
    }
    rl_fast_candidate *c = &f->c;
    *c = (rl_fast_candidate){ .version = 1, .stage = 2, .wave_size = 64, .user_count = m[2], .entry_count = m[2],
        .row_count = m[3], .rows = f->rows, .ranges = m[4], .publication_words = m[6], .scratch_words = m[7],
        .math_abi = m[8], .math_set = !!m[8], .math_binding = m[8] ? 2 : 0, .math_required = !!m[8],
        .publication_abi = m[9] ? m[9] : 1 };
    memcpy(c->link_key, m + 9, sizeof c->link_key);
    memcpy(c->link_extension, m + 18, sizeof c->link_extension);
    rl_fast_variant *v = &c->variants[m[1] - 1];
    uint32_t slots = version < 3 ? 11 : 32, stride = 10 + 2 * slots + 66 * c->row_count;
    uint32_t end = 48 + stride * m[1];
    v->waves = m[1];
    v->entry = (rl_fast_layout){ version, 10, 10 + slots, 10 + 2 * slots, stride, end, end, m[5] };
    f->match = (rl_fast_match){ .candidate = c, .variant = v,
        .launch = { .count = 1, .instances = 1, .wave_size = 64, .user_count = c->user_count } };
    uint32_t user[33] = { 15, 0, 4, 0, (uint32_t)ps_gpu, (uint32_t)(ps_gpu >> 32), 32, 0x30014fac, 2 << 12, 3 };
    for (unsigned i = 0; i < c->user_count; ++i) {
        c->users[i] = c->entry_users[i] = m[22 + i];
        if (c->users[i] >= 33) {
            free(m);
            return false;
        }
        f->match.launch.user[i] = user[c->users[i]];
    }
    for (unsigned w = 0; w < v->waves; ++w) {
        f->wave[w] = (rl_fast_wave){ 127, w, w << 24, 0, 1, w, 0, 1, c->row_count, f->vectors[w] };
        f->match.wave[w] = &f->wave[w];
        for (unsigned i = 0; i < c->row_count; ++i) {
            const uint32_t *row = m + 22 + c->user_count + 3 * i;
            rl_fast_vector *vec = &f->vectors[w][i];
            vec->row = f->rows[i] = (rl_fast_row){ row[0], row[1] | ((uint64_t)row[2] << 32) };
            for (unsigned lane = 0; lane < 64; ++lane) {
                switch (row[0]) {
                case 1: vec->value[lane] = 8 * lane; break;
                case 5: vec->value[lane] = c->math_abi ? 0x40000000 : 0x3e800000; break;
                case 7: vec->value[lane] = lane ? 2 | 1 << 10 | 3 << 20 : 1 << 10 | 2 << 20; break;
                default: vec->value[lane] = 0; break;
                }
            }
        }
    }
    free(m);
    f->in.count = c->ranges ? c->ranges : 1;
    f->in.cancelled = &f->cancelled;
    f->in.span[0] = (rl_fast_span){ ps_gpu, 32 };
    for (unsigned i = 1; i < f->in.count; ++i)
        f->in.span[i] = (rl_fast_span){ ps_gpu + 32 + 8 * i, 4 };
    if (version == 4)
        f->in.span[63].addr = ps_gpu + 0x1014;
    snprintf(name, sizeof name, "%s.spv", stem);
    f->program = fast_file(name, &v->compute.count);
    v->compute.data = f->program;
    if (c->math_abi) {
        f->bank = fast_file("bank", &f->in.bank.count);
        f->in.bank.data = f->bank;
    }
    return f->program && (!c->math_abi || f->bank);
}

static bool fast_load(fast_fixture *f, unsigned version)
{
    char stem[32];
    snprintf(stem, sizeof stem, "dispatch%u", version);
    return fast_load_named(f, version, stem);
}

static uint64_t fast_cpu(void)
{
    struct timespec now;
    if (clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &now))
        return 0;
    return (uint64_t)now.tv_sec * 1000000000 + now.tv_nsec;
}

TEST(orbis_fast_run_dispatch)
{
    CHECK(fast_init());
    for (unsigned version = 1; version <= 4; ++version) {
        fast_fixture f = { 0 };
        CHECK(fast_load(&f, version));
        rl_fast_token token;
        if (f.c.math_abi) {
            f.in.bank.data = NULL;
            CHECK(same_reason(rl_fast_run(&f.match, &f.in, &token), "FAST math bank"));
            f.in.bank.data = f.bank;
        }
        for (unsigned pass = 0; pass < 3; ++pass) {
            unsigned calls = fast_vk.calls;
            uint64_t begin = fast_cpu();
            const char *why = rl_fast_run(&f.match, &f.in, &token);
            uint64_t end = fast_cpu();
            if (why)
                fprintf(stderr, "FAST version %u: %s\n", version, why);
            CHECK(!why && token.data && token.words == f.c.publication_words);
            CHECK(token.candidate == &f.c && token.variant == f.match.variant);
            CHECK(!fast_vk.bad_grid && fast_vk.calls == calls + 1 && fast_vk.waits == fast_vk.calls);
            uint64_t ticks[2];
            CHECK(!fast_vk.result((VkDevice)fast_vk.real->device, fast_vk.pool, 0, 2, sizeof ticks, ticks,
                                  sizeof ticks[0], VK_QUERY_RESULT_64_BIT));
            double gpu = (double)((ticks[1] - ticks[0]) & fast_vk.mask) * fast_vk.period;
            CHECK(begin && end > begin && gpu > 0);
            fprintf(stderr, "FAST_NS %u %u %u %u %u %" PRIu64 " %.0f\n", version, f.match.variant->waves,
                    f.c.entry_count, f.in.count, pass, end - begin, gpu);
            const uint32_t indices[] = { 0, 1, 2, 2, 1, 3 }, indirect[] = { 6, 1, 0, 0, 0 };
            CHECK(!memcmp(token.data + 512, indices, sizeof indices));
            CHECK(!memcmp(token.data + 896, indirect, sizeof indirect));
            for (unsigned i = 0; i < 4; ++i) {
                const uint32_t pos[] = { i & 1 ? 0 : 0xbf800000, i < 2 ? 0xbf800000 : 0x3f800000,
                                         f.c.math_abi ? 0x3f3504f3 : 0x3e800000, 0x3f800000 };
                CHECK(!memcmp(token.data + 4 * i, pos, sizeof pos));
                if (f.c.publication_abi == 3)
                    CHECK(!memcmp(token.data + 914 + 9 * 512 + 4 * i, pos, sizeof pos));
            }
            CHECK(!token.data[16] && !token.data[518]);
            uint32_t x;
            CHECK(rl_orbis_agc_read(ps_gpu, &x, sizeof x) && x == 0xbf800000);
            free(token.data);
        }
        free(f.program);
        free(f.bank);
    }
    fast_finish();
}

static bool fast_stop(fast_fixture *f, const char *expected, unsigned dispatches)
{
    rl_fast_token token = { .words = 1, .data = f->program };
    unsigned calls = fast_vk.calls;
    const char *why = rl_fast_run(&f->match, &f->in, &token);
    bool ok = same_reason(why, expected) && !token.data && !token.words && !token.candidate && !token.variant &&
              fast_vk.calls == calls + dispatches && fast_vk.waits == fast_vk.calls;
    if (!ok) {
        fprintf(stderr, "FAST expected %s got %s\n", expected, why ? why : "success");
        if (token.data != f->program)
            free(token.data);
    }
    return ok;
}

TEST(orbis_fast_run_rollback)
{
    CHECK(fast_init());
    fast_fixture f = { 0 };
    CHECK(fast_load(&f, 4));
    f.in.span[63].addr = UINT64_C(1) << 48;
    CHECK(fast_stop(&f, "FAST span", 0));
    f.in.span[63].addr = ps_gpu + 2 * page_bytes;
    CHECK(fast_stop(&f, "FAST span denied", 0));
    f.in.span[63].addr = ps_gpu + 2 * page_bytes - 4;
    CHECK(fast_stop(&f, "FAST worker 0 fault", 1));
    f.in.span[63].addr = ps_gpu + 0x1014;
    fast_vk.device.gipa = fast_resolve;
    CHECK(fast_stop(&f, "FAST maxDrawIndexedIndexValue", 0));
    fast_vk.device.gipa = fast_vk.real->gipa;
    fast_vk.device.vkCmdDispatch = NULL;
    CHECK(fast_stop(&f, "FAST device procedure", 0));
    fast_vk.device.vkCmdDispatch = fast_dispatch;
    atomic_store(&f.cancelled, true);
    CHECK(fast_stop(&f, "FAST cancelled", 0));
    atomic_store(&f.cancelled, false);
    size_t k = 5;
    while (k < f.c.variants[1].compute.count && f.program[k] != 0x60010)
        k += f.program[k] >> 16;
    CHECK(k + 5 < f.c.variants[1].compute.count && f.program[k + 2] == 17 && f.program[k + 3] == 2);
    f.program[k + 3] = 1;
    CHECK(fast_stop(&f, "FAST LocalSize", 0));
    f.program[k + 3] = 2;
    ++f.c.variants[1].entry.words;
    CHECK(fast_stop(&f, "FAST entry layout", 0));
    --f.c.variants[1].entry.words;
    --f.c.scratch_words;
    CHECK(fast_stop(&f, "FAST scratch size", 0));
    ++f.c.scratch_words;
    f.vectors[1][0].row.mask ^= 1;
    CHECK(fast_stop(&f, "FAST vector mask", 0));
    f.vectors[1][0].row.mask ^= 1;
    CHECK_EQ(f.rows[0].reg, 0);
    for (unsigned i = 0; i < 64; ++i)
        f.vectors[1][0].value[i] = 4;
    CHECK(fast_stop(&f, "FAST worker 1 fault", 1));
    memset(f.vectors[1][0].value, 0, sizeof f.vectors[1][0].value);
    fast_vk.shorten = true;
    CHECK(fast_stop(&f, "FAST worker 0 fault", 1));
    fast_vk.shorten = false;
    fast_vk.failed = true;
    CHECK(fast_stop(&f, "FAST fence", 1));
    fast_vk.failed = false;
    fast_vk.change = true;
    bool rejected_changed_input = fast_stop(&f, "FAST input changed", 1);
    CHECK(fast_vk.changed);
    CHECK(rejected_changed_input);
    free(f.program);
    fast_finish();
}

#include "fast_limits_test.inc"
#include "fast_draw_test.h"
#endif
