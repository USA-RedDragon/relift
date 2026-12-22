#!/usr/bin/env python3
"""Exercise capture fence reuse and retirement against fault-injected dispatch."""
from test_vk_readback import between, header, preamble, run, swap, vk, writer

core = (vk / 'vk_core.c').read_text()
fixture = preamble.replace('bool shared;', 'bool shared; struct vkf_swap *deferred_swaps;')
fixture = fixture.replace('typedef struct { object *dobj;', '''typedef struct vkf_swap {
    struct vkf_swap *deferred_next;
    int host, host_n, dev;
    int img[2], mem[2], done[2], pool;
    VkFence cap_fence;
    VkBuffer cap_buf;
    VkDeviceMemory cap_mem;
    VkCommandBuffer cap_cmd;
    object *dobj;''')
fixture += between(header, 'typedef struct vkf_capture_job', '} vkf_capture_job;') + '} vkf_capture_job;\n'
fixture += '''
#include <assert.h>
#undef vkf_device_result
static int rl_vkdev_result(int r) { if (r == VK_ERROR_DEVICE_LOST) lost = 1; return r; }
typedef device vkf_dev;
''' + between(core, 'VkResult vkf_device_result(', 'VkResult vkf_result(') + '''
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static int reset_error, submit_error, submits, waits, in_flight, signaled, seen[11], flushes;
static bool flush_job;
static void release(int id) {
    assert(id > 0 && id <= 10 && !seen[id]++ && !in_flight);
    ++releases;
}
#define vkDestroyImage(d,i,a) release(i)
#define vkDestroyFence(d,i,a) release((int)(uintptr_t)i)
#define vkFreeCommandBuffers(...) abort()
#define vkFreeMemory(d,i,a) release((int)(uintptr_t)i)
#define vkUnmapMemory(d,i) assert(!in_flight)
#define vkDestroyBuffer(d,i,a) release((int)(uintptr_t)i)
#define vkDestroyCommandPool(d,i,a) release(i)
#define vkGetFenceStatus(...) (signaled ? 0 : 1)
#define vkResetFences(...) (reset_error ? reset_error : (signaled = 0))
#define vkQueueSubmit(...) (++submits, submit_error ? submit_error : (in_flight = 1, 0))
#undef vkWaitForFences
#define vkWaitForFences(...) (++waits, signaled ? 0 : -1)
#define rl_vkdev_wait_idle(...) (in_flight ? -1 : 0)
#define vkf_device_wait_idle(...) (in_flight ? -1 : 0)
''' + between(writer, 'static vkf_capture_job *pending;', 'static void *writer_main(') + '''
static vkf_capture_job queued;
static void vkf_capture_flush(void) {
    if (flush_job) {
        flush_job = false;
        ++flushes;
        write_job(&queued);
    }
}
''' + between(swap, 'static void shot_free(', 'static void host_release(') + between(
    swap, 'static void capture_release(', '    host_release(s);') + '}\n' + between(
    swap, 'static void retry_swaps(', 'uint64_t vkh_vkCreateSwapchainKHR(') + between(
    swap, 'static bool capture_copied', '/**') + '''
static void start(vkf_swap *s, int i) {
    assert(capture_drain(s));
    int frame = 1, at = 1, bgra = 0;
''' + between(swap, '    /* The writer can finish before the old image', '    vkf_capture_queue(&job);') + '''
    queued = job;
}
static int acquire(vkf_swap *s, int i) {
    int r = 0;
    do {
''' + between(swap, '        if (s->cap_img == i + 1) {', '        uint32_t hi = 0;') + '''
    } while (0);
    return r;
}

enum fault_case { RESET_OOM, SUBMIT_OOM, WAIT_OOM_ON_DESTROY, RESET_LOST };
int main(void) {
    for (int shared = 0; shared <= 1; ++shared) {
        for (enum fault_case fault = RESET_OOM; fault <= RESET_LOST; ++fault) {
            device d = {.shared = shared};
            object o = {&d};
            vkf_swap s = {.dobj = &o, .n = 2, .img = {1, 2}, .mem = {3, 4},
                          .done = {5, 6}, .cap_fence = (void *)7, .cap_buf = (void *)8, .cap_mem = (void *)9,
                          .pool = 10, .cap_ptr = mapped, .extent = {1, 1}};
            memset(seen, 0, sizeof seen);
            in_flight = waits = flushes = reset_error = submit_error = releases = 0;
            signaled = submits = writes = lost = 0;
            start(&s, 0);
            assert(in_flight && s.cap_busy && s.cap_img == 1);
            if (fault == WAIT_OOM_ON_DESTROY) {
                flush_job = true;
                swap_free(&s);
                retry_swaps(&d);
                assert(!releases && !writes && flushes == 1 && d.deferred_swaps == &s);
                signaled = 1;
                in_flight = 0;
            } else {
                signaled = 1;
                in_flight = 0;
                queued.shared = true; /* Check private staging even for a foreign slot. */
                write_job(&queued);
                assert(writes == 1 && !s.cap_busy && s.cap_img == 1);
                if (fault == RESET_OOM) reset_error = -1;
                if (fault == SUBMIT_OOM) submit_error = -1;
                if (fault == RESET_LOST) reset_error = VK_ERROR_DEVICE_LOST;
                start(&s, 1);
                assert(!s.cap_busy && !s.cap_img && submits == 1 + (fault == SUBMIT_OOM));
                assert(!acquire(&s, 0) && !acquire(&s, 1) && waits == 1);
                swap_free(&s);
            }
            retry_swaps(&d);
            retry_swaps(&d);
            assert(!d.deferred_swaps && releases == 10 && lost == (shared && fault == RESET_LOST));
            assert(!readers && !failures);
        }
    }
    puts("eight capture fault cases passed; each released ten resources once");
    return 0;
}
'''
run(fixture)
