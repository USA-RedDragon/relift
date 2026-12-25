#include <stdio.h>
#include <string.h>
#include <windows.h>

static unsigned char *g_code;
static volatile LONG g_faults;
static unsigned long long g_seen_x19, g_seen_addr, g_seen_off, g_seen_kind, g_seen_nzcv, g_seen_x0, g_seen_x2;

static LONG CALLBACK handler(EXCEPTION_POINTERS *ep)
{
    EXCEPTION_RECORD *r = ep->ExceptionRecord;
    CONTEXT *x = ep->ContextRecord;
    if (r->ExceptionCode != EXCEPTION_ACCESS_VIOLATION || x->Pc < (DWORD64)g_code ||
        x->Pc >= (DWORD64)g_code + 4096)
        return EXCEPTION_CONTINUE_SEARCH;
    InterlockedIncrement(&g_faults);
    g_seen_x19 = x->X19;
    g_seen_addr = r->ExceptionInformation[1];
    g_seen_kind = r->ExceptionInformation[0];
    g_seen_off = x->Pc - (DWORD64)g_code;
    g_seen_nzcv = (x->Cpsr >> 28) & 0xf;
    g_seen_x0 = x->X0;
    g_seen_x2 = x->X2;
    x->Pc = (DWORD64)g_code + (g_seen_off >= 0x40 ? 0x60 : 0x20);
    return EXCEPTION_CONTINUE_EXECUTION;
}

int main(void)
{
    g_code = VirtualAlloc(NULL, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!g_code || !AddVectoredExceptionHandler(1, handler))
        return 1;
    static const unsigned int body[] = { 0xa9bf7bf3, 0xd2824693, 0xf9400000, 0xa8c17bf3, 0xd65f03c0 };
    static const unsigned int recover[] = { 0xa8c17bf3, 0xd28009a0, 0xd65f03c0 };
    memcpy(g_code, body, sizeof body);
    memcpy(g_code + 0x20, recover, sizeof recover);
    static const unsigned int flags[] = { 0xaa0003e1, 0x92800000, 0xb1000400, 0x12b00002,
                                          0x3a1f0042, 0xf9400028, 0xd65f03c0 };
    static const unsigned int recover2[] = { 0xd2800840, 0xd65f03c0 };
    memcpy(g_code + 0x40, flags, sizeof flags);
    memcpy(g_code + 0x60, recover2, sizeof recover2);
    FlushInstructionCache(GetCurrentProcess(), g_code, 4096);
    long long (*f)(const long long *) = (long long (*)(const long long *))(void *)g_code;
    long long v = 5;
    long long a = f(&v);
    long long b = f(NULL);
    printf("read: %lld, null: %lld, faults %ld at +%llx, kind %llu, address %llx, x19 %llx\n", a, b, (long)g_faults,
           g_seen_off, g_seen_kind, g_seen_addr, g_seen_x19);
    long long c = f((const long long *)(uintptr_t)8);
    printf("second: %lld, faults %ld, address %llx\n", c, (long)g_faults, g_seen_addr);
    long long (*g)(const long long *) = (long long (*)(const long long *))(void *)(g_code + 0x40);
    long long d = g(NULL);
    printf("flags: %lld, faults %ld at +%llx, nzcv %llx, x0 %llx, x2 %llx\n", d, (long)g_faults, g_seen_off,
           g_seen_nzcv, g_seen_x0, g_seen_x2);
    return 0;
}
