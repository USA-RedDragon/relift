#include <stdio.h>
#include <string.h>
#include <windows.h>

typedef int (*fn)(void);

static const unsigned int ret_const[] = { 0x52800000, 0xd65f03c0 };

static void put(unsigned char *at, int value)
{
    unsigned int words[2] = { ret_const[0] | (unsigned)value << 5, ret_const[1] };
    memcpy(at, words, sizeof words);
}

int main(void)
{
    unsigned char *p = VirtualAlloc(NULL, 3 * 4096, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!p)
        return 1;
    put(p, 7);
    put(p + 4096, 11);
    put(p + 8192, 13);
    DWORD old = 0;
    if (!VirtualProtect(p, 3 * 4096, PAGE_EXECUTE_READ, &old))
        return 2;
    FlushInstructionCache(GetCurrentProcess(), p, 3 * 4096);
    int r1 = ((fn)(void *)p)() + ((fn)(void *)(p + 4096))() + ((fn)(void *)(p + 8192))();
    DWORD was = 0;
    if (!VirtualProtect(p + 4096, 4096, PAGE_READWRITE, &was))
        return 3;
    if (!VirtualFree(p + 8192, 4096, MEM_DECOMMIT))
        return 4;
    int r2 = ((fn)(void *)p)();
    unsigned char *q = VirtualAlloc(NULL, 2 * 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!q)
        return 5;
    put(q, 17);
    FlushInstructionCache(GetCurrentProcess(), q, 4096);
    int r3 = ((fn)(void *)q)();
    if (GetEnvironmentVariableA("RELIFT_SCAN_WX", NULL, 0)) {
        printf("scan %p\n", (void *)q);
        fflush(stdout);
        if (getchar() != 'y')
            return 7;
    }
    MEMORY_BASIC_INFORMATION m;
    if (!VirtualQuery(q, &m, sizeof m) || m.Protect != PAGE_EXECUTE_READWRITE ||
        m.AllocationProtect != PAGE_EXECUTE_READWRITE)
        return 8;
    put(q, 19);
    FlushInstructionCache(GetCurrentProcess(), q, 4096);
    if (((fn)(void *)q)() != 19)
        return 9;
    DWORD previous;
    if (!VirtualProtect(q, 4096, PAGE_READWRITE, &previous) || previous != PAGE_EXECUTE_READWRITE ||
        !VirtualQuery(q, &m, sizeof m) || m.Protect != PAGE_READWRITE || m.RegionSize != 4096 ||
        m.AllocationProtect != PAGE_EXECUTE_READWRITE)
        return 10;
    if (GetEnvironmentVariableA("RELIFT_TEST_NX", NULL, 0))
        return ((fn)(void *)q)();
    if (!VirtualFree(q, 0, MEM_RELEASE))
        return 6;
    printf("calls: %d %d %d, protections: %lx then %lx\n", r1, r2, r3, (unsigned long)old, (unsigned long)was);
    return 0;
}
