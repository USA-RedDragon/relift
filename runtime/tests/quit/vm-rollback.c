#include "core.h"
#include <relift/finish.h>
#include <windows.h>
#include <assert.h>
#include <stdio.h>
#include <string.h>

static enum { RELEASE, UNMAP, RECOMMIT, RESTORE, RECOVER } failure;
static uint8_t page[4096];
static rl_vm vm;
static unsigned changes, errors, sinks;
static enum { PRIVATE, PLACEHOLDER, MAPPED } backing = PRIVATE;
static DWORD protection = PAGE_NOACCESS;

static SIZE_T WINAPI query(LPCVOID p, PMEMORY_BASIC_INFORMATION m, SIZE_T n)
{
    assert(p == page && n == sizeof *m);
    *m = (MEMORY_BASIC_INFORMATION){ .AllocationBase = page, .RegionSize = sizeof page,
                                    .State = backing == PLACEHOLDER ? MEM_RESERVE : MEM_COMMIT,
                                    .Type = backing == MAPPED ? MEM_MAPPED : MEM_PRIVATE,
                                    .Protect = protection };
    return sizeof *m;
}

static BOOL WINAPI protect(LPVOID p, SIZE_T n, DWORD prot, PDWORD old)
{
    assert(p == page && n == sizeof page);
    if (backing == PLACEHOLDER || (prot == PAGE_NOACCESS && failure != RECOVER))
        return FALSE;
    *old = protection;
    protection = prot;
    return TRUE;
}

static BOOL WINAPI release(LPVOID p, SIZE_T n, DWORD flags)
{
    assert(p == page && n == sizeof page && backing == PRIVATE);
    assert(flags == (MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER));
    if (failure == RELEASE)
        return FALSE;
    backing = PLACEHOLDER;
    memset(page, 0, sizeof page);
    return TRUE;
}

static void *WINAPI commit(HANDLE proc, void *p, SIZE_T n, ULONG flags, ULONG prot, void *extra, ULONG count)
{
    assert(p == page && n == sizeof page && backing == PLACEHOLDER);
    assert(flags == (MEM_RESERVE | MEM_COMMIT | MEM_REPLACE_PLACEHOLDER) && prot == PAGE_READWRITE);
    if (failure == RECOMMIT)
        return NULL;
    backing = PRIVATE;
    protection = prot;
    return p;
}

static void *WINAPI map(HANDLE s, HANDLE proc, void *p, ULONG64 off, SIZE_T n, ULONG flags, ULONG prot, void *extra,
                       ULONG count)
{
    assert(p == page && n == sizeof page && backing == PLACEHOLDER);
    if (failure != UNMAP)
        return NULL;
    backing = MAPPED;
    protection = prot;
    return p;
}

static BOOL WINAPI unmap(HANDLE proc, void *p, ULONG flags)
{
    assert(backing == MAPPED && p == page && flags == MEM_PRESERVE_PLACEHOLDER);
    return FALSE;
}

#define VirtualQuery query
#define VirtualProtect protect
#define VirtualFree release
#include "vm.c"

void rl_dirty_mark_vm(const rl_vm *v, uint64_t addr, uint64_t size) { assert(false); }
void rl_log(int level, const char *tag, const char *fmt, ...)
{
    assert(level == RL_LOG_ERROR && strcmp(tag, "vm") == 0);
    assert(strstr(fmt, "cannot restore guest mapping") && ++errors == 1);
    fputs("error ", stdout);
}

static void begin(uint64_t addr, uint64_t size, int content) { assert(++changes == 1); }
static void end(void) { assert(++changes == 2); }
static void sink(void)
{
    assert(changes == 2 && errors == 1 && ++sinks == 1);
    assert(pthread_mutex_trylock(&vm.lock) == 0);
    pthread_mutex_unlock(&vm.lock);
    switch (failure) {
    case RELEASE: assert(backing == PRIVATE && protection == PAGE_READONLY && page[0] == 42); break;
    case UNMAP: assert(backing == MAPPED && page[0] == 0); break;
    case RECOMMIT: assert(backing == PLACEHOLDER && page[0] == 0); break;
    case RESTORE: assert(backing == PRIVATE && protection == PAGE_READWRITE && page[0] == 42); break;
    case RECOVER: assert(false); break;
    }
    fputs("sink", stdout);
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    failure = atoi(argv[1]);
    vm_alloc2 = commit;
    vm_map3 = map;
    vm_unmap2 = unmap;
    page[0] = 42;
    vm.base = page;
    vm.size = vm.host_page = sizeof page;
    const rl_vm_change_hook hook = { begin, end };
    vm.change_hook = &hook;
    assert(!pthread_mutex_init(&vm.lock, NULL));
    assert(rl_at_runtime_finish(sink));
    rl_shm shm = { .size = sizeof page, .handle = (void *)1 };
    int rc = rl_vm_map_shm(&vm, 0, sizeof page, &shm);
    assert(failure == RECOVER && rc == -1 && changes == 2 && errors == 0 && sinks == 0);
    assert(backing == PRIVATE && protection == PAGE_NOACCESS && page[0] == 42);
    pthread_mutex_destroy(&vm.lock);
    return 0;
}
