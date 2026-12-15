#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdint.h>

unsigned char payload[16];

uint64_t locate(uint64_t which, Dl_info *out)
{
    const void *p = which == 1 ? (char *)&locate + 1 : which == 2 ? payload + 15 :
                    which == 3 ? __builtin_return_address(0) : (void *)(uintptr_t)which;
    return dladdr(p, out);
}
