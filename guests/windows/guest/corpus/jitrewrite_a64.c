#include <stdio.h>
#include <string.h>
#include <windows.h>

typedef long long (*fn)(long long);

static const unsigned int ret_const[] = { 0x52800000, 0xd65f03c0 };

static void put_const(unsigned char *at, int value)
{
    unsigned int words[2] = { ret_const[0] | (unsigned)value << 5, ret_const[1] };
    memcpy(at, words, sizeof words);
}

static const unsigned int loop[] = { 0xaa0003e1, 0xd2800000, 0x91000000, 0xf1000421, 0x54ffffc1, 0xd65f03c0 };

static void put_step(unsigned char *l, int step)
{
    unsigned int add = loop[2] | (unsigned)step << 10;
    memcpy(l + 8, &add, 4);
}

int main(void)
{
    unsigned char *code = VirtualAlloc(NULL, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!code)
        return 1;
    HANDLE self = GetCurrentProcess();
    unsigned char *a = code, *b = code + 0x40, *l = code + 0x80;
    put_const(a, 1);
    put_const(b, 100);
    memcpy(l, loop, sizeof loop);
    put_step(l, 3);
    FlushInstructionCache(self, code, 4096);
    long long r1 = ((fn)(void *)a)(0), b1 = ((fn)(void *)b)(0), l1 = ((fn)(void *)l)(10);
    put_const(a, 2);
    FlushInstructionCache(self, a, 8);
    long long r2 = ((fn)(void *)a)(0), b2 = ((fn)(void *)b)(0);
    put_step(l, 5);
    FlushInstructionCache(self, l + 8, 4);
    long long l2 = ((fn)(void *)l)(10);
    DWORD old = 0;
    if (!VirtualProtect(code, 4096, PAGE_READWRITE, &old))
        return 2;
    put_const(a, 3);
    DWORD was = 0;
    if (!VirtualProtect(code, 4096, PAGE_EXECUTE_READ, &was))
        return 3;
    FlushInstructionCache(self, a, 8);
    long long r3 = ((fn)(void *)a)(0), b3 = ((fn)(void *)b)(0), l3 = ((fn)(void *)l)(4);
    MEMORY_BASIC_INFORMATION m;
    VirtualQuery(code, &m, sizeof m);
    printf("rewritten: %lld %lld %lld, kept: %lld %lld %lld, loop: %lld %lld %lld\n", r1, r2, r3, b1, b2, b3, l1, l2,
           l3);
    printf("protections: %lx then %lx, now %lx of %lx, region %llx\n", (unsigned long)old, (unsigned long)was,
           (unsigned long)m.Protect, (unsigned long)m.AllocationProtect, (unsigned long long)m.RegionSize);
    return 0;
}
