#define _GNU_SOURCE
#include <dlfcn.h>
#include <link.h>
#include <stdint.h>
#include <stdio.h>
#include <time.h>
#include <stdlib.h>
static int cmp(const void *a, const void *b)
{
    return *(const int *)a - *(const int *)b;
}
#include <unistd.h>

static int visit(struct dl_phdr_info *info, size_t size, void *opaque)
{
    if (size < 32 || info->dlpi_addr != 0x10000 || !info->dlpi_phnum || info->dlpi_name[0] != '.')
        return 1;
    for (int i = 0; i < info->dlpi_phnum; ++i)
        if (info->dlpi_phdr[i].p_type == PT_LOAD)
            return *(int *)opaque;
    return 2;
}

extern int indexed(unsigned);
__asm__(".text\n.local indexed\n.type indexed,@function\nindexed:\n"
        "movzbl %dil,%eax\ntest %al,%al\nje 6f\ncmp $2,%al\nja 4f\njmp 7f\n"
        "6: cmp $2,%al\nja 4f\n7:\n"
        "lea 5f(%rip),%rdx\nmovslq (%rdx,%rax,4),%rax\nadd %rax,%rdx\njmp *%rdx\n"
        "1: mov $23,%eax\nret\n2: mov $42,%eax\nret\n3: mov $19,%eax\nret\n4: xor %eax,%eax\nret\n"
        ".size indexed,.-indexed\n.pushsection .rodata\n5: .long 1b-5b,2b-5b,3b-5b\n.popsection\n");

uint64_t choose(uint64_t which)
{
    if (which == 12)
        return indexed(1);
    if (which == 11) {
        volatile char frame[1048576];
        frame[0] = 42;
        frame[sizeof frame - 1] = 1;
        return frame[0];
    }
    if (which == 10) {
        int a[] = {9, -1, 20, 9};
        qsort(a, 4, sizeof *a, cmp);
        return a[0] == -1 && a[1] == 9 && a[2] == 9 && a[3] == 20 ? 42 : 1;
    }
    if (which == 9)
        return (uintptr_t)&choose;
    if (which == 8) {
        Dl_info info = {0};
        if (!dladdr(__builtin_return_address(0), &info))
            return 1;
        return info.dli_fname[0] == '.' && info.dli_fname[1] == '/' && !info.dli_saddr ? 42 : 2;
    }
    if (which == 7) {
        int code = 42;
        return dl_iterate_phdr(visit, &code);
    }
    if (which == 6) {
        Dl_info info = {0};
        if (dladdr((void *)1, &info) || !dladdr("literal", &info))
            return 1;
        return (uintptr_t)info.dli_fbase == 0x10000 && info.dli_fname[0] == '.' && info.dli_fname[1] == '/' && info.dli_fname[2] == 's' && !info.dli_saddr ? 42 : 2;
    }
    if (which == 5) {
        struct timespec t = {0};
        if (syscall(228, 0, &t) || t.tv_sec < 1 || t.tv_nsec < 0 || t.tv_nsec >= 1000000000)
            return 1;
        return fflush(stdout) || fflush(stderr) ? 2 : 42;
    }
    if (which == 4)
        __asm__ volatile(".byte 0xec");
    if (which > 2)
        return (uint64_t)fputs("unexpected call", stderr);
    return (uintptr_t)(which == 0 ? stdin : which == 1 ? stdout : stderr);
}
