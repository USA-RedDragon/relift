#include <mach-o/dyld.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* Built for x86_64 and run under Rosetta: the shared cache's slide (libsystem_c's load address minus its linked __TEXT
 * address from the cache's .map) and the words of libsystem_c's __DATA_CONST that point into the cache, slide taken
 * off: what the x86_64 cache's slide info must decode to (guests/macos/formats/tests/dsc.rs). */
#define TEXT 0x7FF802CD5000ull
#define DATA_CONST 0x7FF840084540ull
#define DATA_CONST_END 0x7FF840086730ull

int main(void)
{
    intptr_t slide = 0;
    for (uint32_t i = 0; i < _dyld_image_count(); i++)
        if (strstr(_dyld_get_image_name(i), "/libsystem_c.dylib"))
            slide = (intptr_t)((uint64_t)(uintptr_t)_dyld_get_image_header(i) - TEXT);
    printf("slide %#lx\n", (long)slide);
    for (uint64_t a = DATA_CONST; a < DATA_CONST_END; a += 8) {
        uint64_t v = *(const uint64_t *)(uintptr_t)(a + (uint64_t)slide);
        if (v >= 0x7FF800000000ull + (uint64_t)slide && v < 0x7FFF00000000ull + (uint64_t)slide)
            printf("ptr %#llx %#llx\n", (unsigned long long)a, (unsigned long long)(v - (uint64_t)slide));
    }
    return 0;
}
