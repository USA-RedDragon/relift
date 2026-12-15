#include <stdint.h>
#include <string.h>

static __thread uint64_t total = 7;
extern void optional_hook(void) __attribute__((weak));

uint64_t measure(uint64_t value)
{
    if (optional_hook)
        optional_hook();
    total += strlen(value ? "sample" : "abc");
    return total;
}
