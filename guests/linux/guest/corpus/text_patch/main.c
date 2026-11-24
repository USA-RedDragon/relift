/* Code written over lifted code: the program makes its own text writable,
 * replaces a function it calls directly and calls it again. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

__attribute__((noinline)) int bump(int x) { return x + 1; }

/* Through a volatile pointer, so the compiler keeps the call. */
static int (*volatile call)(int) = bump;
/* An argument the compiler cannot fold the direct call over. */
static volatile int two = 2;

int main(void)
{
    printf("before: %d\n", call(1));
    printf("direct before: %d\n", bump(two));
    long page = sysconf(_SC_PAGESIZE);
    uintptr_t at = (uintptr_t)bump;
    void *base = (void *)(at & ~(uintptr_t)(page - 1));
    size_t len = (size_t)page * 2;
    if (mprotect(base, len, PROT_READ | PROT_WRITE | PROT_EXEC) != 0)
        return 1;
    uint32_t code[] = { 0x1100a400u, 0xd65f03c0u }; /* add w0, w0, #41; ret */
    uint32_t old[2];
    memcpy(old, (void *)at, sizeof old);
    memcpy((void *)at, code, sizeof code);
    __builtin___clear_cache((char *)at, (char *)at + sizeof code);
    mprotect(base, len, PROT_READ | PROT_EXEC);
    printf("after: %d\n", call(1));
    printf("direct after: %d\n", bump(two));
    mprotect(base, len, PROT_READ | PROT_WRITE | PROT_EXEC);
    memcpy((void *)at, old, sizeof old);
    __builtin___clear_cache((char *)at, (char *)at + sizeof old);
    mprotect(base, len, PROT_READ | PROT_EXEC);
    printf("restored: %d\n", call(1));
    printf("direct restored: %d\n", bump(two));
    return 0;
}
