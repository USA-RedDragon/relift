#include <stdlib.h>
#include <string.h>

#include "win.h"

#include <windows.h>

typedef struct range {
    uint64_t lo, hi;

    uint64_t alloc;
    DWORD prot, initial;

    uint64_t changed;
    int image;
} range;

uint64_t rl_win_code_version;
static range *g_r;
static size_t g_n, g_cap;
static SRWLOCK g_lock = SRWLOCK_INIT;

#define PAGE 4096u
#define EXEC_PROT (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)

static int reserve(void)
{
    if (g_cap >= g_n + 2)
        return 1;
    size_t cap = g_cap ? g_cap * 2 : 16;
    range *r = realloc(g_r, cap * sizeof *r);
    if (!r)
        return 0;
    g_r = r;
    g_cap = cap;
    return 1;
}

static size_t lower(uint64_t a)
{
    size_t lo = 0, hi = g_n;
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        if (g_r[mid].hi <= a)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo;
}

static const range *lookup(uint64_t a)
{
    size_t i = lower(a);
    return i < g_n && g_r[i].lo <= a ? &g_r[i] : NULL;
}

static void set(uint64_t lo, uint64_t hi, DWORD prot, uint64_t alloc, DWORD initial)
{
    lo &= ~(uint64_t)(PAGE - 1);
    hi = (hi + PAGE - 1) & ~(uint64_t)(PAGE - 1);
    size_t i = lower(lo), j = i;
    while (j < g_n && g_r[j].lo < hi)
        j++;
    range parts[3];
    size_t n = 0;
    if (i < j && g_r[i].lo < lo) {
        parts[n] = g_r[i];
        parts[n++].hi = lo;
    }
    uint64_t changed = 0;
    if (rl_win_module_of(lo)) {
        uint64_t version = __atomic_add_fetch(&rl_win_code_version, 1, __ATOMIC_RELEASE);
        if (prot & (PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY))
            changed = version;
        for (size_t k = i; k < j; k++)
            if (g_r[k].changed > changed)
                changed = g_r[k].changed;
    }
    MEMORY_BASIC_INFORMATION info;
    int image = VirtualQuery((void *)lo, &info, sizeof info) && info.Type == MEM_IMAGE;
    parts[n++] = (range){ lo, hi, alloc, prot, initial, changed, image };
    if (i < j && g_r[j - 1].hi > hi) {
        parts[n] = g_r[j - 1];
        parts[n++].lo = hi;
    }
    memmove(g_r + i + n, g_r + j, (g_n - j) * sizeof *g_r);
    memcpy(g_r + i, parts, n * sizeof *g_r);
    g_n = g_n - (j - i) + n;
}

static DWORD host_prot(DWORD p)
{
    DWORD flags = p & ~0xffu;
    switch (p & 0xffu) {
    case PAGE_EXECUTE:
    case PAGE_EXECUTE_READ:
        return flags | PAGE_READONLY;
    case PAGE_EXECUTE_READWRITE:
        return flags | PAGE_READWRITE;
    case PAGE_EXECUTE_WRITECOPY:
        return flags | PAGE_WRITECOPY;
    default:

        return (p & EXEC_PROT) ? 0 : p;
    }
}

static void query(MEMORY_BASIC_INFORMATION *m)
{
    uint64_t a = (uintptr_t)m->BaseAddress, end = a + m->RegionSize;
    size_t i = lower(a);
    if (i < g_n && g_r[i].lo <= a) {
        m->AllocationProtect = g_r[i].initial;
        if (m->State == MEM_COMMIT)
            m->Protect = g_r[i].prot;
        while (i + 1 < g_n && g_r[i].hi == g_r[i + 1].lo && g_r[i].prot == g_r[i + 1].prot)
            i++;
        if (g_r[i].hi < end)
            end = g_r[i].hi;
    } else if (i < g_n && g_r[i].lo < end) {
        end = g_r[i].lo;
    }
    m->RegionSize = end - a;
}

typedef enum operation {
    NONE,
    ALLOC,
    PROTECT,
    FREE,
    QUERY,
    ALLOC_EX,
    PROTECT_EX,
    FREE_EX,
    QUERY_EX,
    NT_ALLOC,
    NT_ALLOC_EX,
    NT_PROTECT,
    NT_FREE,
    NT_QUERY,
    SECTION,
    SECTION2,
    NT_SECTION,
    VIEW,
    VIEW3,
    NT_VIEW,
    NT_VIEW_EX,
    UNMAP,
    UNMAP2,
    NT_UNMAP,
    NT_EXTEND,
    WRITE_LOCAL,
    FLUSH
} operation;

static const struct binding {
    const char *name;
    operation op;
} bindings[] = {
    { "VirtualAlloc", ALLOC },
    { "VirtualProtect", PROTECT },
    { "VirtualFree", FREE },
    { "VirtualQuery", QUERY },
    { "VirtualAllocEx", ALLOC_EX },
    { "VirtualAllocExNuma", ALLOC_EX },
    { "VirtualAlloc2", ALLOC_EX },
    { "VirtualAlloc2FromApp", ALLOC_EX },
    { "VirtualProtectEx", PROTECT_EX },
    { "VirtualFreeEx", FREE_EX },
    { "VirtualQueryEx", QUERY_EX },
    { "CreateFileMappingA", SECTION },
    { "CreateFileMappingW", SECTION },
    { "CreateFileMappingNumaA", SECTION },
    { "CreateFileMappingNumaW", SECTION },
    { "CreateFileMapping2", SECTION2 },
    { "MapViewOfFile", VIEW },
    { "MapViewOfFileEx", VIEW },
    { "MapViewOfFileExNuma", VIEW },
    { "MapViewOfFile2", VIEW3 },
    { "MapViewOfFile3", VIEW3 },
    { "MapViewOfFile3FromApp", VIEW3 },
    { "MapViewOfFileNuma2", VIEW3 },
    { "UnmapViewOfFile", UNMAP },
    { "UnmapViewOfFileEx", UNMAP },
    { "UnmapViewOfFile2", UNMAP2 },
    { "NtAllocateVirtualMemory", NT_ALLOC },
    { "NtAllocateVirtualMemoryEx", NT_ALLOC_EX },
    { "NtProtectVirtualMemory", NT_PROTECT },
    { "NtQueryVirtualMemory", NT_QUERY },
    { "NtFreeVirtualMemory", NT_FREE },
    { "NtExtendSection", NT_EXTEND },
    { "WriteProcessMemory", WRITE_LOCAL },
    { "FlushInstructionCache", FLUSH },
    { "NtCreateSection", NT_SECTION },
    { "NtCreateSectionEx", NT_SECTION },
    { "NtMapViewOfSection", NT_VIEW },
    { "NtMapViewOfSectionEx", NT_VIEW_EX },
    { "NtUnmapViewOfSection", NT_UNMAP },
    { "NtUnmapViewOfSectionEx", NT_UNMAP },
};

#define EXPORTS 256u
static struct {
    uint64_t addr;
    operation op;
} exports[EXPORTS];

static unsigned slot(uint64_t addr)
{
    return (unsigned)((addr * 0x9E3779B97F4A7C15ull) >> 56);
}

static void bind_export(HMODULE m, const char *name, operation op)
{
    uint64_t a = m ? (uintptr_t)GetProcAddress(m, name) : 0;
    if (!a)
        return;
    unsigned i = slot(a);
    while (exports[i].addr && exports[i].addr != a)
        i = (i + 1) % EXPORTS;
    exports[i].addr = a;
    exports[i].op = op;
}

typedef struct section_info {
    void *base;
    ULONG attributes;
    LARGE_INTEGER size;
} section_info;

typedef LONG(NTAPI *section_query)(HANDLE, ULONG, void *, SIZE_T, SIZE_T *);
static section_query query_section;

void rl_win_code_init(void)
{
    HMODULE nt = GetModuleHandleW(L"ntdll.dll"), k = GetModuleHandleW(L"kernel32.dll");
    HMODULE kb = GetModuleHandleW(L"kernelbase.dll");
    query_section = (section_query)(void *)GetProcAddress(nt, "NtQuerySection");
    _Static_assert(2 * ARRAYSIZE(bindings) < EXPORTS, "leave an empty slot for misses");
    for (size_t i = 0; i < ARRAYSIZE(bindings); i++) {
        const char *name = bindings[i].name;
        operation op = bindings[i].op;
        if (!strncmp(name, "Nt", 2)) {
            char zw[64] = "Zw";
            strcpy(zw + 2, name + 2);
            bind_export(nt, name, op);
            bind_export(nt, zw, op);
        } else {
            bind_export(k, name, op);
            bind_export(kb, name, op);
        }
    }
}

static void discard(uint64_t alloc, int release)
{
    size_t k = 0;
    for (size_t i = 0; i < g_n; i++) {
        if (g_r[i].alloc == alloc) {
            if (release)
                continue;
            g_r[i].prot = 0;
        }
        g_r[k++] = g_r[i];
    }
    g_n = k;
}

static DWORD view_prot(DWORD access)
{
    DWORD p = (access & FILE_MAP_WRITE) ? PAGE_READWRITE : (access & FILE_MAP_COPY) ? PAGE_WRITECOPY : PAGE_READONLY;
    return access & FILE_MAP_EXECUTE ? p << 4 : p;
}

static HANDLE image_data(HANDLE file)
{
    LARGE_INTEGER length;
    if (!GetFileSizeEx(file, &length) || length.QuadPart < (LONG)sizeof(IMAGE_DOS_HEADER))
        return NULL;
    HANDLE raw = CreateFileMappingW(file, NULL, PAGE_READONLY, 0, 0, NULL);
    if (!raw)
        return NULL;
    const BYTE *src = MapViewOfFile(raw, FILE_MAP_READ, 0, 0, (SIZE_T)length.QuadPart);
    CloseHandle(raw);
    if (!src)
        return NULL;
    HANDLE section = NULL;
    SIZE_T size = (SIZE_T)length.QuadPart;
    IMAGE_DOS_HEADER dos;
    memcpy(&dos, src, sizeof dos);
    SIZE_T offset = (DWORD)dos.e_lfanew;
    IMAGE_NT_HEADERS nt;
    if (dos.e_magic != IMAGE_DOS_SIGNATURE || offset > size || size - offset < sizeof nt)
        goto done;
    memcpy(&nt, src + offset, sizeof nt);
    DWORD bytes = nt.OptionalHeader.SizeOfImage, headers = nt.OptionalHeader.SizeOfHeaders;
    offset += offsetof(IMAGE_NT_HEADERS, OptionalHeader) + nt.FileHeader.SizeOfOptionalHeader;
    if (nt.Signature != IMAGE_NT_SIGNATURE || nt.OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC || !bytes ||
        !headers || headers > bytes || headers > size || offset > headers ||
        nt.FileHeader.NumberOfSections > (headers - offset) / sizeof(IMAGE_SECTION_HEADER))
        goto done;
    section = CreateFileMappingW(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0, bytes, NULL);
    if (!section)
        goto done;
    BYTE *dst = MapViewOfFile(section, FILE_MAP_WRITE, 0, 0, bytes);
    if (dst) {
        memcpy(dst, src, headers);
        for (unsigned i = 0; i < nt.FileHeader.NumberOfSections; i++) {
            IMAGE_SECTION_HEADER s;
            memcpy(&s, src + offset + i * sizeof s, sizeof s);
            if (!s.SizeOfRawData)
                continue;
            if (s.PointerToRawData > size || s.SizeOfRawData > size - s.PointerToRawData || s.VirtualAddress > bytes ||
                s.SizeOfRawData > bytes - s.VirtualAddress) {
                UnmapViewOfFile(dst);
                goto invalid;
            }
            memcpy(dst + s.VirtualAddress, src + s.PointerToRawData, s.SizeOfRawData);
        }
        UnmapViewOfFile(dst);
        goto done;
    }
invalid:
    CloseHandle(section);
    section = NULL;
done:
    UnmapViewOfFile(src);
    return section;
}

static const BYTE extend_token;

uint64_t rl_win_extend_token(void) { return (uintptr_t)&extend_token; }

static DWORD extend_unchanged(HANDLE section, uint64_t size)
{
    LARGE_INTEGER requested;
    section_info info;
    uint64_t fault;
    if (!query_section || query_section(section, 0, &info, sizeof info, NULL) < 0)
        return 0xc0000008u;
    if (rl_rtcode_mem_read(size, &requested, sizeof requested, &fault))
        return 0xc0000005u;
    if (requested.QuadPart != info.size.QuadPart)
        return 0xc00000bbu;
    return 0;
}

static int retire(uint64_t page, const MEMORY_BASIC_INFORMATION *m)
{
    if (!reserve())
        return 0;
    const range *r = lookup(page);
    DWORD prot = r ? r->prot : m->Protect;
    set(page, page + PAGE, prot, (uintptr_t)m->AllocationBase, r ? r->initial : m->AllocationProtect);
    g_r[lower(page)].changed = __atomic_load_n(&rl_win_code_version, __ATOMIC_ACQUIRE);
    return 1;
}

static int flush_guest(uint64_t addr, uint64_t size)
{
    if (!addr || !size)
        return 1;
    if (size > UINT64_MAX - addr)
        return 0;
    for (uint64_t p = addr & ~(uint64_t)(PAGE - 1); p < addr + size;) {
        MEMORY_BASIC_INFORMATION m;
        if (!VirtualQuery((void *)p, &m, sizeof m))
            return 0;
        if (rl_win_module_of(p)) {
            if (!retire(p, &m))
                return 0;
            p += PAGE;
        } else {
            p = (uintptr_t)m.BaseAddress + m.RegionSize;
        }
    }
    return 1;
}

static int write_guest(uint64_t dst, uint64_t src, SIZE_T size, uint64_t out)
{
    SIZE_T written = 0;
    uint64_t fault;
    if (size > UINT64_MAX - dst || size > UINT64_MAX - src)
        return 0;
    while (written < size) {
        uint64_t at = dst + written, page = at & ~(uint64_t)(PAGE - 1);
        SIZE_T n = PAGE - (at - page);
        if (n > size - written)
            n = size - written;
        MEMORY_BASIC_INFORMATION m;
        if (!VirtualQuery((void *)at, &m, sizeof m) || m.State != MEM_COMMIT ||
            (m.Protect & (EXEC_PROT | PAGE_GUARD | PAGE_NOACCESS)))
            break;
        DWORD old = 0;
        if (rl_win_module_of(page)) {
            if (!retire(page, &m))
                break;
            if ((m.Protect & PAGE_READONLY) && !VirtualProtect((void *)page, PAGE, PAGE_READWRITE, &old))
                break;
        }
        int failed = rl_rtcode_mem_write(at, (const void *)(uintptr_t)(src + written), n, &fault);
        DWORD ignored;
        if (old && !VirtualProtect((void *)page, PAGE, old, &ignored))
            return 0;
        if (failed)
            break;
        written += n;
    }
    if (out && rl_rtcode_mem_write(out, &written, sizeof written, &fault))
        return 0;
    return written == size;
}

int rl_win_code_call(rl_ctx *c, win_thread *w, uint32_t err)
{
    if (c->pc == rl_win_extend_token()) {
        c->r[0] = extend_unchanged((HANDLE)c->r[1], c->r[2]);
        SetLastError(err);
        return 1;
    }
    unsigned i = slot(c->pc);
    while (exports[i].addr && exports[i].addr != c->pc)
        i = (i + 1) % EXPORTS;
    operation op = exports[i].op;
    if (!op)
        return 0;
    uint64_t *stack = (void *)(uintptr_t)c->r[4];
    uint64_t *args[] = { &c->r[1],  &c->r[2],  &c->r[8],  &c->r[9],  stack + 5,
                         stack + 6, stack + 7, stack + 8, stack + 9, stack + 10 };
#define ARG(n) (*args[n])
    int nt =
        (op >= NT_ALLOC && op <= NT_QUERY) || op == NT_SECTION || op == NT_VIEW || op == NT_VIEW_EX || op == NT_UNMAP;
    uint64_t addr = ARG(0), size = ARG(1), *basep = NULL, *sizep = NULL, *change = NULL;
    DWORD type = 0, *previous = NULL;
    MEMORY_BASIC_INFORMATION *out = NULL;
    HANDLE process = GetCurrentProcess();
    switch (op) {
    case NT_EXTEND:

        SetLastError(err);
        rl_win_fwd(c, c->pc, w);
        return 1;
    case WRITE_LOCAL:
    case FLUSH:
        process = (HANDLE)ARG(0);
        if (process != GetCurrentProcess() && GetProcessId(process) != GetCurrentProcessId())
            return 0;
        AcquireSRWLockExclusive(&g_lock);
        if (op == WRITE_LOCAL)
            c->r[0] = write_guest(ARG(1), ARG(2), ARG(3), ARG(4));
        else
            c->r[0] = flush_guest(ARG(1), ARG(2)) && FlushInstructionCache(process, (void *)ARG(1), ARG(2));
        ReleaseSRWLockExclusive(&g_lock);
        SetLastError(c->r[0] ? err : ERROR_PARTIAL_COPY);
        return 1;
    case ALLOC_EX:
    case PROTECT_EX:
    case FREE_EX:
    case QUERY_EX:
        process = (HANDLE)ARG(0);
        addr = ARG(1);
        size = ARG(2);
        if (op == ALLOC_EX) {
            type = ARG(3);
            change = args[4];
        }
        if (op == PROTECT_EX) {
            previous = (DWORD *)ARG(4);
            change = args[3];
        }
        if (op == FREE_EX)
            type = ARG(3);
        if (op == QUERY_EX)
            out = (void *)ARG(2);
        break;
    case ALLOC:
        type = ARG(2);
        change = args[3];
        break;
    case PROTECT:
        previous = (DWORD *)ARG(3);
        change = args[2];
        break;
    case FREE:
        type = ARG(2);
        break;
    case QUERY:
        out = (void *)ARG(1);
        break;
    case NT_ALLOC:
    case NT_ALLOC_EX:
    case NT_PROTECT:
    case NT_FREE:
        process = (HANDLE)ARG(0);
        basep = (void *)ARG(1);
        sizep = (void *)ARG(op == NT_ALLOC ? 3 : 2);
        if (op == NT_PROTECT) {
            change = args[3];
            previous = (DWORD *)ARG(4);
        } else if (op == NT_FREE)
            type = ARG(3);
        else {
            type = ARG(op == NT_ALLOC ? 4 : 3);
            change = args[op == NT_ALLOC ? 5 : 4];
        }
        break;
    case NT_QUERY:
        process = (HANDLE)ARG(0);
        if ((DWORD)ARG(2) == 0 && ARG(4) >= sizeof *out)
            out = (void *)ARG(3);
        break;
    case SECTION:
        change = args[2];
        break;
    case SECTION2:
        change = args[3];
        break;
    case NT_SECTION:
        change = args[4];
        break;
    case VIEW:
        change = args[1];
        break;
    case VIEW3:
        process = (HANDLE)ARG(1);
        change = args[6];
        break;
    case NT_VIEW:
    case NT_VIEW_EX:
        process = (HANDLE)ARG(1);
        basep = (void *)ARG(2);
        change = args[op == NT_VIEW ? 9 : 6];
        break;
    case UNMAP2:
    case NT_UNMAP:
        process = (HANDLE)ARG(0);
        addr = ARG(1);
        break;
    case UNMAP:
        break;
    default:
        return 0;
    }
    if ((op == SECTION && (ARG(2) & SEC_IMAGE)) || (op == SECTION2 && (ARG(4) & SEC_IMAGE)) ||
        (op == NT_SECTION && (ARG(5) & SEC_IMAGE))) {
        HANDLE file = (HANDLE)ARG(nt ? 6 : 0);
        int named = op == SECTION ? ARG(5) != 0 : op == SECTION2 ? ARG(6) != 0 : ARG(2) != 0;
        HANDLE section = named ? NULL : image_data(file);
        if (nt) {
            uint64_t fault;
            if (section && rl_rtcode_mem_write(ARG(0), &section, sizeof section, &fault) != 0) {
                CloseHandle(section);
                section = NULL;
            }
            c->r[0] = section ? 0 : 0xc000007bu;
        } else {
            c->r[0] = (uintptr_t)section;
        }
        SetLastError(nt || section ? err : ERROR_BAD_EXE_FORMAT);
        return 1;
    }

    if (op == VIEW || op == VIEW3 || op == NT_VIEW || op == NT_VIEW_EX) {
        section_info info;
        if (!query_section || query_section((HANDLE)ARG(0), 0, &info, sizeof info, NULL) < 0 ||
            (info.attributes & SEC_IMAGE)) {
            c->r[0] = nt ? 0xc0000022u : 0;
            SetLastError(nt ? err : ERROR_ACCESS_DENIED);
            return 1;
        }
    }
#undef ARG
    uint64_t original = change ? *change : 0;
    DWORD prot = op == VIEW ? view_prot(original) : (DWORD)original;
    int local = !process || process == GetCurrentProcess() || GetProcessId(process) == GetCurrentProcessId();
    AcquireSRWLockExclusive(&g_lock);
    if (!reserve()) {
        ReleaseSRWLockExclusive(&g_lock);
        c->r[0] = nt ? 0xc0000017u : 0;
        SetLastError(nt ? err : ERROR_NOT_ENOUGH_MEMORY);
        return 1;
    }
    if (change) {
        if (op == VIEW) {
            *change = original & ~FILE_MAP_EXECUTE;
            if (!(*change & (FILE_MAP_READ | FILE_MAP_WRITE | FILE_MAP_COPY)) && (original & FILE_MAP_EXECUTE))
                *change |= FILE_MAP_READ;
        } else {
            *change = host_prot(prot);
        }
    }
    const range *prior = lookup(addr);
    uint64_t released = prior ? prior->alloc : addr;
    SetLastError(err);
    rl_win_fwd(c, c->pc, w);
    err = GetLastError();
    if (change)
        *change = original;
    uint64_t result = c->r[0];
    if (local && (nt ? (LONG)result >= 0 : result != 0)) {

        if (previous || op == VIEW || op == VIEW3 || op == NT_VIEW || op == NT_VIEW_EX || op == UNMAP || op == UNMAP2 ||
            op == NT_UNMAP)
            rl_win_mapping_changed();
        if (basep)
            addr = *basep;
        if (sizep)
            size = *sizep;
        if (op == ALLOC || op == ALLOC_EX) {
            size += addr ? addr - result : 0;
            addr = result;
        }
        if (op == VIEW || op == VIEW3)
            addr = result;
        const range *r = lookup(addr);
        MEMORY_BASIC_INFORMATION m = { 0 };
        if (out && (nt || result >= sizeof *out)) {
            query(out);
        } else if (op == UNMAP || op == UNMAP2 || op == NT_UNMAP) {
            discard(released, 1);
        } else if (op == FREE || op == FREE_EX || op == NT_FREE) {
            if ((type & MEM_RELEASE) || !size)
                discard(r ? r->alloc : addr, type & MEM_RELEASE);
            else if (r)
                set(addr, addr + size, 0, r->alloc, r->initial);
        } else if (op == VIEW || op == VIEW3 || op == NT_VIEW || op == NT_VIEW_EX) {
            if (VirtualQuery((void *)addr, &m, sizeof m) && m.Type != MEM_IMAGE)
                set(addr, addr + m.RegionSize, prot, (uintptr_t)m.AllocationBase, prot);
        } else if (previous || (type & (MEM_COMMIT | MEM_RESERVE))) {
            VirtualQuery((void *)addr, &m, sizeof m);
            DWORD initial = (type & MEM_RESERVE) || (!previous && !r) ? prot : r ? r->initial : m.AllocationProtect;
            if (previous && r)
                *previous = r->prot;
            set(addr, addr + size, previous || (type & MEM_COMMIT) ? prot : 0, (uintptr_t)m.AllocationBase, initial);
        }
    }
    ReleaseSRWLockExclusive(&g_lock);
    SetLastError(err);
    return 1;
}

int rl_win_pristine(uint64_t lo, uint64_t hi)
{
    int ok = 1;
    AcquireSRWLockShared(&g_lock);
    for (size_t i = lower(lo); i < g_n && g_r[i].lo < hi; i++) {
        if (!(g_r[i].prot & EXEC_PROT) || g_r[i].changed || (g_r[i].prot & PAGE_GUARD)) {
            ok = 0;
            break;
        }
    }
    ReleaseSRWLockShared(&g_lock);
    return ok;
}

int rl_win_code_has(uint64_t a)
{
    AcquireSRWLockShared(&g_lock);
    const range *r = lookup(a);
    int in = r && (r->prot & EXEC_PROT) && !(r->prot & PAGE_GUARD) && !r->image;
    ReleaseSRWLockShared(&g_lock);
    return in;
}

uint64_t rl_win_code_pages(void)
{
    AcquireSRWLockShared(&g_lock);
    uint64_t n = 0;
    for (size_t i = 0; i < g_n; i++)
        if ((g_r[i].prot & EXEC_PROT) && !g_r[i].image)
            n += (g_r[i].hi - g_r[i].lo) / PAGE;
    ReleaseSRWLockShared(&g_lock);
    return n;
}
