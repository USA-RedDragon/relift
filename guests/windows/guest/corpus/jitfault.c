#include <stdio.h>
#include <string.h>
#include <windows.h>

static unsigned char *g_code;
static volatile LONG g_faults;
static unsigned long long g_seen_rbx, g_seen_addr, g_seen_off, g_seen_kind, g_seen_flags, g_seen_rax, g_seen_rdx;

static LONG CALLBACK handler(EXCEPTION_POINTERS *ep)
{
    EXCEPTION_RECORD *r = ep->ExceptionRecord;
    CONTEXT *x = ep->ContextRecord;
    if (r->ExceptionCode != EXCEPTION_ACCESS_VIOLATION || x->Rip < (DWORD64)g_code ||
        x->Rip >= (DWORD64)g_code + 4096)
        return EXCEPTION_CONTINUE_SEARCH;
    InterlockedIncrement(&g_faults);
    g_seen_rbx = x->Rbx;
    g_seen_addr = r->ExceptionInformation[1];
    g_seen_kind = r->ExceptionInformation[0];
    g_seen_off = x->Rip - (DWORD64)g_code;
    g_seen_flags = x->EFlags & 0x8d5;
    g_seen_rax = x->Rax;
    g_seen_rdx = x->Rdx;
    x->Rip = (DWORD64)g_code + (g_seen_off >= 0x40 ? 0x60 : 0x20);
    return EXCEPTION_CONTINUE_EXECUTION;
}

int main(void)
{
    g_code = VirtualAlloc(NULL, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!g_code || !AddVectoredExceptionHandler(1, handler))
        return 1;
    static const unsigned char body[] = { 0x53, 0x48, 0xc7, 0xc3, 0x34, 0x12, 0x00, 0x00, 0x48, 0x8b, 0x01, 0x5b, 0xc3 };
    static const unsigned char recover[] = { 0x5b, 0xb8, 0x4d, 0x00, 0x00, 0x00, 0xc3 };
    memcpy(g_code, body, sizeof body);
    memcpy(g_code + 0x20, recover, sizeof recover);
    static const unsigned char flags[] = { 0x48, 0xc7, 0xc0, 0xff, 0xff, 0xff, 0xff, 0x48, 0x83, 0xc0, 0x01, 0xba,
                                           0x7f, 0x00, 0x00, 0x00, 0xfe, 0xc2, 0x4c, 0x8b, 0x01, 0xc3 };
    static const unsigned char recover2[] = { 0xb8, 0x42, 0x00, 0x00, 0x00, 0xc3 };
    memcpy(g_code + 0x40, flags, sizeof flags);
    memcpy(g_code + 0x60, recover2, sizeof recover2);
    long long (*f)(const long long *) = (long long (*)(const long long *))(void *)g_code;
    long long v = 5;
    long long a = f(&v);
    long long b = f(NULL);
    printf("read: %lld, null: %lld, faults %ld at +%llx, kind %llu, address %llx, rbx %llx\n", a, b, (long)g_faults,
           g_seen_off, g_seen_kind, g_seen_addr, g_seen_rbx);
    long long c = f((const long long *)(uintptr_t)8);
    printf("second: %lld, faults %ld, address %llx\n", c, (long)g_faults, g_seen_addr);
    long long (*g)(const long long *) = (long long (*)(const long long *))(void *)(g_code + 0x40);
    long long d = g(NULL);
    printf("flags: %lld, faults %ld at +%llx, flags %llx, rax %llx, rdx %llx\n", d, (long)g_faults, g_seen_off,
           g_seen_flags, g_seen_rax, g_seen_rdx);
    return 0;
}
