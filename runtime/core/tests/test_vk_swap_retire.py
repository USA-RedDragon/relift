#!/usr/bin/env python3
"""Exercise actual teardown through deferred swap retry, not a fake destroy."""
from test_vk_readback import between, preamble, run, swap

helpers = between(swap, 'static void shot_free(', 'static void retire_semaphores(')
free = between(swap, 'static void swap_free(', '    for (uint32_t i = 0; i < s->n; i++)')
retry = between(swap, 'static void retry_swaps(', 'uint64_t vkh_vkCreateSwapchainKHR(')
run(preamble.replace('bool shared;', 'bool shared; struct vkf_swap *deferred_swaps;')
    .replace('typedef struct { object *dobj;', '''typedef struct vkf_swap {
    struct vkf_swap *deferred_next; int host, nretired, host_n;
    object *dobj;''') + '''
typedef device vkf_dev;
static pthread_mutex_t g_lock=PTHREAD_MUTEX_INITIALIZER;
#define vkf_capture_flush() ((void)0)
#define vkDestroyFence(...) ++releases
#define vkFreeCommandBuffers(...) ++releases
#define vkFreeMemory(...) ++releases
#define vkDestroyBuffer(...) ++releases
#define vkGetFenceStatus(...) result
#define vkResetFences(...) abort()
static int injected_idle;
#define rl_vkdev_wait_idle(...) injected_idle
#define vkf_device_wait_idle(...) injected_idle
''' + helpers + free + '''
    ++writes; /* reached the destruction block */
}
''' + retry + '''
int main(void) {
    int cases[]={2,-1,-2,-4};
    for (int shared=0;shared<=1;++shared) for (int i=0;i<4;++i) {
        device d={shared}; object o={&d};
        result=injected_idle=cases[i]; lost=i==3; writes=releases=0;
        vkf_swap s={.dobj=&o,.cap_busy=true,.cap_lost=lost,
                    .shot={mapped,mapped,mapped,mapped,lost}};
        swap_free(&s);
        check("deferred",d.deferred_swaps==&s,1);
        retry_swaps(&d);
        check("retained",releases+writes,0);
        injected_idle=0;
        retry_swaps(&d);
        retry_swaps(&d);
        check("freed shot once",releases,4);
        check("freed swap once",writes,1);
        check("empty",d.deferred_swaps==NULL,1);
    }
    return failures!=0;
}
''')
