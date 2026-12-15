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

uint64_t choose(uint64_t which)
{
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
