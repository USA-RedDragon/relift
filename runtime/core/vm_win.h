#pragma once

#include <windows.h>

typedef void *(WINAPI *vm_alloc2_fn)(HANDLE, void *, SIZE_T, ULONG, ULONG, void *, ULONG);
typedef void *(WINAPI *vm_map3_fn)(HANDLE, HANDLE, void *, ULONG64, SIZE_T, ULONG, ULONG, void *, ULONG);
typedef BOOL (WINAPI *vm_unmap2_fn)(HANDLE, void *, ULONG);
static vm_alloc2_fn vm_alloc2;
static vm_map3_fn vm_map3;
static vm_unmap2_fn vm_unmap2;
static pthread_once_t vm_win_once = PTHREAD_ONCE_INIT;

static void vm_win_load(void)
{
    HMODULE lib = GetModuleHandleW(L"kernelbase.dll");
    if (!lib)
        return;
    vm_alloc2 = (vm_alloc2_fn)(uintptr_t)GetProcAddress(lib, "VirtualAlloc2");
    vm_map3 = (vm_map3_fn)(uintptr_t)GetProcAddress(lib, "MapViewOfFile3");
    vm_unmap2 = (vm_unmap2_fn)(uintptr_t)GetProcAddress(lib, "UnmapViewOfFile2");
}

static void *win_reserve(void *p, uint64_t len)
{
    pthread_once(&vm_win_once, vm_win_load);
    if (!vm_alloc2 || !vm_map3 || !vm_unmap2)
        return NULL;
    return vm_alloc2(GetCurrentProcess(), p, len, MEM_RESERVE | MEM_RESERVE_PLACEHOLDER, PAGE_NOACCESS, NULL, 0);
}

static void *os_reserve(uint64_t len)
{
    return win_reserve(NULL, len);
}

#if defined(RL_NATIVE_EXEC)
static void *os_reserve_at(void *p, uint64_t len)
{
    return win_reserve(p, len);
}
#else
static void *os_reserve_at(void *p, uint64_t len)
{
    (void)p;
    (void)len;
    return NULL;
}
#endif

static bool isolate_placeholder(void *p, SIZE_T size, const MEMORY_BASIC_INFORMATION *m)
{
    return (p == m->AllocationBase && size == m->RegionSize) ||
           VirtualFree(p, size, MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER);
}

static bool replace_private(void *p, SIZE_T len, DWORD prot)
{
    return vm_alloc2(GetCurrentProcess(), p, len, MEM_RESERVE | MEM_COMMIT | MEM_REPLACE_PLACEHOLDER,
                     prot, NULL, 0) != NULL;
}

static int os_protect(void *p, uint64_t len, int prot, uint64_t granule)
{
    DWORD win_prot = prot & PROT_WRITE ? PAGE_READWRITE : prot & PROT_READ ? PAGE_READONLY : PAGE_NOACCESS;
    DWORD old;
    if (!len || VirtualProtect(p, len, win_prot, &old))
        return 0;
    while (len) {
        MEMORY_BASIC_INFORMATION m;
        if (!VirtualQuery(p, &m, sizeof m) || m.State == MEM_FREE)
            return -1;
        SIZE_T n = len < m.RegionSize ? len : m.RegionSize;
        if (m.State == MEM_RESERVE) {
            if (win_prot != PAGE_NOACCESS) {
                if (granule && n > granule)
                    n = granule;
                if (!isolate_placeholder(p, n, &m) || !replace_private(p, n, win_prot))
                    return -1;
            }
        } else if (!VirtualProtect(p, n, win_prot, &old)) {
            return -1;
        }
        p = (uint8_t *)p + n;
        len -= n;
    }
    return 0;
}

static int os_decommit(void *p, uint64_t len)
{
    while (len) {
        MEMORY_BASIC_INFORMATION m;
        if (!VirtualQuery(p, &m, sizeof m) || m.State == MEM_FREE)
            return -1;
        SIZE_T n = len < m.RegionSize ? len : m.RegionSize;
        if (m.State == MEM_COMMIT) {
            if (p != m.AllocationBase || n != m.RegionSize)
                return -1;
            if (m.Type == MEM_MAPPED) {
                if (!vm_unmap2(GetCurrentProcess(), p, MEM_PRESERVE_PLACEHOLDER))
                    return -1;
            } else if (!VirtualFree(p, n, MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER)) {
                return -1;
            }
        }
        p = (uint8_t *)p + n;
        len -= n;
    }
    return 0;
}

static void os_release(void *p, uint64_t len)
{
    while (len) {
        MEMORY_BASIC_INFORMATION m;
        if (!VirtualQuery(p, &m, sizeof m) || m.AllocationBase != p)
            return;
        bool mapped = m.Type == MEM_MAPPED;
        SIZE_T n = m.RegionSize;
        while (n < len && VirtualQuery((uint8_t *)p + n, &m, sizeof m) && m.AllocationBase == p)
            n += m.RegionSize;
        if (!(mapped ? UnmapViewOfFile(p) : VirtualFree(p, 0, MEM_RELEASE)))
            return;
        if (n >= len)
            return;
        p = (uint8_t *)p + n;
        len -= n;
    }
}

typedef struct vm_private_page {
    struct vm_private_page *next;
    uint8_t *addr;
    DWORD protect;
    uint8_t bytes[];
} vm_private_page;

enum { VM_SHM_MAP_FAILED = -1, VM_SHM_ROLLBACK_FAILED = -2 };

static int os_map_section(rl_vm *vm, uint64_t addr, uint64_t size, HANDLE section, uint64_t base, DWORD view_prot)
{
    uint8_t *start = vm->base + addr;
    SIZE_T page = vm->host_page;
    vm_private_page *saved = NULL;
    uint64_t mapped = 0;
    int rc = VM_SHM_MAP_FAILED;
    while (mapped < size) {
        uint8_t *p = start + mapped;
        MEMORY_BASIC_INFORMATION m;
        DWORD old;
        if (!VirtualQuery(p, &m, sizeof m) || m.RegionSize < page)
            goto finish;
        if (m.State == MEM_COMMIT && m.Type == MEM_PRIVATE) {
            if (p != m.AllocationBase || m.RegionSize != page)
                goto finish;
            vm_private_page *copy = malloc(sizeof *copy + page);
            if (!copy)
                goto finish;
            if (m.Protect == PAGE_NOACCESS && !VirtualProtect(p, page, PAGE_READONLY, &old)) {
                free(copy);
                goto finish;
            }
            memcpy(copy->bytes, p, page);
            if (!VirtualFree(p, page, MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER)) {
                if (m.Protect == PAGE_NOACCESS && !VirtualProtect(p, page, m.Protect, &old))
                    rc = VM_SHM_ROLLBACK_FAILED;
                free(copy);
                goto finish;
            }
            copy->addr = p;
            copy->protect = m.Protect;
            copy->next = saved;
            saved = copy;
        } else if (m.State != MEM_RESERVE || !isolate_placeholder(p, page, &m)) {
            goto finish;
        }
        if (!vm_map3(section, GetCurrentProcess(), p, base + mapped, page, MEM_REPLACE_PLACEHOLDER,
                     view_prot, NULL, 0))
            goto finish;
        mapped += page;
        if (!VirtualProtect(p, page, PAGE_NOACCESS, &old))
            goto finish;
    }
    rc = 0;
finish:
    if (rc && os_decommit(start, mapped))
        rc = VM_SHM_ROLLBACK_FAILED;
    while (saved) {
        vm_private_page *copy = saved;
        saved = copy->next;
        if (rc == VM_SHM_MAP_FAILED) {
            DWORD old;
            if (!replace_private(copy->addr, page, PAGE_READWRITE)) {
                rc = VM_SHM_ROLLBACK_FAILED;
            } else {
                memcpy(copy->addr, copy->bytes, page);
                if (!VirtualProtect(copy->addr, page, copy->protect, &old))
                    rc = VM_SHM_ROLLBACK_FAILED;
            }
        }
        free(copy);
    }
    return rc;
}

static int os_map_shm(rl_vm *vm, uint64_t addr, uint64_t size, const rl_shm *s, uint64_t off)
{
    return os_map_section(vm, addr, size, (HANDLE)s->handle, off, PAGE_READWRITE);
}

static int os_map_file(rl_vm *vm, uint64_t addr, uint64_t size, int fd, uint64_t off, bool shared)
{
    HANDLE file = (HANDLE)_get_osfhandle(fd);
    if (file == INVALID_HANDLE_VALUE)
        return -1;
    DWORD create = shared ? PAGE_READWRITE : PAGE_WRITECOPY;
    DWORD view = shared ? PAGE_READWRITE : PAGE_WRITECOPY;
    HANDLE section = CreateFileMappingW(file, NULL, create, 0, 0, NULL);
    if (!section) {
        create = PAGE_READONLY;
        view = PAGE_READONLY;
        section = CreateFileMappingW(file, NULL, create, 0, 0, NULL);
    }
    if (!section)
        return -1;
    int rc = os_map_section(vm, addr, size, section, off, view);
    CloseHandle(section);
    return rc;
}
