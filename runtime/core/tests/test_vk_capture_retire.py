#!/usr/bin/env python3
"""Inject timeline failures through the production NVN callbacks and writer."""
from test_vk_readback import between, run, runtime, preamble, writer, header

nvn = (runtime / 'guests/switch/nvn/nvn_vk.c').read_text()
job = between(header, 'typedef struct vkf_capture_job', '} vkf_capture_job;') + '} vkf_capture_job;'
callbacks = between(nvn, 'typedef struct cap_job {', '/**')
write = between(writer, 'static vkf_capture_job *pending;', 'static void write_job(') + between(writer, 'static void write_job(', '\n}') + '\n}'
run(preamble + job + '''
#define VK(cmd) cmd
#define vkWaitSemaphores(...) result
#define VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO 1
#define nvn_vk_staging_free(...) (++releases)
typedef int staging;
typedef struct { int sType, semaphoreCount; uint64_t *pSemaphores, *pValues; } VkSemaphoreWaitInfo;
static struct { uint64_t timeline; } g;
static uint64_t idle;
#define rl_vkdev_idle_epoch() idle
''' + callbacks + write + '''
int main(void) {
    int cases[] = {2, -1, -2, -4, 0};
    for (int i=0; i<5; ++i) {
        result=cases[i]; releases=writes=0; lost=0;
        cap_job *j = calloc(1, sizeof *j);
        vkf_capture_job job = {.w=1,.h=1,.stride=4,.px=mapped,.shared=true,
                               .ready=cap_ready,.deferred=&j->pending,.poll=cap_poll,.done=cap_done,.arg=j};
        write_job(&job);
        check("staging released", releases, !result);
        check("encoded", writes, !result);
        lost=result==VK_ERROR_DEVICE_LOST;
        retry_jobs();
        check("still pending",releases,!result);
        result=0;
        retry_jobs();
        if (lost) {
            check("loss before idle",releases,0);
            ++idle;
        }
        retry_jobs();
        check("released once",releases,1);
    }
    return failures!=0;
}
''')
