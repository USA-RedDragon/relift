#!/usr/bin/env python3
"""Drive NVN's mapped completion word and two production image readback tails."""
from test_vk_readback import runtime, preamble, between, run

nvn = (runtime / 'guests/switch/nvn/nvn_vk.c').read_text()
slot = between(nvn, 'static bool slot_done(uint32_t s)\n{', '\n}') + '\n}'
rgba = between(nvn, 'uint8_t *nvn_vk_read_rgba8(', '\n}')
rgba = rgba[rgba.index('    if (ok)\n', rgba.index('ok = nvn_vk_flush(r);')):rgba.index('    nvn_vk_staging_free(&s);')]
present = between(nvn[nvn.index('*present_readback(replay'):], '    if (!ok)\n        return NULL;', '\n}')
spec = between(nvn, '    spec.e[spec.n].code = false;', '    spec.e[spec.n].plo = plo;')
helpers = ''
if 'bool nvn_vk_read_bytes(' in nvn:
    helpers = between(nvn, 'bool nvn_vk_read_bytes(', 'bool nvn_vk_staging_new_gpu(')
run(preamble.replace('void *b) { if (lost) return -4;',
                     'void *b) { if (lost) return -4; if (b && result) return result;') + '''
typedef uint64_t rlvk_handle;
#define VK(cmd) cmd
#define vkInvalidateMappedMemoryRanges(...) result
#define VK_WHOLE_SIZE 4
#define VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE 1
#define rl_vkdev() NULL
typedef struct { int sType, memory, size; bool coherent; } VkMappedMemoryRange, rlvk_buf;
typedef struct { uint8_t *map; int memory; } staging;
static struct { int on, seq; } pending[]={{1,1}};
static staging done_buf={mapped};
static struct { staging s; bool coherent; } pres_buf={{mapped},false};
''' + helpers + slot + '''
static struct { struct { bool code; int hash; } e[1]; int n; bool poisoned; } spec;
static struct { staging arena; } g={{mapped}};
static int bytes_hash(const void *data, size_t size) { check("hash guarded",readers,1); return 7; }
static void verify_hash(void) {
    size_t off=0, n=4;
''' + spec + '''
}

static const uint8_t *present(bool ok) {
    size_t bytes=4;
''' + present + '''
}
static bool read_rgba(bool ok, uint8_t *px) {
    size_t bytes=4; staging s={mapped};
''' + rgba + '''
    return ok;
}
int main(void) {
    int cases[]={-1,-4,0,0};
    for (int i=0;i<4;i++) {
        result=cases[i]; lost=i==2;
        spec.poisoned=false;
        verify_hash();
        check("hash rejected",spec.poisoned,lost);
        const uint8_t *p=present(true);
        check("present",p!=NULL,i==3);
        if (p) { check("private",p!=mapped,1); check("pixel",p[0],42); if(p!=mapped) free((void *)p); }
        check("slot",slot_done(0),!lost);
        uint8_t px[4]={99};
        check("rgba",read_rgba(true,px),!lost);
        check("guest sentinel",px[0],lost?99:42);
        check("released",readers,0);
    }
    return failures!=0;
}
''')