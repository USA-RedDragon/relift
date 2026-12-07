/* Code the program writes at run time calls a guest function directly, the way a JIT's trampolines call the
 * runtime's own functions (Mono's call native icalls this way): a fifth argument on the stack, a nonvolatile
 * register kept across the call, and a callee whose 8 KB frame reaches far below the caller's stack pointer.
 * Lifted, the call reaches the guest function through the runtime's safety net. */
#include <stdio.h>
#include <string.h>
#include <windows.h>

static __declspec(noinline) long long deep(long long a, long long b, long long c, long long d, long long e)
{
    volatile unsigned char buf[8192];
    for (int i = 0; i < (int)sizeof buf; i++)
        buf[i] = (unsigned char)(i * a + e);
    long long s = 0;
    for (int i = 0; i < (int)sizeof buf; i += 64)
        s += buf[i];
    return s + a + b * 10 + c * 100 + d * 1000 + e * 10000;
}

typedef long long (*gen_fn)(long long, long long, long long, long long);

int main(void)
{
    /* coverage: windows/runtime ldr.jit */
    unsigned char *code = VirtualAlloc(NULL, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!code)
        return 1;
    /* push rbx; mov rbx, 42; sub rsp, 0x30; mov qword [rsp+0x20], 5; mov rax, deep; call rax;
     * add rax, rbx; add rsp, 0x30; pop rbx; ret */
    static const unsigned char head[] = { 0x53, 0x48, 0xc7, 0xc3, 0x2a, 0x00, 0x00, 0x00, 0x48, 0x83, 0xec, 0x30,
                                          0x48, 0xc7, 0x44, 0x24, 0x20, 0x05, 0x00, 0x00, 0x00, 0x48, 0xb8 };
    static const unsigned char tail[] = { 0xff, 0xd0, 0x48, 0x01, 0xd8, 0x48, 0x83, 0xc4, 0x30, 0x5b, 0xc3 };
    long long (*target)(long long, long long, long long, long long, long long) = deep;
    memcpy(code, head, sizeof head);
    memcpy(code + sizeof head, &target, 8);
    memcpy(code + sizeof head + 8, tail, sizeof tail);
    FlushInstructionCache(GetCurrentProcess(), code, 4096);
    gen_fn gen = (gen_fn)(void *)code;
    long long direct = deep(1, 2, 3, 4, 5) + 42;
    for (int round = 1; round <= 2; round++) {
        long long got = gen(1, 2, 3, 4);
        printf("jit call %d: %lld, same as a direct call: %s\n", round, got, got == direct ? "yes" : "no");
    }
    return 0;
}
