#include "wiiu.h"
#include <assert.h>

static int calls, fail_at, destroyed, published;
static uint64_t stack_size;

int rl_vm_set(rl_vm *vm, uint64_t addr, uint64_t size, uint32_t perm, uint64_t tag, int content)
{
    (void)vm;
    (void)perm;
    (void)tag;
    (void)content;
    if (addr + size == 0x30000000u)
        stack_size = size;
    return ++calls == fail_at ? -1 : 0;
}

#define rl_core_init(g, cpu) ((void)(g), 0)
#define rl_ppc_set_timebase_hz(hz) ((void)(hz))
#define rl_vm_init_size(vm, n, page) ((vm)->base = NULL, 0)
#define rl_set_mem_base(mem) (++published)
#define rl_fault_install(vm) do { rl_wiiu_image_free(&im); return 5; } while (0)
#define rl_vm_destroy(vm) (++destroyed)
#define rl_vm_kernel_write(vm, addr, data, size) ((void)(vm))
#include "../../run.c"

static int boot(uint32_t stack, uint32_t addr, int reject)
{
    uint8_t image[] = {
        'R','L','W','U', 0,0,0,1, 2,0,0,0, 0,0,0,0, 0,0,0,0, 0,0,0,0, 0,0,0,1,
        2,0,0,0, 0,0,0,4, 0,0,0,1, 0,0,0,0, 0,0,0,0, 0,0,0,0,
    };
    rl_wiiu_st32(image, 20, stack);
    rl_wiiu_st32(image, 28, addr);
    calls = destroyed = published = 0;
    fail_at = reject;
    return rl_wiiu_main(NULL, image, sizeof image);
}

int main(void)
{
    assert(boot(UINT32_MAX, 0x02000000, 0) == 4);
    assert(!calls && !published);
    assert(boot(0, 0xbffffffe, 0) == 4);
    assert(destroyed == 1 && !published);
    for (int i = 1; i <= 8; ++i) {
        assert(boot(0, 0x02000000, i) == 4);
        assert(calls == i && destroyed == 1 && !published);
    }
    assert(boot(0x100001, 0x02000000, 0) == 5);
    assert(published == 1 && stack_size == 0x101000);
    return 0;
}