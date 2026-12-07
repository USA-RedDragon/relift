/*
 * The indirect BSD call dyld's x86_64 slice makes with number 0x7000004 (dyld's x86_64 code: `mov rsi, rdi; mov edi,
 * 0x7000004; jmp <the syscall stub>`), as the Mac answers it to an x86_64 process: the carry flag, RAX and the buffer
 * after it. Build and run on the Mac:
 *
 *     clang -arch x86_64 -O1 -o sys7 sys7.c && ./sys7
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

int main(void)
{
    uint8_t buf[64];
    memset(buf, 0xaa, sizeof buf);
    uint64_t rax = 0x2000000, carry = 0;
    __asm__ volatile("mov $0x7000004, %%rdi\n\t"
                     "mov %2, %%rsi\n\t"
                     "syscall\n\t"
                     "setc %b1\n\t"
                     : "+a"(rax), "+r"(carry)
                     : "r"(buf)
                     : "rdi", "rsi", "rcx", "r11", "rdx", "memory", "cc");
    printf("rax 0x%llx carry %llu\n", (unsigned long long)rax, (unsigned long long)(carry & 1));
    for (int i = 0; i < 64; i++)
        printf("%02x%s", buf[i], i % 16 == 15 ? "\n" : "");
    return 0;
}
