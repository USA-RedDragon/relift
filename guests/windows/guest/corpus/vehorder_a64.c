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
    static const unsigned int words[] = { 0xa9bf7bfd, 0x910003fd, 0x58000090, 0xd63f0200, 0xa8c17bfd, 0xd65f03c0 };
    long long (*target)(long long) = twice;
    memcpy(code, words, sizeof words);
    memcpy(code + sizeof words, &target, 8);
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
