/*
 * host_info(HOST_BASIC_INFO) as the kernel answers it, raw: the out count and the words of struct host_basic_info
 * (mach/host_info.h), for the macOS layer's host_info answer. The answer differs by the caller's architecture (an
 * x86_64 process under Rosetta is told an x86 CPU), so build and run it both ways on the Mac:
 *
 *     clang -O1 -o hb hostbasic.c && ./hb
 *     clang -arch x86_64 -O1 -o hbx hostbasic.c && ./hbx
 */
#include <mach/mach.h>
#include <stdio.h>

int main(void)
{
    integer_t w[HOST_BASIC_INFO_COUNT + 4] = { 0 };
    mach_msg_type_number_t n = HOST_BASIC_INFO_COUNT;
    kern_return_t kr = host_info(mach_host_self(), HOST_BASIC_INFO, w, &n);
    printf("kr %d count %u (HOST_BASIC_INFO_COUNT %u)\n", kr, n, (unsigned)HOST_BASIC_INFO_COUNT);
    for (unsigned i = 0; i < n; i++)
        printf("  w[%u] = 0x%08x\n", i, (unsigned)w[i]);
    return 0;
}
