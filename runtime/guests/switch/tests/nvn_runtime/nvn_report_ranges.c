/** The production report queue and memory writers, without a GPU or worker thread. */
#include "../../nvn/tests/nvn_test_vm.h"
#include "nvn_priv.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

hos_process hos;
static _Alignas(8) uint8_t bytes[8192];
uint8_t *rl_mem_base(void) { return bytes; }
static void setup(void) { nvn_test_guest_memory(bytes, sizeof bytes); }

#include "nvn_memory.h"
#include "nvn_vk.h"
#include <pthread.h>
#undef VK
#define VK(name) ((PFN_##name)g.fns.f[VKG_##name])
#define pthread_create(...) (abort(), -1)
#include "nvn_counters.c"

nvn_vkdev g;
_Thread_local const char *nvn_wait_site;
bool (nvn_vk_submit)(replay *r) { abort(); }
int nvn_vk_range_fail(const char *why) { abort(); }
bool nvn_spec_guard(nvn_effect effect) { assert(!t_cc); return false; }
int nvn_flag(const char *name, int *cache, int8_t *ab) { return 0; }
int nvn_flag_on(const char *name, int *cache, int8_t *ab) { return 1; }
static unsigned stride, dirty, superseded;
static uint64_t where, width;
void nvn_xfb_stride_written(uint64_t a, uint64_t n) { ++stride; where = a; width = n; }
void rl_dirty_mark_vm(const rl_vm *vm, uint64_t a, uint64_t n) { ++dirty; }
void nvn_watch_wrote(uint64_t a, uint64_t n, bool before) {}
void nvn_mirror_wrote(uint64_t a, uint64_t n) {}
void nvn_mirror_supersede(uint64_t a, uint64_t n) { ++superseded; }
void nvn_track_write_range(uint64_t a, uint64_t n) { abort(); }
static bool capture;
static unsigned segments;
bool nvn_replay_writes_on(void) { return capture; }
void nvn_replay_writev_at(nvn_rw_site site, uint64_t take, nvn_guest_view view, const nvn_rw_seg *v, uint32_t count)
{
    assert(site == NVN_RW_REPORT_GPU && view.offset == 0);
    for (unsigned i = 0; i < count; ++i) {
        ++segments;
        nvn_notify_write(v[i].addr, v[i].n, NVN_WRITE_PUBLISH, v[i].src);
    }
}
void nvn_replay_write(nvn_rw_site site, nvn_guest_view view, uint64_t addr, const void *src, uint64_t n)
{
    assert(site == NVN_RW_REPORT && view.offset == 0);
    ++segments;
    nvn_copy(view, addr, src, n);
}
uint64_t nvn_capture_replay_take(void) { return 0; }
uint64_t nvn_gpu_guest(uint64_t a) { return a; }
uint64_t rl_guest_clock_ns(void) { return 625; }
bool (nvn_vk_flush)(replay *r) { return true; }
bool nvn_vk_begin(replay *r) { return true; }
bool nvn_vk_pass_open(void) { return false; }
void nvn_vk_barrier(VkCommandBuffer cb) {}
uint64_t nvn_trace_order(const char *kind, const char *name, uint64_t queue, uint64_t submit, uint32_t pos,
                         const uint64_t *args, uint32_t n, uint32_t value, bool met) { return 0; }
static void timestamp(VkCommandBuffer cb, VkPipelineStageFlagBits stage, VkQueryPool pool, uint32_t index) {}

int main(void)
{
    setup();
    g.fns.f[VKG_vkCmdWriteTimestamp] = (void (*)(void))timestamp;
    replay r = { .mem = bytes };
    rps[rec].pool = (VkQueryPool)1;
    int failed = 0;
    for (unsigned deferred = 0; deferred <= 1; ++deferred) {
        g.timestamp_period_ns = deferred;
        for (unsigned k = 0; k < 4; ++k) {
            memset(bytes, 0xaa, sizeof bytes);
            r.mem = bytes;
            rps[rec].n = 0;
            if (k == 3 && !deferred)
                continue;
            if (k == 3)
                assert(nvn_counters_report_value(&r, 42, 8176) == RL_OK);
            stride = dirty = superseded = 0;
            uint64_t at = k == 1 ? UINT64_MAX - 7 : k == 2 ? 8 : 8184;
            if (k == 2)
                r.mem += 4096;
            assert(nvn_counters_report_value(&r, 73, at) == RL_OK);
            unsigned valid = k == 2;
            bool ok = stride == valid && superseded == deferred * valid && dirty == (!deferred && valid) &&
                      (!valid || (where == 4104 && width == 16)) && rps[rec].n == deferred * (k >= 2);
            if (deferred)
                walk(rec, NULL, NULL, NULL, 0, rps[rec].n, 625);
            uint8_t expected[sizeof bytes];
            memset(expected, 0xaa, sizeof expected);
            if (k >= 2) {
                unsigned off = k == 2 ? 4104 : 8176;
                rl_st64(expected, off, k == 2 ? 73 : 42);
                rl_st64(expected, off + 8, 12);
            }
            if (!ok || memcmp(bytes, expected, sizeof bytes)) {
                fprintf(stderr, "deferred=%u case=%u stride=%u dirty=%u superseded=%u pending=%u\n",
                        deferred, k, stride, dirty, superseded, rps[rec].n);
                ++failed;
            }
        }
    }
    /* Also check the reverse order: invalid tail, then a valid pending report. */
    rps[rec].n = 0;
    memset(bytes, 0xaa, sizeof bytes);
    stride = dirty = superseded = 0;
    assert(nvn_counters_report_value(&r, 42, sizeof bytes - 8) == RL_OK);
    assert(nvn_counters_report_value(&r, 73, sizeof bytes - 16) == RL_OK);
    if (rps[rec].n != 1 || stride != 1 || superseded != 1 || dirty ||
        where != sizeof bytes - 16 || width != 16) {
        fprintf(stderr, "invalid reservation preceding valid report\n");
        ++failed;
    }
    walk(rec, NULL, NULL, NULL, 0, rps[rec].n, 625);
    assert(dirty == 1 && rl_ld64(bytes, sizeof bytes - 16) == 73 && rl_ld64(bytes, sizeof bytes - 8) == 12);

    /* Changing the replay view between reservations must not relocate the
     * first event. Overwrite a byte to exercise masked publication too. */
    rps[rec].n = 0;
    memset(bytes, 0xaa, sizeof bytes);
    r.mem = bytes + 4096;
    assert(nvn_counters_report_value(&r, 73, 8) == RL_OK);
    nvn_st8(nvn_guest(bytes), 4105, 1);
    r.mem = bytes;
    assert(nvn_counters_report_value(&r, 42, 8) == RL_OK);
    walk(rec, NULL, NULL, NULL, 0, rps[rec].n, 625);
    if (rl_ld64(bytes, 4104) != (73 | 1 << 8) || rl_ld64(bytes, 4112) != 12 || rl_ld64(bytes, 8) != 42) {
        fprintf(stderr, "masked publication changed view\n");
        ++failed;
    }
    /* An intact report is a single capture segment, even at completion. */
    capture = true;
    for (unsigned deferred = 0; deferred <= 1; ++deferred) {
        g.timestamp_period_ns = deferred;
        rps[rec].n = segments = dirty = 0;
        memset(bytes, 0xaa, sizeof bytes);
        r.mem = bytes + 4096;
        assert(nvn_counters_report_value(&r, 73, 8) == RL_OK);
        assert(nvn_counters_report_value(&r, 42, 4088) == RL_OK);
        if (deferred)
            walk(rec, NULL, NULL, NULL, 0, rps[rec].n, 625);
        if (segments != 1 || dirty != 1 || where != 4104 || width != 16 ||
            rl_ld64(bytes, 4104) != 73 || rl_ld64(bytes, 4112) != 12) {
            fprintf(stderr, "capture deferred=%u segments=%u dirty=%u\n", deferred, segments, dirty);
            ++failed;
        }
    }
    return failed != 0;
}
