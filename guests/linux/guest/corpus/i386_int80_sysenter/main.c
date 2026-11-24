/* The same system calls through int 0x80 and through the sysenter entry AT_SYSINFO names. */
#define _GNU_SOURCE
#include <elf.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/auxv.h>
#include <sys/syscall.h>
#include <unistd.h>

static long via_int80(long nr, long a, long b, long c)
{
    long r;
    __asm__ volatile("int $0x80" : "=a"(r) : "0"(nr), "b"(a), "c"(b), "d"(c) : "memory");
    return r;
}

static long via_vsyscall3(void *entry, long nr, long a, long b, long c)
{
    long r;
    __asm__ volatile("call *%%esi" : "=a"(r) : "0"(nr), "b"(a), "c"(b), "d"(c), "S"(entry) : "memory", "cc");
    return r;
}

static long via_vsyscall6(void *entry, long nr, long a, long b, long c, long d, long e, long f)
{
    long r;
    long args[8] = { nr, a, b, c, d, e, f, (long)entry };
    long *p = args;
    __asm__ volatile("pushl %%ebp\n\t"
                     "pushl 28(%%edi)\n\t"
                     "movl 0(%%edi), %%eax\n\t"
                     "movl 4(%%edi), %%ebx\n\t"
                     "movl 8(%%edi), %%ecx\n\t"
                     "movl 12(%%edi), %%edx\n\t"
                     "movl 16(%%edi), %%esi\n\t"
                     "movl 24(%%edi), %%ebp\n\t"
                     "movl 20(%%edi), %%edi\n\t"
                     "call *(%%esp)\n\t"
                     "addl $4, %%esp\n\t"
                     "popl %%ebp"
                     : "=a"(r), "+D"(p)
                     :
                     : "memory", "cc", "ebx", "ecx", "edx", "esi");
    return r;
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    void *entry = (void *)getauxval(AT_SYSINFO);
    printf("AT_SYSINFO present %d\n", entry != NULL);
    char msg[] = "int80 write\n";
    long n = via_int80(SYS_write, 1, (long)msg, sizeof msg - 1);
    printf("int80 write returned %ld\n", n);
    printf("getpid same %d\n", via_int80(SYS_getpid, 0, 0, 0) == getpid());
    printf("bad fd %ld\n", via_int80(SYS_close, 999, 0, 0));
    printf("unknown call %ld\n", via_int80(9999, 0, 0, 0));
    if (entry) {
        char m2[] = "sysenter write\n";
        n = via_vsyscall3(entry, SYS_write, 1, (long)m2, sizeof m2 - 1);
        printf("sysenter write returned %ld\n", n);
        printf("sysenter getpid same %d\n", via_vsyscall3(entry, SYS_getpid, 0, 0, 0) == getpid());
        printf("sysenter bad fd %ld\n", via_vsyscall3(entry, SYS_close, 999, 0, 0));
        struct { long a; long b; } ts;
        printf("sysenter gettimeofday %ld\n", via_vsyscall3(entry, 78, (long)&ts, 0, 0));
        long m = via_vsyscall6(entry, SYS_mmap2, 0, 4096, 3, 0x22, -1, 0);
        printf("sysenter six-arg mmap2 ok %d\n", (unsigned long)m < 0xfffff000ul && (m & 4095) == 0);
        printf("sysenter munmap %ld\n", via_vsyscall3(entry, SYS_munmap, m, 4096, 0));
    }
    return 0;
}
