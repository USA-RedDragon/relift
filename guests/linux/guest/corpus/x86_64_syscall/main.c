/* The syscall instruction: six arguments in rdi, rsi, rdx, r10, r8, r9, rcx and r11 clobbered, arch_prctl and the FS and GS bases. */
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/syscall.h>
#include <unistd.h>

static long sc6(long nr, long a, long b, long c, long d, long e, long f, uint64_t *rcx)
{
    register long r10 __asm__("r10") = d;
    register long r8 __asm__("r8") = e;
    register long r9 __asm__("r9") = f;
    long r;
    uint64_t c_out;
    __asm__ volatile("syscall" : "=a"(r), "=c"(c_out) : "0"(nr), "D"(a), "S"(b), "d"(c), "r"(r10), "r"(r8), "r"(r9) : "r11", "memory", "cc");
    *rcx = c_out;
    return r;
}

static long sc3(long nr, long a, long b, long c)
{
    long r;
    __asm__ volatile("syscall" : "=a"(r) : "0"(nr), "D"(a), "S"(b), "d"(c) : "rcx", "r11", "memory", "cc");
    return r;
}

static uint64_t gs_word;
static uint64_t fs_word;

int main(void)
{
    uint64_t rcx = 0;
    long pid = sc3(SYS_getpid, 0, 0, 0);
    printf("getpid matches %d\n", pid == getpid());
    const char msg[] = "raw write\n";
    fflush(stdout);
    printf("write returned %ld\n", sc3(SYS_write, 1, (long)msg, sizeof msg - 1));
    fflush(stdout);
    void *m = (void *)sc6(SYS_mmap, 0, 8192, 3, 0x22, -1, 0, &rcx);
    printf("mmap ok %d, rcx is the next instruction %d\n", (long)m > 0, rcx != 0);
    if ((long)m > 0) {
        memset(m, 0x5a, 8192);
        printf("munmap %ld\n", sc3(SYS_munmap, (long)m, 8192, 0));
    }
    printf("bad syscall %ld\n", sc3(9999, 0, 0, 0));
    printf("close of a bad fd %ld\n", sc3(SYS_close, 99, 0, 0));
    fs_word = 0x1122334455667788ull;
    gs_word = 0x99aabbccddeeff00ull;
    long r = sc3(SYS_arch_prctl, 0x1001, (long)&gs_word, 0);
    uint64_t g = 0;
    printf("set gs %ld ", r);
    __asm__ volatile("movq %%gs:0, %0" : "=r"(g));
    printf("gs:0 reads the word %d\n", g == gs_word);
    uint64_t base = 0;
    printf("get gs %ld matches %d\n", sc3(SYS_arch_prctl, 0x1004, (long)&base, 0), base == (uint64_t)&gs_word);
    uint64_t fsb = 0, self = 0;
    sc3(SYS_arch_prctl, 0x1003, (long)&fsb, 0);
    __asm__ volatile("movq %%fs:0, %0" : "=r"(self));
    printf("fs base is nonzero %d, fs:0 holds its own address %d\n", fsb != 0, self == fsb);
    printf("bad arch_prctl %ld\n", sc3(SYS_arch_prctl, 0x7777, 0, 0));
    return 7;
}
