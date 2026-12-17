#!/usr/bin/env python3
"""Exercise actual generated wait tails plus their runtime hooks with injected VkResults."""
from pathlib import Path
import sys

# Reuse the runtime-wide Vulkan probe harness, not a guest register API.
sys.path.insert(0, str(Path(__file__).resolve().parents[4] / 'core/tests'))
from test_vk_readback import between, run, runtime, vk

queue = (runtime / 'guests/switch/vk/vk_queue.c').read_text()
thunks = (vk / 'gen/vkg_thunks.c').read_text()
source = '''
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef int VkResult;
typedef struct { struct { struct { int shared; } *dev; } *obj; } vkf_call;
#define rl_vkdev_lost() 0
#define VK_SUCCESS 0
static char trace[16];
static void mark(char c) { trace[strlen(trace)]=c; }
#define vkf_result(k, cmd, r) (mark('R'), (r))
#define vkf_shadow_pull(k) mark('P')
#define vkf_queue_unlock(k) mark('U')
#define vkf_wait_return(k) mark('S')
#define fn(...) status
'''
for hook in ['vkf_status_return', 'vkf_wait_pull_return', 'vkf_queue_wait_return']:
    start = 'void ' + hook + '('
    if start in queue:
        source += between(queue, start, '\n}') + '\n}\n'
main = 'int main(void) { int bad=0;\n'
for cmd, end in [('QueueWaitIdle', 'US'), ('DeviceWaitIdle', 'US'), ('WaitForFences', 'S'),
                 ('WaitSemaphores', 'S'), ('GetFenceStatus', '')]:
    body = between(thunks, 'static uint64_t vkt_vk' + cmd + '(', '\n}')
    tail = between(body, 'VkResult r = fn(', 'return vkf_end(')
    source += '''static int test_%s(int status) {
    struct { uint64_t x[1]; } ctx, *c=&ctx;
    vkf_call k={0};
    %s
    return (int32_t)c->x[0];
}
''' % (cmd, tail)
    for status in (-4, -1, 1, 2, 0):
        want = 'R' + ('P' if status == 0 else '') + end
        main += '''memset(trace,0,sizeof trace);
if (test_%s(%d)!=%d || strcmp(trace,"%s")) { printf("%s %d: %%s expected %s\\n",trace); bad++; }
''' % (cmd, status, status, want, cmd, status, want)
run(source + main + 'return bad!=0; }')
