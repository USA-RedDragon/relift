#include "../win.h"
#include <windows.h>
#include <assert.h>
#include <stdio.h>

void rl_rtcode_program(void) {}
void rl_rtcode_profile_dump(void) {}

const rl_win_cb rl_win_cbs[] = {{0}};
const rl_win_func rl_win_funcs[] = {{0}};
const uint32_t rl_win_func_count = 0;

static void check_landing(HMODULE dll, rl_win_desc *d)
{
    uint8_t *page = (uint8_t *)(void *)GetProcAddress(dll, "landing");
    assert(page && !((uintptr_t)page & 4095));
    uint8_t *code = page + RL_WIN_STUB_BYTES;
    uint8_t *slot = page + 4096;
    uint64_t guest = 123;
    int32_t rel = (int32_t)(slot - (code + 16));
    void *target = (void *)(uintptr_t)rl_win_land_to;
    code[0] = 0x49;
    code[1] = 0xba;
    memcpy(code + 2, &guest, 8);
    code[10] = 0xff;
    code[11] = 0x25;
    memcpy(code + 12, &rel, 4);
    memcpy(slot, &target, sizeof target);
    rl_win_stub *stub = (rl_win_stub *)d->stubs;
    const void *saved = stub->stub;
    stub->stub = page;
    DWORD old, ignored;
    assert(VirtualProtect(page, 4096, PAGE_EXECUTE_READ, &old));
    assert(rl_win_land_guest((uintptr_t)code) == guest);
    assert(VirtualProtect(page, 4096, PAGE_EXECUTE, &ignored));
    assert(!rl_win_land_guest((uintptr_t)code));
    assert(VirtualProtect(page, 4096, PAGE_EXECUTE_READ, &ignored));
    assert(VirtualProtect(slot, 4096, PAGE_EXECUTE, &ignored));
    assert(!rl_win_land_guest((uintptr_t)code));
    assert(VirtualProtect(slot, 4096, PAGE_READONLY | PAGE_GUARD, &ignored));
    assert(!rl_win_land_guest((uintptr_t)code));
    assert(VirtualProtect(slot, 4096, PAGE_READWRITE, &ignored));
    assert(VirtualProtect(page, 4096, PAGE_READONLY | PAGE_GUARD, &ignored));
    assert(!rl_win_land_guest((uintptr_t)code));
    assert(VirtualProtect(page, 4096, old, &ignored));
    stub->stub = saved;
}

int main(void)
{
    HMODULE dll = LoadLibraryA("discovery.dll");
    assert(dll);
    rl_win_desc *d = (rl_win_desc *)(void *)GetProcAddress(dll, "test_image");
    assert(d);
    d->base = (uintptr_t)dll;
    DWORD old;
    DWORD *slot = (DWORD *)((uint8_t *)dll + RL_WIN_DESC_RVA_AT);
    assert(VirtualProtect(slot, sizeof *slot, PAGE_READWRITE, &old));
    *slot = (DWORD)((uintptr_t)d - d->base);
    d->size = UINT64_MAX;
    d->unit_count = 0;
    assert(!rl_win_find_module(d->base));
    d->unit_count = 1;
    d->size = 4096;
    *slot = UINT32_MAX;
    assert(!rl_win_find_module(d->base));
    *slot = (DWORD)((uintptr_t)d - d->base);
    assert(VirtualProtect(slot, sizeof *slot, old, &old));
    rl_fn_map *map = (rl_fn_map *)d->units[0]->maps[0];
    rl_fn_info *fn = (rl_fn_info *)map->fns;
    const char **names[] = { &map->module, &map->shard, &fn->host_sym, &fn->guest_name };
    for (size_t i = 0; i < ARRAYSIZE(names); i++) {
        const char *saved = *names[i];
        *names[i] = (const char *)1;
        assert(!rl_win_find_module(d->base));
        assert(!d->registered);
        *names[i] = saved;
    }
    const uint8_t *id = d->image_id;
    d->image_id = (const uint8_t *)1;
    assert(!rl_win_find_module(d->base));
    d->image_id = id;
    rl_fn_entry *entry = (rl_fn_entry *)d->units[0]->fns;
    rl_fn *targets[] = { &entry->fn, &fn->fn };
    for (size_t i = 0; i < ARRAYSIZE(targets); i++) {
        rl_fn saved = *targets[i];
        *targets[i] = (rl_fn)(uintptr_t)d;
        assert(!rl_win_find_module(d->base));
        *targets[i] = saved;
    }
    rl_win_stub *stub = (rl_win_stub *)d->stubs;
    const void *saved = stub->stub;
    stub->stub = (const void *)VirtualProtect;
    assert(!rl_win_find_module(d->base));
    stub->stub = saved;
    assert(!d->registered);
    fn->guest_name = NULL;
    d->program_lo = d->base;
    d->program_hi = d->base + d->size;
    entry->guest_addr = d->base;
    fn->guest_addr = fn->fn_addr = d->base;
    fn->guest_size = 1;
    assert(rl_win_attach(d));
    assert(rl_win_find_module(d->base) == d);
    check_landing(dll, d);
    assert(FreeLibrary(dll));
    assert(GetModuleHandleA("discovery.dll") == dll);
    puts("descriptor checks passed");
    return 0;
}
