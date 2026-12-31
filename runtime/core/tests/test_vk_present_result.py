#!/usr/bin/env python3
"""Run the production resolver and present watcher with a failing KHR dispatch."""
from test_vk_readback import between, run, runtime, preamble, vk

core = runtime / 'core'
source = (core / 'vkdev.c').read_text()
wrappers = between(source, 'static rlvk_gipa_fn driver_instance', 'static bool g_tried')
watch = between((core / 'present.c').read_text(), '    if (keep)\n        pc_capture(p, n);', '    if (capture)\n        keep_capture(p);')
flip = (vk / 'vk_flip.c').read_text()
ready = between(flip, 'void vkf_flip_device_ready(', '\n}') + '\n}'
wait = between(flip, '        VkResult r = j.wait(', '        int64_t t = mono_ns();')
run(preamble + '''
#include <pthread.h>
#include <stdatomic.h>
#define RLVK_CALL
#define RLVK_ERROR_EXTENSION_NOT_PRESENT -7
#define RLVK_FORMAT_B8G8R8A8_UNORM 1
#define RLVK_FORMAT_B8G8R8A8_SRGB 2
#define pc_capture(...) ((void)0)
#define hdr_preview(...) ((void)0)
#define rl_flashwatch_push(f,work,pixels,w,h,stride,bgra) png(pixels)
typedef int rlvk_result;
typedef uint64_t rlvk_handle;
typedef void rlvk_submit_info;
typedef void (*rlvk_proc)(void);
typedef rlvk_proc (*rlvk_gipa_fn)(rlvk_handle, const char *);
static struct { rlvk_handle device, queue, guest_queue; } g_dev = { 1, 11, 12 };
static int rl_vkdev_result(int r) { if (r == -4) lost=1; return r; }
static int wait_present(uint64_t d,uint64_t s,uint64_t id,uint64_t t) { return -4; }
static int other_present(uint64_t d,uint64_t s,uint64_t id,uint64_t t) { return d==2 ? -4 : -1; }
static int queue_idle(uint64_t q) { return q==11 || q==12 ? 0 : -1; }
static int other_idle(uint64_t q) { return q==22 ? -4 : -1; }
static rlvk_proc resolve(uint64_t d,const char *name) {
    if (!strcmp(name,"vkQueueWaitIdle")) return (rlvk_proc)(d==1 ? queue_idle : other_idle);
    return (rlvk_proc)(d==1 ? wait_present : other_present);
}
/* Like a loader trampoline, route the instance entry by its first argument. */
static rlvk_proc instance_proc(uint64_t instance,const char *name) {
    return resolve(2,name);
}
''' + wrappers + '''
typedef int VkResult;
typedef uint64_t VkDevice;
typedef rlvk_gipa_fn PFN_vkGetDeviceProcAddr;
typedef struct { bool shared; void (*wait_present)(void); } vkf_dev;
typedef struct { __typeof__(&wait_present) checked_WaitForPresentKHR; } rlvk_dev;
static rlvk_dev singleton;
#define rl_vkdev() (&singleton)
#define rl_log(...) ((void)0)
#define VKF_FN(...) resolve
#define WAIT_NS 4
''' + ready + '''

int main(void) {
    shared_instance=1;
    driver_instance=instance_proc;
    driver_device=resolve;
    __typeof__(&wait_present) present=(__typeof__(present))checked_gipa(1,"vkWaitForPresentKHR");
    __typeof__(&queue_idle) idle=(__typeof__(idle))checked_gipa(1,"vkQueueWaitIdle");
    load_checked(1);
    queues_ready=true;
    const char *names[]={"vkQueueSubmit","vkQueueSubmit2","vkQueueSubmit2KHR","vkWaitForFences",
                         "vkQueueWaitIdle","vkDeviceWaitIdle","vkGetFenceStatus","vkWaitSemaphores",
                         "vkWaitSemaphoresKHR","vkWaitForPresentKHR"};
    rlvk_gipa_fn get=(__typeof__(get))checked_gipa(1,"vkGetDeviceProcAddr");
    check("recursive device resolver", get(2,"vkGetDeviceProcAddr")== (rlvk_proc)get,1);
    check("recursive instance resolver", get(2,"vkGetInstanceProcAddr")== (rlvk_proc)checked_gipa,1);
    for (unsigned i=0;i<sizeof names/sizeof *names;i++) {
        rlvk_proc checked=get(1,names[i]);
        check(names[i],checked!=NULL && checked!=resolve(1,names[i]),1);
        check("instance alias",checked_gipa(1,names[i])==checked,1);
        check("separate device",get(2,names[i])==resolve(2,names[i]),1);
    }
    __typeof__(&wait_present) other=(__typeof__(other))get(2,"vkWaitForPresentKHR");
    check("second device via GDPA",other(2,1,0,0),-4);
    check("second device via cached GIPA",present(2,1,0,0),-4);
    check("foreign device loss isolated",lost,0);
    check("second queue via cached GIPA",idle(22),-4);
    check("foreign queue loss isolated",lost,0);
    check("shared queue",idle(11),0);
    check("shared guest queue",idle(12),0);
    lost=0;
    singleton.checked_WaitForPresentKHR=(__typeof__(singleton.checked_WaitForPresentKHR))get(1,"vkWaitForPresentKHR");
    vkf_dev shared={.shared=true};
    vkf_flip_device_ready(&shared,1,true);
    struct { __typeof__(&wait_present) wait; int dev,sw,id; } j={(__typeof__(&wait_present))shared.wait_present,1,2,3};
''' + wait + '''
    check("present result",r,-4);
    check("published",lost,1);
    /* An instance may advertise the extension before device selection, then
     * a device without it can leave that cached trampoline in a table. */
    driver_WaitForPresentKHR=NULL;
    check("absent extension",j.wait(1,2,3,4),RLVK_ERROR_EXTENSION_NOT_PRESENT);
    bool keep=false,watch=true;
    struct { int sc_w,sc_h,sc_format; void *d; struct { void *map; } readback; } obj={1,1,0,NULL,{mapped}},*p=&obj;
    for (lost=0;lost<=1;lost++) {
        writes=0;
''' + watch + '''
        check("flashwatch",writes,!lost);
        check("balanced",readers,0);
    }
    return failures!=0;
}
''')