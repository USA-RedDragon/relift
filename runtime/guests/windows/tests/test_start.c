#include "win.h"
#include "crash.h"
#include <relift/finish.h>
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <windows.h>

static jmp_buf failed;
static int reject_stack, reject_index, reject_handler, reject_tls, reject_cleanup;
static size_t index_size;

static int stop_child;
static _Noreturn void intercept_exit(uint32_t code)
{
    if (stop_child)
        rl_finish_exit(code);
    longjmp(failed, (int)code);
}
static void *test_alloc(void *at, SIZE_T size, DWORD type, DWORD prot)
{
    if (reject_stack) {
        reject_stack = 0;
        return NULL;
    }
    return VirtualAlloc(at, size, type, prot);
}

static void *test_calloc(size_t n, size_t size)
{
    if (reject_index && size == index_size) {
        reject_index = 0;
        return NULL;
    }
    return calloc(n, size);
}

static int test_calls_init(void)
{
    if (reject_handler) {
        reject_handler = 0;
        return -1;
    }
    return rl_win_calls_init();
}

static BOOL test_tls(DWORD idx, LPVOID data)
{
    if (reject_tls && data) {
        reject_tls = 0;
        return FALSE;
    }
    return TlsSetValue(idx, data);
}

static BOOL test_cleanup(DWORD idx, LPVOID data)
{
    if (reject_cleanup && data) {
        reject_cleanup = 0;
        return FALSE;
    }
    return FlsSetValue(idx, data);
}

#define FlsSetValue test_cleanup
#define VirtualAlloc test_alloc
#define calloc test_calloc
#define TlsSetValue test_tls
#define rl_finish_exit intercept_exit
#define rl_win_calls_init test_calls_init
#include "../start.c"
#undef rl_win_calls_init
#undef rl_finish_exit
#undef TlsSetValue
#undef calloc
#undef VirtualAlloc
#undef FlsSetValue

#ifndef RL_TEST_RTCODE
static int profile_dumps;
void rl_rtcode_profile_dump(void) { ++profile_dumps; }

static uint32_t test_run(rl_ctx *c, uint8_t *mem, uint64_t pc, uint64_t *at)
{
    uint32_t gen;
    uint64_t fault;
    BYTE data[6];
    if (mem || rl_rtcode_page(pc, &gen) != (RL_CW_RUN | RL_RTCODE_CHECKED) ||
        rl_rtcode_mem_read(pc, data, sizeof data, &fault) || data[0] != 0xb8 || data[5] != 0xc3)
        abort();
    c->r[0] = data[1];
    *at = *(uint64_t *)c->r[4];
    c->r[4] += 8;
    return 0;
}

void rl_rtcode_program(void) { rl_rtcode_set_engine(test_run, NULL); }
#endif

const rl_win_cb rl_win_cbs[] = {{0}};
const rl_win_func rl_win_funcs[] = {{0}};
const uint32_t rl_win_func_count = 0;

static int attempt(rl_win_desc *d)
{
    int code = setjmp(failed);
    if (code)
        return code;
    return rl_win_attach(d) ? 0 : 1;
}

#define EXPECT(x) do { if (!(x)) { fprintf(stderr, "line %d: %s failed\n", __LINE__, #x); return 1; } } while (0)

static rl_win_desc *load_fixture(const char *path)
{
    HMODULE module = LoadLibraryA(path);
    if (!module)
        return NULL;
    rl_win_desc *d = (rl_win_desc *)(void *)GetProcAddress(module, "description");
    DWORD previous;
    DWORD *slot = (DWORD *)((uint8_t *)module + RL_WIN_DESC_RVA_AT);
    if (!d || !VirtualProtect(slot, sizeof *slot, PAGE_READWRITE, &previous))
        return NULL;
    *slot = (DWORD)((uintptr_t)d - (uintptr_t)module);
    if (!VirtualProtect(slot, sizeof *slot, previous, &previous))
        return NULL;
    d->base = (uintptr_t)module;
    rl_unit *u = (rl_unit *)d->units[0];
    ((rl_fn_entry *)u->fns)->guest_addr = d->base;
    ((rl_fn_info *)u->maps[0]->fns)->guest_addr = d->base;
    return d;
}

static DWORD WINAPI enter(void *out)
{
    win_thread *w = rl_win_attach(&rl_win_runtime_desc);
    EXPECT(w && w == rl_win_self() && w == rl_win_attach(&rl_win_runtime_desc));
    *(void **)out = w->side;
    return 0;
}

static int invoke(rl_ctx *c, uint64_t target, uint64_t fifth)
{
    _Alignas(16) static uint64_t storage[16384];
    uint64_t *stack = &storage[16001];
    stack[0] = 123;
    stack[5] = fifth;
    c->pc = target;
    c->r[4] = (uintptr_t)stack;
    rl_fn fn = rl_win_miss(c, target);
    EXPECT(fn && fn(c, NULL) == stack[0]);
    return 0;
}

static int check_cached_target(rl_ctx *c)
{
    HMODULE module = LoadLibraryA("version.dll");
    EXPECT(module && rl_win_load_gen() != UINT32_MAX);
    uintptr_t target = (uintptr_t)GetProcAddress(module, "GetFileVersionInfoSizeW");
    rl_fn fn = rl_win_miss(c, target);
    EXPECT(target && fn && rl_win_miss(c, target) == fn);
    DWORD old, ignored;
    EXPECT(VirtualProtect((void *)target, 1, PAGE_READONLY, &old));
    rl_fn revoked = rl_win_miss(c, target);
    EXPECT(VirtualProtect((void *)target, 1, old, &ignored));
    EXPECT(fn != rl_win_unlifted && revoked == rl_win_unlifted && rl_win_miss(c, target) == fn);
    EXPECT(FreeLibrary(module));
    return 0;
}

static int check_stub(rl_ctx *c)
{
    uintptr_t stub = (uintptr_t)rl_win_slab_stubs;
    rl_win_slab_targets[0] = 1;
    DWORD old, ignored;
    c->pc = 0;
    EXPECT(VirtualProtect((void *)stub, 1, PAGE_READONLY, &old));
    rl_fn revoked = rl_win_miss(c, stub);
    EXPECT(VirtualProtect((void *)stub, 1, old, &ignored));
    rl_win_slab_targets[0] = 0;
    EXPECT(revoked == rl_win_unlifted && !c->pc);
    return 0;
}

static int check_memory(rl_ctx *c)
{
    c->r[1] = 0;
    c->r[2] = 4096;
    c->r[8] = MEM_RESERVE | MEM_COMMIT;
    c->r[9] = PAGE_EXECUTE_READWRITE;
    EXPECT(!invoke(c, (uintptr_t)VirtualAlloc, 0));
    uintptr_t p = c->r[0];
    MEMORY_BASIC_INFORMATION info;
    EXPECT(p && VirtualQuery((void *)p, &info, sizeof info));
    EXPECT(info.Protect == PAGE_READWRITE && rl_win_code_has(p));
    c->r[1] = p;
    c->r[2] = (uintptr_t)&info;
    c->r[8] = sizeof info;
    EXPECT(!invoke(c, (uintptr_t)VirtualQuery, 0));
    EXPECT(c->r[0] && info.Protect == PAGE_EXECUTE_READWRITE);
    BYTE code[] = {0xb8, 42, 0, 0, 0, 0xc3};
    memcpy((void *)p, code, sizeof code);
    c->entry_set = 1;
    c->entry_ra = 123;
    uint64_t runs = rl_rtcode_entries();
    EXPECT(!invoke(c, p, 0) && c->r[0] == 42 && rl_rtcode_entries() == runs + 1);
    *(BYTE *)(p + 1) = 24;
    EXPECT(!invoke(c, p, 0) && c->r[0] == 24 && rl_rtcode_entries() == runs + 2);
    c->entry_set = 0;
    DWORD old;
    c->r[1] = p;
    c->r[2] = 4096;
    c->r[8] = PAGE_EXECUTE_READ;
    c->r[9] = (uintptr_t)&old;
    EXPECT(!invoke(c, (uintptr_t)VirtualProtect, 0));
    EXPECT(c->r[0] && old == PAGE_EXECUTE_READWRITE);
    EXPECT(VirtualQuery((void *)p, &info, sizeof info) && info.Protect == PAGE_READONLY);
    c->r[1] = p;
    c->r[2] = 0;
    c->r[8] = MEM_RELEASE;
    EXPECT(!invoke(c, (uintptr_t)VirtualFree, 0));
    EXPECT(c->r[0] && !rl_win_code_has(p));
    return 0;
}

static uint64_t reject_entry(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    return c->pc;
}

#define rl_win_unlifted reject_entry
static uint64_t guarded(rl_ctx *c, uint8_t *mem)
{
    RL_ENTRY_GUARD(c->pc, c->pc, c->pc + 1);
    return 0;
}
#undef rl_win_unlifted

static int check_text(rl_ctx *c, uint64_t addr, int write)
{
    c->pc = addr;
    EXPECT(!guarded(c, NULL));
    c->r[1] = (uintptr_t)GetCurrentProcess();
    c->r[2] = addr;
    if (write) {
        BYTE b = 42;
        SIZE_T written = 0;
        c->r[8] = (uintptr_t)&b;
        c->r[9] = 1;
        EXPECT(!invoke(c, (uintptr_t)WriteProcessMemory, (uintptr_t)&written));
        EXPECT(c->r[0] && written == 1 && *(BYTE *)addr == b);
    } else {
        c->r[8] = 1;
        EXPECT(!invoke(c, (uintptr_t)FlushInstructionCache, 0) && c->r[0]);
    }
    c->pc = addr;
    EXPECT(guarded(c, NULL) == addr);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc == 2 && !strcmp(argv[1], "--stop")) {
        stop_child = 1;
        fail("test startup failure");
    }
    rl_win_desc *d = load_fixture("first.dll"), *dll = load_fixture("second.dll");
    EXPECT(d && dll && dll->base > d->base && dll->base - d->base <= 0x1000000);
    uint64_t pc = d->base;
    d->program_lo = dll->program_lo = pc;
    d->program_hi = dll->program_hi = dll->base + dll->size;
    rl_fn stub = d->units[0]->fns[0].fn;
    rl_fn_hit hit;
    index_size = sizeof(by_base);
    int *faults[] = {&reject_stack, &reject_index, &reject_tls, &reject_cleanup, &reject_handler};
    for (unsigned i = 0; i < sizeof faults / sizeof *faults; i++) {
        *faults[i] = 1;
        EXPECT(attempt(d) == 70 && !*faults[i]);
        EXPECT(!rl_dispatch_image() && !rl_dispatch_find(pc) && !rl_fn_find_guest(pc, &hit));
        EXPECT(rl_dispatch_set(pc + 4, stub) == -1);
        EXPECT(!d->registered && !rl_win_module_of(pc) && !g_started && !rl_win_self());
        EXPECT(g_cleanup == FLS_OUT_OF_INDEXES);
    }
    EXPECT(attempt(d) == 0);
    EXPECT(d->registered && rl_win_module_of(pc) == d && rl_win_self());
    EXPECT(rl_dispatch_find(pc) == stub && rl_dispatch_image()[0] == 7 && rl_fn_find_guest(pc, &hit));
    reject_index = 1;
    EXPECT(attempt(dll) == 70 && !reject_index);
    EXPECT(!dll->registered && !rl_win_module_of(dll->base) && !rl_dispatch_find(dll->base));
    EXPECT(rl_dispatch_find(pc) == stub && rl_win_module_of(pc) == d);
    EXPECT(attempt(dll) == 0 && rl_win_module_of(dll->base) == dll);
    EXPECT(rl_dispatch_find(dll->base) == dll->units[0]->fns[0].fn &&
           rl_win_self()->c->disp_table[dll->base - pc] == dll->units[0]->fns[0].fn);
    HMODULE second = (HMODULE)dll->base;
    EXPECT(FreeLibrary(second) && GetModuleHandleA("second.dll") == second);
    void *side = NULL;
    HANDLE worker = CreateThread(NULL, 0, enter, &side, 0, NULL);
    EXPECT(worker && WaitForSingleObject(worker, 10000) == WAIT_OBJECT_0);
    CloseHandle(worker);
    MEMORY_BASIC_INFORMATION info;
    EXPECT(side && VirtualQuery(side, &info, sizeof info) && info.State == MEM_FREE);
    rl_ctx *c = rl_win_self()->c;
    int errors = check_cached_target(c);
    errors += check_stub(c);
    errors += check_memory(c);
    errors += check_text(c, d->base + 0x300, 0);
    errors += check_text(c, dll->base + 0x300, 1);
    EXPECT(!errors);
#ifndef RL_TEST_RTCODE
    EXPECT(_putenv("RELIFT_STATS=0") == 0);
    stats();
    stats();
    EXPECT(profile_dumps == 1);
#endif
    puts("Windows bridge: retries, pin, exit, cached target, stub, NX, checked trace, flush and write passed");
    return 0;
}