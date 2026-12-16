/** A small library for the library-mode test: scalar functions of each type and one that reads a buffer the caller placed in its memory. */
#include <stdint.h>

#define EXPORT(n) __attribute__((export_name(n)))

static uint8_t arena[1u << 16];
static uint32_t used;

EXPORT("lib_alloc") uint32_t lib_alloc(uint32_t n)
{
    n = (n + 7u) & ~7u;
    if (n > sizeof arena - used)
        return 0;
    uint32_t at = (uint32_t)(uintptr_t)arena + used;
    used += n;
    return at;
}

EXPORT("lib_reset") void lib_reset(void) { used = 0; }

EXPORT("add") uint32_t add(uint32_t a, uint32_t b) { return a + b; }

EXPORT("fib") uint32_t fib(uint32_t n)
{
    uint32_t a = 0, b = 1;
    while (n--) {
        uint32_t t = a + b;
        a = b;
        b = t;
    }
    return a;
}

EXPORT("mulf") double mulf(double a, double b) { return a * b; }

EXPORT("scalef") float scalef(float a, float b) { return a * b + 0.25f; }

EXPORT("mix") uint64_t mix(uint64_t a, uint64_t b) { return (a * 0x9E3779B97F4A7C15ull) ^ (b >> 7); }

EXPORT("checksum") uint32_t checksum(const uint8_t *p, uint32_t n)
{
    uint32_t h = 2166136261u;
    for (uint32_t i = 0; i < n; i++)
        h = (h ^ p[i]) * 16777619u;
    return h;
}
