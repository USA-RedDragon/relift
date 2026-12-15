#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

extern int __cxa_atexit(void (*)(void *), void *, void *);
extern void __cxa_finalize(void *);
static char dso;
static volatile size_t observed;
static void record(void *arg) { observed = strlen(arg); }
__attribute__((constructor)) static void start(void)
{
    __cxa_atexit(record, "one", 0);
    __cxa_atexit(record, "two", &dso);
    __cxa_atexit(record, "three", &dso);
}
__attribute__((destructor)) static void finish(void)
{
    __cxa_finalize(&dso);
    __cxa_finalize(&dso);
}
static __thread uint64_t total = 7;
static __thread volatile unsigned char tail[131073];
extern void optional_hook(void) __attribute__((weak));

uint64_t measure(uint64_t value)
{
    if (tail[131072] != (unsigned char)(total - 7))
        return 0;
    if (value > 1) {
        Dl_info info;
        if (!dladdr(&dso, &info) || (uintptr_t)info.dli_fbase != 0x200000)
            return 0;
        void *aligned = NULL;
        if (posix_memalign(&aligned, 4096, 120) || !aligned || ((uintptr_t)aligned & 4095))
            return 0;
        ((volatile char *)aligned)[119] = 9;
        free(aligned);
        volatile size_t huge = SIZE_MAX;
        if (calloc(huge, 16))
            return 0;
        uint64_t *z = calloc(2, sizeof *z);
        if (!z || z[0] || z[1])
            return 0;
        free(z);
        uint64_t *a = malloc(sizeof *a);
        if (!a)
            return 0;
        *a = *(uint64_t *)(uintptr_t)value;
        uint64_t *b = realloc(a, 512);
        if (!b)
            return 0;
        uint64_t v = *b;
        free(b);
        return v;
    }
    if (optional_hook)
        optional_hook();
    volatile int *error = &errno;
    *error = 0;
    total += strlen(value ? "sample" : "abc");
    if (*error != EFAULT)
        return 0;
    tail[131072] = (unsigned char)(total - 7);
    return total;
}
