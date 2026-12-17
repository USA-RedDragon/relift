#!/usr/bin/env python3
"""A successful wait after singleton loss must not publish shadow bytes."""
from test_vk_readback import between, run, preamble, runtime, vk

mem = (vk / 'vk_mem.c').read_text()
queue = (runtime / 'guests/switch/vk/vk_queue.c').read_text()
run(preamble + '''
#define RL_VK_MAP_SHADOW 1
#define VK_WHOLE_SIZE UINT64_MAX
#define rl_vm_host_access(...) 0
#define close_chunks(...) abort()
#define rl_vkdev_shadow_begin() (!lost)
#define rl_vkdev_shadow_end() ((void)0)
typedef int VkResult;
typedef struct { bool shared, mapped; int mode; uint8_t *base,*open,*host;
    uint64_t size,va,va_size,open_n; struct { uint8_t *host; } shm; } vkf_mem;
typedef struct { object *obj; } vkf_call;
static struct { struct { struct { uint8_t *base; } *vm; } cfg; } vkf;
static uint64_t g_chunk=1, g_opened;
''' + between(mem, 'enum { SYNC_LINE', '/**') + between(mem, 'static void open_chunk(', 'static bool track_fault(') +
    between(mem, 'static void sync_range(', 'uint64_t rl_vk_shadow_chunks_opened(') + '''
static vkf_mem record;
static void vkf_shadow_pull(vkf_call *k) { ++writes; sync_range(&record,0,1,false); }
''' + between(queue, 'void vkf_status_return(', 'void vkf_settle(') + '''
int main(void) {
    uint8_t guest=0,base=0,open=0;
    __typeof__(*vkf.cfg.vm) vm={&guest}; vkf.cfg.vm=&vm;
    device d={true}; object o={&d}; vkf_call k={&o};
    record=(vkf_mem){.size=1,.va_size=1,.shared=true,.mode=1,.mapped=true,.base=&base,.host=mapped,.shm={&guest}};
    lost=1;
    vkf_status_return(&k, VK_SUCCESS);
    check("pull after loss",writes,0);
    check("wait guest",guest,0);
    guest=base=0;
    sync_range(&record,0,1,false);
    check("invalidate guest",guest,0);
    guest=base=0; record.open=&open;
    open_chunk(&record,0);
    check("fault guest",guest,0);
    check("base",base,0);
    record.open=NULL; lost=0;
    vkf_status_return(&k,VK_SUCCESS);
    check("healthy",guest,42);
    guest=base=0; lost=1; record.shared=d.shared=false;
    vkf_status_return(&k,VK_SUCCESS);
    check("independent",guest,42);
    return failures!=0;
}
''')
