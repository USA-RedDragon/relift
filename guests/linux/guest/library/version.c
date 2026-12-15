#include <stdint.h>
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
extern void optional_hook(void) __attribute__((weak));

uint64_t measure(uint64_t value)
{
    if (optional_hook)
        optional_hook();
    total += strlen(value ? "sample" : "abc");
    return total;
}
