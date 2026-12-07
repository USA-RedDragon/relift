/* A vectored exception handler the program adds first must see only the program's own exceptions. Code written at
 * run time calls a guest function three times (lifted, each call reaches it through the runtime's safety net, a
 * fault the native program never has), then the program raises one exception of its own. Natively and lifted the
 * handler sees exactly that one. */
#include <stdio.h>
#include <string.h>
#include <windows.h>

static volatile LONG g_seen;

static LONG CALLBACK seen(EXCEPTION_POINTERS *ep)
{
    if (ep->ExceptionRecord->ExceptionCode == 0xE0001234u)
        InterlockedIncrement(&g_seen);
    else
        InterlockedAdd(&g_seen, 1000);
    return EXCEPTION_CONTINUE_SEARCH;
}

static __declspec(noinline) long long twice(long long a) { return 2 * a + 1; }

static LONG CALLBACK own(EXCEPTION_POINTERS *ep)
{
    if (ep->ExceptionRecord->ExceptionCode == 0xE0001234u)
        return EXCEPTION_CONTINUE_EXECUTION;
    return EXCEPTION_CONTINUE_SEARCH;
}

int main(void)
{
    AddVectoredExceptionHandler(0, own);
    void *h = AddVectoredExceptionHandler(1, seen);
    unsigned char *code = VirtualAlloc(NULL, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!h || !code)
        return 1;
    /* sub rsp, 0x28; mov rax, twice; call rax; add rsp, 0x28; ret */
    static const unsigned char head[] = { 0x48, 0x83, 0xec, 0x28, 0x48, 0xb8 };
    static const unsigned char tail[] = { 0xff, 0xd0, 0x48, 0x83, 0xc4, 0x28, 0xc3 };
    long long (*target)(long long) = twice;
    memcpy(code, head, sizeof head);
    memcpy(code + sizeof head, &target, 8);
    memcpy(code + sizeof head + 8, tail, sizeof tail);
    FlushInstructionCache(GetCurrentProcess(), code, 4096);
    long long (*gen)(long long) = (long long (*)(long long))(void *)code;
    long long sum = 0;
    for (int i = 1; i <= 3; i++)
        sum += gen(i);
    RaiseException(0xE0001234u, 0, 0, NULL);
    RemoveVectoredExceptionHandler(h);
    printf("calls: %lld, exceptions the first handler saw: %ld\n", sum, (long)g_seen);
    return 0;
}
