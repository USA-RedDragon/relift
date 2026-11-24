/* A function that rewrites an instruction ahead of itself while it runs (the
 * classic self-modifying loop): each turn stores `add w2, w2, #n` into the
 * slot it then runs, so it returns n + (n - 1) + ... + 1. The lifted copy
 * would run the slot as it was lifted; relift stops a dev run there, records
 * the function, and the next build runs it as code written at run time. */
#include <stdint.h>
#include <stdio.h>
#include <sys/mman.h>
#include <unistd.h>

int self_sum(int n);
__asm__(".text\n"
        ".balign 4096\n"
        ".global self_sum\n"
        ".type self_sum, %function\n"
        "self_sum:\n"
        "    adr x1, 2f\n"
        "    mov w2, #0\n"
        "1:  lsl w3, w0, #10\n"
        "    movz w4, #0x0042\n"
        "    movk w4, #0x1100, lsl #16\n"
        "    orr w3, w3, w4\n"
        "    str w3, [x1]\n"
        "    dc cvau, x1\n"
        "    dsb ish\n"
        "    ic ivau, x1\n"
        "    dsb ish\n"
        "    isb\n"
        "2:  nop\n"
        "    subs w0, w0, #1\n"
        "    b.ne 1b\n"
        "    mov w0, w2\n"
        "    ret\n"
        ".size self_sum, . - self_sum\n"
        ".balign 4096\n");

int main(void)
{
    long page = sysconf(_SC_PAGESIZE);
    uintptr_t at = (uintptr_t)self_sum & ~(uintptr_t)(page - 1);
    if (mprotect((void *)at, (size_t)page, PROT_READ | PROT_WRITE | PROT_EXEC) != 0)
        return 1;
    printf("self_sum(4) = %d\n", self_sum(4));
    printf("self_sum(100) = %d\n", self_sum(100));
    return 0;
}
