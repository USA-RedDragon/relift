#include "../vk_submit.c"
#include <assert.h>

static vkf_wrapper *recording;
static unsigned fences;
static bool completed[4], fail_create, fail_marker, fail_reset;
static unsigned waits, destroys;

void *vkf_map_get(const vkf_map *map, uint64_t key)
{
    (void)map;
    assert(key == 1);
    return recording;
}

VkResult vkf_device_result(const vkf_dev *d, VkResult r) { (void)d; return r; }
void vkf_wait_enter(vkf_call *k, uint64_t timeout) { (void)k; assert(timeout); }
void rl_log(int level, const char *tag, const char *msg, ...)
{
    (void)tag; (void)msg;
    assert(level == RL_LOG_WARN);
}

void vkf_decode_cb_reset(const vkf_fns *fns, void *dev, vkf_dev *d, void *cb, bool freed)
{
    (void)fns; (void)dev; (void)d; (void)cb; (void)freed;
    abort();
}

static VkResult VKAPI_PTR create(VkDevice d, const VkFenceCreateInfo *ci, const VkAllocationCallbacks *a, VkFence *out)
{
    (void)d; (void)ci; (void)a;
    if (fail_create)
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    *out = (VkFence)(uintptr_t)++fences;
    return VK_SUCCESS;
}

static VkResult VKAPI_PTR submit(VkQueue q, uint32_t n, const VkSubmitInfo *si, VkFence f)
{
    (void)q; (void)si;
    assert(!n && f);
    return fail_marker ? VK_ERROR_OUT_OF_HOST_MEMORY : VK_SUCCESS;
}

static VkResult VKAPI_PTR status(VkDevice d, VkFence f)
{
    (void)d;
    assert((uintptr_t)f <= 4);
    return completed[(uintptr_t)f - 1] ? VK_SUCCESS : VK_NOT_READY;
}

static VkResult VKAPI_PTR wait_queue(VkQueue q)
{
    assert((uintptr_t)q == 1);
    assert(!wrapper_idle(NULL, NULL, recording));
    waits++;
    return VK_SUCCESS;
}

static VkResult VKAPI_PTR reset(VkDevice d, uint32_t n, const VkFence *f)
{
    (void)d;
    assert(n == 1 && *f);
    return fail_reset ? VK_ERROR_OUT_OF_HOST_MEMORY : VK_SUCCESS;
}

static void VKAPI_PTR destroy(VkDevice d, VkFence f, const VkAllocationCallbacks *a)
{
    (void)d; (void)a;
    assert(f);
    destroys++;
}

int main(int argc, char **argv)
{
    if (argc > 1) {
        fail_create = argv[1][0] == 'c';
        fail_marker = argv[1][0] == 'm';
        fail_reset = argv[1][0] == 'r';
        assert(fail_create || fail_marker || fail_reset);
    }
    vkf_dev d = {.wrap_lock = PTHREAD_MUTEX_INITIALIZER, .host_queues = 3};
    recording = new_wrapper(&d);
    vkf_fns fns = {.f = {
        [VKG_vkCreateFence] = (void (*)(void))create,
        [VKG_vkQueueSubmit] = (void (*)(void))submit,
        [VKG_vkGetFenceStatus] = (void (*)(void))status,
        [VKG_vkQueueWaitIdle] = (void (*)(void))wait_queue,
        [VKG_vkResetFences] = (void (*)(void))reset,
        [VKG_vkDestroyFence] = (void (*)(void))destroy,
    }};
    vkf_call k = {.fns = &fns};
    VkCommandBuffer cb = (VkCommandBuffer)(uintptr_t)1;
    vkf_used used = {.cb = &cb, .n = 1, .cap = 1};
    track(&k, NULL, &d, (VkQueue)(uintptr_t)1, &used, "vkQueueSubmit");
    if (fail_create || fail_marker) {
        assert(waits == 1);
        assert(wrapper_idle(&fns, NULL, recording));
    } else if (fail_reset) {
        completed[0] = true;
        vkf_wdead moved = {0};
        take_subs(&moved, recording);
        assert(moved.nsubs == 1);
        sub_put(moved.subs[0]);
        free(moved.subs);
        reap(&fns, NULL, &d);
        assert(destroys == 1 && !d.wsub_free);
    } else {
        for (uintptr_t q = 2; q <= 3; q++)
            track(&k, NULL, &d, (VkQueue)q, &used, "vkQueueSubmit");
        completed[1] = completed[2] = true;
        assert(!wrapper_idle(&fns, NULL, recording));
        completed[0] = true;
        assert(wrapper_idle(&fns, NULL, recording));
        vkf_wdead moved = {0};
        take_subs(&moved, recording);
        assert(moved.nsubs == 3);
        free(moved.subs);
    }
    free(recording);
    for (unsigned pool = 0; pool < 2; pool++) {
        vkf_wsub *sub = pool ? d.wsub_free : d.wsubs;
        while (sub) {
            vkf_wsub *next = sub->next;
            free(sub);
            sub = next;
        }
    }
    pthread_mutex_destroy(&d.wrap_lock);
    return 0;
}
