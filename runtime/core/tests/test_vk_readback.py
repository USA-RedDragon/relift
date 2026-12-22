#!/usr/bin/env python3
"""Run production completion tails with a deterministic wait and a sentinel mapping."""
from pathlib import Path
import os
import shlex
import subprocess
import tempfile

runtime = Path(__file__).resolve().parents[2]
vk = runtime / 'gpuapi/vk'
swap = (vk / 'vk_swap.c').read_text()
writer = (vk / 'vk_capture.c').read_text()
header = (vk / 'vkf.h').read_text()


def between(source, start, end):
    i = source.index(start)
    return source[i:source.index(end, i)]


def run(source):
    with tempfile.TemporaryDirectory() as tmp:
        exe = Path(tmp) / 'probe'
        subprocess.run(shlex.split(os.environ.get('CC', 'cc')) +
                       ['-std=gnu11', '-Werror', '-o', exe, '-x', 'c', '-'], input=source, text=True, check=True)
        subprocess.run([exe], check=True)


preamble = '''
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define VK_SUCCESS 0
#define VK_TRUE 1
#define VK_ERROR_DEVICE_LOST -4
#define RLVK_SUCCESS 0
#define DFN(s, cmd) cmd
#define vkWaitForFences(...) result
#define vkf_device_result(d, r) (r)
static int result, lost, readers, writes, releases, failures;
static uint8_t mapped[4] = {42};
static int rl_vkdev_read_begin(void *d, void *b) { if (lost) return -4; ++readers; return 0; }
static void rl_vkdev_read_end(void) { --readers; }
static void check(const char *name, int actual, int expected) {
    if (actual != expected) { printf("%s: wait=%d lost=%d got=%d expected=%d\\n", name, result, lost, actual, expected); failures++; }
}
static bool png(const void *p) {
    check("pixel", *(const uint8_t *)p, 42);
    check("PNG outside reader", readers, 0);
    check("PNG private", p != mapped, 1);
    writes++;
    return true;
}
#define rl_png_write_rgb(path,w,h,p,stride,bgra) png(p)
#define vkf_capture_write(frame,time,w,h,p,stride,bgra) png(p)
typedef struct { bool shared; } device;
typedef struct { device *dev; } object;
#include <pthread.h>
#define rl_vkdev_lost() lost
typedef int VkResult;
typedef void *VkFence, *VkCommandBuffer, *VkBuffer, *VkDeviceMemory;
''' + between(swap, 'typedef struct shot_resources', 'typedef struct vkf_swap') + '''
typedef struct { object *dobj; shot_resources shot; unsigned n; bool busy[1]; bool cap_lost; bool cap_busy; int cap_img; uint8_t *cap_ptr; struct { uint32_t width, height; } extent; } vkf_swap;
'''


def capture():
    job = between(header, 'typedef struct vkf_capture_job', '} vkf_capture_job;') + '} vkf_capture_job;'
    wait = between(swap[swap.index('static void window_shot('):], '    if (vkf_device_result(s->dobj->dev, DFN(s, vkQueueSubmit)', 'done:')
    callbacks = between(swap, 'static bool capture_copied', '/**')
    write = between(writer, 'static vkf_capture_job *pending;', 'static void write_job(') + between(writer, 'static void write_job(', '\n}') + '\n}'
    init = between(swap, '    vkf_capture_job job = {', '    vkf_capture_queue(&job);')
    cleanup = between(swap[swap.index('static void window_shot('):], '    shot_free(s, (shot_resources)', '\n}')
    run(preamble + job + callbacks + write + '''
#define vkQueueSubmit(...) 0
#define vkDestroyFence(...) ++releases
#define vkFreeCommandBuffers(...) ++releases
#define vkFreeMemory(...) ++releases
#define vkDestroyBuffer(...) ++releases
#define vkGetFenceStatus(...) result
#define vkResetFences(...) (++releases)
#define vkf_capture_flush() ((void)0)
''' + between(swap, 'static void shot_free(', 'static void host_release(') + '''
static bool shot(vkf_swap *s) {
    void *fence=mapped, *cb=mapped, *mem=mapped, *buf=mapped;
    bool ok = false;
    unsigned w = 1, h = 1;
    void *ptr = mapped;
''' + wait + '''
done:
''' + cleanup + '''
    return ok;
}
int main(void) {
    device d = {true}; object o = {&d}; vkf_swap swap = {.dobj=&o,.cap_ptr=mapped};
    vkf_swap *s=&swap; s->extent.width=s->extent.height=1;
    int frame=0, at=0, bgra=0;
''' + init + '''
    int cases[] = {-1, -4, 2, 0, 0};
    for (int i=0;i<5;i++) {
        result=cases[i]; lost=i==3; writes=releases=0; swap.cap_busy=true;
        s->n=1; s->busy[0]=true;
        wait_all(s);
        check("reset while pending",releases,result ? 0 : 1);
        check("busy while pending",s->busy[0],result!=0);
        releases=0;
        check("window shot",shot(&swap),i==4);
        check("window writes",writes,i==4);
        check("shot resources destroyed",releases,result ? 0 : 4);
        writes=0;
        write_job(&job);
        check("async writes",writes,i==4);
        check("recycled pending slot",swap.cap_busy,result!=0);
        check("balanced",readers,0);
        if (result) {
            check("still waiting",shot_drain(s) || capture_drain(s),0);
            check("no early cleanup",releases,0);
            result=0;
            check("shot retry",shot_drain(s),i!=1);
            check("slot retry",capture_drain(s),i!=1);
            check("destroy once",releases,i==1 ? 0 : 4);
            check("no late PNG",writes,0);
            if (i==1) { /* only after device idle */
                shot_free(s,s->shot);
                s->shot=(shot_resources){0};
                s->cap_lost=false;
            }
        }
    }
    return failures != 0;
}
''')


def capture_reuse():
    tail = between(swap[swap.index('static void capture(vkf_swap *s, VkQueue q, uint32_t i, uint64_t frame, uint64_t at)\n{'):],
                   '    VkSubmitInfo si =', '    vkf_capture_job job = {').split('\n', 1)[1]
    acquire = between(swap, '        if (s->cap_img == i + 1) {', '        uint32_t hi = 0;')
    run(preamble + """
static int signaled, reset_result, submit_result, submits, waits;
struct slot { bool cap_busy; int cap_img; } obj, *s=&obj;
#define vkResetFences(...) (reset_result ? reset_result : (signaled=0))
#define vkQueueSubmit(...) (++submits, submit_result)
#undef vkWaitForFences
/* A timeout stands in for a wait that would never return. */
#define vkWaitForFences(...) (++waits, signaled ? 0 : 2)
static void capture_tail(int i) {
""" + tail + """
}
static int reacquire(int i) {
    int r=0;
    do {
""" + acquire + """
    } while (0);
    return r;
}
int main(void) {
    capture_tail(0);
    check("initial link",s->cap_img,1);
    signaled=1; s->cap_busy=false; /* writer finished before reacquire */
    submit_result=-1;
    capture_tail(1);
    check("old image reacquired",reacquire(0),0);
    check("no abandoned wait",waits,0);
    check("failed submit link",s->cap_img,0);
    check("failed submit busy",s->cap_busy,0);
    submit_result=0;
    reset_result=-4;
    capture_tail(1);
    check("failed reset skips submit",submits,2);
    check("failed reset link",s->cap_img,0);
    check("failed reset busy",s->cap_busy,0);
    reset_result=0;
    capture_tail(1);
    check("successful retry link",s->cap_img,2);
    check("pending retry waits",reacquire(1),2);
    signaled=1;
    check("retry completed",reacquire(1),0);
    check("retry unlinked",s->cap_img,0);
    return failures!=0;
}
""")


if __name__ == '__main__':
    capture()
    capture_reuse()
