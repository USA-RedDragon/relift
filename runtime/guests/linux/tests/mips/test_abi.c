#include "abi_mips_linux.h"

#include <assert.h>
#include <string.h>

int main(void)
{
    const lx_mips_call_numbers calls[] = {
        {4003, 4004, 4215, 4001, 4246},
        {6000, 6001, 6005, 6058, 6205},
        {5000, 5001, 5005, 5058, 5205},
    };
    for (unsigned abi = 0; abi < sizeof calls / sizeof *calls; ++abi) {
        const lx_mips_call_numbers *n = &calls[abi];
        assert(lx_mips_call_id((lx_mips_abi)abi, n->read) == LX_MIPS_READ);
        assert(lx_mips_call_id((lx_mips_abi)abi, n->write) == LX_MIPS_WRITE);
        assert(lx_mips_call_id((lx_mips_abi)abi, n->fstat) == LX_MIPS_FSTAT64_LAYOUT);
        assert(lx_mips_call_id((lx_mips_abi)abi, n->exit) == LX_MIPS_EXIT);
        assert(lx_mips_call_id((lx_mips_abi)abi, n->exit_group) == LX_MIPS_EXIT_GROUP);
        assert(lx_mips_call_id((lx_mips_abi)abi, calls[(abi + 1) % 3].write) == LX_MIPS_UNMAPPED);
    }
    assert(lx_mips_call_id(LX_MIPS_O32, 4108) == LX_MIPS_UNMAPPED);
    assert(lx_mips_call_id((lx_mips_abi)3, 5001) == LX_MIPS_UNMAPPED);

    const lx_mips_result success = lx_mips_success(UINT64_C(0xffffffffffffff80));
    assert(success.v0 == UINT64_C(0xffffffffffffff80) && success.a3 == 0);
    const lx_mips_result badfd = lx_mips_error(9);
    const lx_mips_result unavailable = lx_mips_error(LX_MIPS_ENOSYS);
    assert(badfd.v0 == 9 && badfd.a3 == 1);
    assert(unavailable.v0 == 89 && unavailable.a3 == 1);

    const lx_mips_stat64 value = {
        .dev = 0x12345678, .ino = UINT64_C(0x0123456789abcdef), .mode = 0x11a4,
        .nlink = 3, .uid = 4, .gid = 5, .rdev = 6, .size = UINT64_C(0xfedcba9876543210),
        .atime = 7, .atime_ns = 8, .mtime = 9, .mtime_ns = 10, .ctime = 11, .ctime_ns = 12,
        .blksize = 4096, .blocks = 13,
    };
    static const uint8_t want_be[104] = {
        [0]=0x12, [1]=0x34, [2]=0x56, [3]=0x78,
        [16]=0x01, [17]=0x23, [18]=0x45, [19]=0x67, [20]=0x89, [21]=0xab, [22]=0xcd, [23]=0xef,
        [26]=0x11, [27]=0xa4, [31]=3, [35]=4, [39]=5, [43]=6,
        [56]=0xfe, [57]=0xdc, [58]=0xba, [59]=0x98, [60]=0x76, [61]=0x54, [62]=0x32, [63]=0x10,
        [67]=7, [71]=8, [75]=9, [79]=10, [83]=11, [87]=12, [90]=0x10, [103]=13,
    };
    static const uint8_t want_le[104] = {
        [0]=0x78, [1]=0x56, [2]=0x34, [3]=0x12,
        [16]=0xef, [17]=0xcd, [18]=0xab, [19]=0x89, [20]=0x67, [21]=0x45, [22]=0x23, [23]=0x01,
        [24]=0xa4, [25]=0x11, [28]=3, [32]=4, [36]=5, [40]=6,
        [56]=0x10, [57]=0x32, [58]=0x54, [59]=0x76, [60]=0x98, [61]=0xba, [62]=0xdc, [63]=0xfe,
        [64]=7, [68]=8, [72]=9, [76]=10, [80]=11, [84]=12, [89]=0x10, [96]=13,
    };
    uint8_t packed[106];
    assert(LX_MIPS_STAT64_BYTES == sizeof want_be);
    for (unsigned big = 0; big < 2; ++big) {
        memset(packed, 0xa5, sizeof packed);
        lx_mips_pack_stat64(packed + 1, &value, big != 0);
        assert(packed[0] == 0xa5 && packed[105] == 0xa5);
        assert(memcmp(packed + 1, big ? want_be : want_le, LX_MIPS_STAT64_BYTES) == 0);
    }
    return 0;
}
