#include "core.h"
#include <relift/finish.h>
#include <windows.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static rl_config cfg;
static const rl_guest_desc guest = { .address_bits = 32, .page_size = 0x1000 };

typedef void *(WINAPI *map_view_fn)(HANDLE, HANDLE, void *, ULONG64, SIZE_T, ULONG, ULONG, void *, ULONG);
static map_view_fn real_map_view;
static unsigned fail_at, map_calls, map_successes;
extern FARPROC (WINAPI *__real___imp_GetProcAddress)(HMODULE, LPCSTR);

static void *WINAPI test_map_view(HANDLE section, HANDLE process, void *addr, ULONG64 offset, SIZE_T size,
                                  ULONG flags, ULONG protect, void *params, ULONG nparams)
{
    ++map_calls;
    if (fail_at && map_calls == fail_at) {
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return NULL;
    }
    void *result = real_map_view(section, process, addr, offset, size, flags, protect, params, nparams);
    if (result)
        ++map_successes;
    return result;
}

static FARPROC WINAPI test_get_proc_address(HMODULE module, LPCSTR symbol)
{
    FARPROC proc = __real___imp_GetProcAddress(module, symbol);
    if (proc && (uintptr_t)symbol > 0xffff && !strcmp(symbol, "MapViewOfFile3")) {
        real_map_view = (map_view_fn)(uintptr_t)proc;
        return (FARPROC)(uintptr_t)test_map_view;
    }
    return proc;
}

FARPROC (WINAPI *__wrap___imp_GetProcAddress)(HMODULE, LPCSTR) = test_get_proc_address;
rl_config *rl_cfg(void) { return &cfg; }
const rl_guest_desc *rl_core_guest(void) { return &guest; }
uint32_t rl_os_page_size(void) { SYSTEM_INFO si; GetSystemInfo(&si); return si.dwPageSize; }
void rl_log(int level, const char *tag, const char *fmt, ...) { (void)level; va_list ap; va_start(ap, fmt); fprintf(stderr, "%s: ", tag); vfprintf(stderr, fmt, ap); fputc('\n', stderr); va_end(ap); }
_Noreturn void rl_stop(const char *kind, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "%s: ", kind);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
    abort();
}
bool rl_cw_host_masked(const rl_vm *vm, uint64_t addr, uint64_t size) { (void)vm; (void)addr; (void)size; return false; }
bool rl_cw_written(uint64_t addr, uint64_t size) { (void)addr; (void)size; return false; }
void rl_cw_guard(void) {}
void rl_cw_unguard(void) {}
bool rl_cw_host_code_guarded(const rl_vm *vm, uint64_t addr, uint64_t size) { (void)vm; (void)addr; (void)size; return false; }
void rl_dirty_attach(uint8_t *marks, uint64_t size) { (void)marks; (void)size; }
void rl_dirty_detach(const uint8_t *marks) { (void)marks; }
void rl_dirty_mark_vm(const rl_vm *vm, uint64_t addr, uint64_t size) { (void)vm; (void)addr; (void)size; }

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL line %d: %s (Win32 error %lu)\n", __LINE__, #x, (unsigned long)GetLastError()); return 1; } } while (0)

static int aliases(void)
{
    rl_vm vm;
    rl_shm shm;
    const uint64_t a = 0x24000, b = 0x54000, size = 0x8000;
    CHECK(rl_vm_init(&vm, 25, 0x4000) == 0);
    CHECK(rl_shm_create(&shm, size) == 0);
    CHECK(rl_vm_map_shm(&vm, a, size, &shm) == 0);
    CHECK(rl_vm_map_shm(&vm, b, size, &shm) == 0);
    CHECK(rl_vm_set(&vm, a, size, RL_VM_RW, 1, RL_VM_KEEP) == 0);
    CHECK(rl_vm_set(&vm, b, size, RL_VM_RW, 1, RL_VM_KEEP) == 0);
    vm.base[a] = 7;
    vm.base[b + size - 1] = 9;
    CHECK(vm.base[b] == 7);
    CHECK(vm.base[a + size - 1] == 9);
    CHECK(shm.host[size - 1] == 9);
    CHECK(rl_vm_set(&vm, a, 0x4000, RL_VM_NONE, 0, RL_VM_DISCARD) == 0);
    CHECK(rl_vm_set(&vm, a, 0x4000, RL_VM_RW, 2, RL_VM_FRESH) == 0);
    CHECK(vm.base[a] == 0);
    vm.base[a] = 11;
    CHECK(vm.base[b] == 7);
    CHECK(vm.base[a + size - 1] == 9);
    CHECK(rl_vm_set(&vm, a, size, RL_VM_NONE, 0, RL_VM_DISCARD) == 0);
    CHECK(rl_vm_map_shm(&vm, a, size, &shm) == 0);
    CHECK(rl_vm_set(&vm, a, size, RL_VM_R, 1, RL_VM_KEEP) == 0);
    CHECK(vm.base[a] == 7);
    CHECK(rl_vm_set(&vm, a + 0x4000, 0x4000, RL_VM_RW, 1, RL_VM_KEEP) == 0);
    CHECK(rl_vm_set(&vm, 0x80000, 0x10000, RL_VM_RW, 3, RL_VM_FRESH) == 0);
    const uintptr_t before = (uintptr_t)vm.map_start;
    const SIZE_T len = vm.map_len;
    rl_shm_destroy(&shm);
    CHECK(vm.base[b] == 7);
    rl_vm_destroy(&vm);
    for (SIZE_T offset = 0; offset < len;) {
        MEMORY_BASIC_INFORMATION m;
        CHECK(VirtualQuery((void *)(before + offset), &m, sizeof m) == sizeof m);
        CHECK(m.State == MEM_FREE);
        offset += m.RegionSize;
    }
    puts("PASS Windows shared aliases, page discard/remap, and mixed-fragment teardown");
    return 0;
}

static int offset_aliases(void)
{
    rl_vm vm;
    rl_shm shm;
    const uint64_t a = 0x24000, b = 0x54000, page = 0x4000;
    CHECK(rl_vm_init(&vm, 25, page) == 0);
    CHECK(rl_shm_create(&shm, 3 * page) == 0);
    shm.host[page] = 7;
    shm.host[2 * page] = 9;
    CHECK(rl_vm_map_shm_range(&vm, a, 2 * page, &shm, page) == 0);
    CHECK(rl_vm_map_shm_range(&vm, b, page, &shm, 2 * page) == 0);
    CHECK(rl_vm_set(&vm, a, 2 * page, RL_VM_RW, 1, RL_VM_KEEP) == 0);
    CHECK(rl_vm_set(&vm, b, page, RL_VM_RW, 1, RL_VM_KEEP) == 0);
    CHECK(vm.base[a] == 7 && vm.base[a + page] == 9 && vm.base[b] == 9);
    vm.base[b + page - 1] = 11;
    CHECK(vm.base[a + 2 * page - 1] == 11);
    CHECK(shm.host[3 * page - 1] == 11 && shm.host[page - 1] == 0);
    CHECK(rl_vm_set(&vm, b, page, RL_VM_NONE, 0, RL_VM_DISCARD) == 0);
    CHECK(vm.base[a + 2 * page - 1] == 11);
    rl_shm_destroy(&shm);
    rl_vm_destroy(&vm);
    puts("PASS Windows nonzero shared offset, aliasing and discard");
    return 0;
}

static int rollback(void)
{
    rl_vm vm;
    rl_shm shm;
    CHECK(rl_vm_init(&vm, 25, 0x4000) == 0);
    CHECK(rl_vm_set(&vm, 0x20000, 0x10000, RL_VM_RW, 5, RL_VM_FRESH) == 0);
    vm.base[0x23fff] = 1;
    vm.base[0x24000] = 2;
    vm.base[0x2bfff] = 3;
    vm.base[0x2c000] = 4;
    CHECK(rl_vm_host_access(&vm, 0x24000, 0x4000, false) == 0);
    CHECK(rl_vm_set(&vm, 0x28000, 0x4000, RL_VM_R, 5, RL_VM_KEEP) == 0);
    uint64_t gen = vm.map_gen;
    CHECK(rl_shm_create(&shm, 0x8000) == 0);
    fail_at = 2;
    CHECK(rl_vm_map_shm(&vm, 0x24000, 0x8000, &shm) == -1);
    CHECK(vm.map_gen == gen);
    CHECK(map_calls == 2 && map_successes == 1);
    fail_at = 0;
    MEMORY_BASIC_INFORMATION m;
    CHECK(VirtualQuery(vm.base + 0x24000, &m, sizeof m) == sizeof m);
    CHECK(m.Protect == PAGE_NOACCESS && m.Type == MEM_PRIVATE);
    CHECK(VirtualQuery(vm.base + 0x28000, &m, sizeof m) == sizeof m);
    CHECK(m.Protect == PAGE_READONLY && m.Type == MEM_PRIVATE);
    CHECK(rl_vm_host_access(&vm, 0x24000, 0x4000, true) == 0);
    CHECK(vm.base[0x24000] == 2);
    CHECK(vm.base[0x2bfff] == 3);
    rl_shm_destroy(&shm);
    CHECK(rl_shm_create(&shm, 0x8000) == 0);
    CHECK(rl_vm_map_shm(&vm, 0x24000, 0x8000, &shm) == 0);
    CHECK(vm.map_gen > gen);
    CHECK(rl_vm_set(&vm, 0x24000, 0x8000, RL_VM_RW, 5, RL_VM_KEEP) == 0);
    vm.base[0x24000] = 9;
    CHECK(shm.host[0] == 9);
    CHECK(vm.base[0x23fff] == 1);
    CHECK(vm.base[0x2c000] == 4);
    rl_shm_destroy(&shm);
    rl_vm_destroy(&vm);
    puts("PASS Windows failed shared remap restores data and host protections; retry succeeds");
    return 0;
}

int main(int argc, char **argv)
{
    if (argc != 2)
        return 2;
    if (!strcmp(argv[1], "aliases"))
        return aliases();
    if (!strcmp(argv[1], "offset"))
        return offset_aliases();
    if (!strcmp(argv[1], "rollback"))
        return rollback();
    return 2;
}
