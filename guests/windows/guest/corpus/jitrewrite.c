#include <stdio.h>
#include <string.h>
#include <windows.h>

typedef long long (*fn)(long long);

static void put_const(unsigned char *at, int value)
{
    at[0] = 0xb8;
    memcpy(at + 1, &value, 4);
    at[5] = 0xc3;
}

static const unsigned char loop[] = { 0x31, 0xc0, 0x48, 0x05, 0x00, 0x00, 0x00, 0x00, 0x48, 0xff, 0xc9, 0x75, 0xf5, 0xc3 };

int main(void)
{
    unsigned char *code = VirtualAlloc(NULL, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!code)
        return 1;
    unsigned char *a = code, *b = code + 0x40, *l = code + 0x80;
    put_const(a, 1);
    put_const(b, 100);
    memcpy(l, loop, sizeof loop);
    int step = 3;
    memcpy(l + 4, &step, 4);
    long long r1 = ((fn)(void *)a)(0), b1 = ((fn)(void *)b)(0), l1 = ((fn)(void *)l)(10);
    put_const(a, 2);
    long long r2 = ((fn)(void *)a)(0), b2 = ((fn)(void *)b)(0);
    step = 5;
    memcpy(l + 4, &step, 4);
    long long l2 = ((fn)(void *)l)(10);
    DWORD old = 0;
    if (!VirtualProtect(code, 4096, PAGE_READWRITE, &old))
        return 2;
    put_const(a, 3);
    DWORD was = 0;
    if (!VirtualProtect(code, 4096, PAGE_EXECUTE_READ, &was))
        return 3;
    long long r3 = ((fn)(void *)a)(0), b3 = ((fn)(void *)b)(0), l3 = ((fn)(void *)l)(4);
    MEMORY_BASIC_INFORMATION m;
    VirtualQuery(code, &m, sizeof m);
    printf("rewritten: %lld %lld %lld, kept: %lld %lld %lld, loop: %lld %lld %lld\n", r1, r2, r3, b1, b2, b3, l1, l2,
           l3);
    printf("protections: %lx then %lx, now %lx of %lx, region %llx\n", (unsigned long)old, (unsigned long)was,
           (unsigned long)m.Protect, (unsigned long)m.AllocationProtect, (unsigned long long)m.RegionSize);
    return 0;
}
