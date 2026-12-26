#include "nvn_priv.h"
#include "nvn_vk.h"
#include "runner.h"

#include <pthread.h>
#include <stdlib.h>

static pthread_t caller;
static unsigned rejected, waits;
static bool on_worker;

static VkResult reject_submit(VkQueue queue, uint32_t count, const VkSubmitInfo *info, VkFence fence)
{
    (void)queue;
    (void)count;
    (void)info;
    (void)fence;
    on_worker = !pthread_equal(caller, pthread_self());
    rejected++;
    return VK_ERROR_OUT_OF_DEVICE_MEMORY;
}

static VkResult unexpected_wait(VkDevice dev, uint32_t count, const VkFence *fences,
                                VkBool32 all, uint64_t timeout)
{
    (void)dev;
    (void)count;
    (void)fences;
    (void)all;
    (void)timeout;
    waits++;
    return VK_TIMEOUT;
}

TEST(nvn_rejected_threaded_submit_has_no_fence_to_wait_for)
{
    CHECK_EQ(setenv("RELIFT_NVN_SUBMIT_THREAD", "1", 1), 0);
    nvn_probes probes;
    if (!T_NEED_NVN(&probes) || !T_NEED_FEATURE("timeline signals", g.timeline_ok))
        return;
    int waited_ms = 0;
    while (!nvn_vk_test_probe_done() && waited_ms < 10000) {
        rl_sleep_ns(1000000);
        waited_ms++;
    }
    if (!nvn_vk_test_probe_done()) {
        t_note("the timeline probe still ran 10 s after bring-up");
        CHECK(nvn_vk_test_probe_done());
        return;
    }
    CHECK(nvn_vk_test_submit_batch());
    nvn_lock();
    CHECK(nvn_vk_settle());
    uint64_t accepted = g.timeline_value;
    caller = pthread_self();
    g.fns.f[VKG_vkQueueSubmit] = (void (*)(void))reject_submit;
    g.fns.f[VKG_vkWaitForFences] = (void (*)(void))unexpected_wait;
    nvn_unlock();
    uint64_t seq = nvn_vk_test_submit_batch();
    nvn_lock();
    nvn_vk_wait_idle();
    CHECK(on_worker);
    CHECK_EQ(rejected, 1);
    CHECK(nvn_vk_test_handed(accepted));
    CHECK(!nvn_vk_test_handed(accepted + 1));
    bool settled = nvn_vk_settle();
    CHECK(seq);
    CHECK(!settled);
    CHECK_EQ(waits, 0);
    nvn_unlock();
    CHECK_EQ(nvn_vk_test_submit_batch(), 0);
    nvn_lock();
    nvn_vk_wait_idle();
    CHECK_EQ(rejected, 1);
    nvn_unlock();
}
