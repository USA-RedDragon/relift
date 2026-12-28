#ifndef RL_LINUX_MIPS_FILES_H
#define RL_LINUX_MIPS_FILES_H

#include "gorder.h"
#include "lxmisc.h"
#include "mips_open.h"
#include "sys_fs.h"

enum mips_args {
    MARG_DIRECT, MARG_AT, MARG_TWO_PATHS, MARG_UNLINK, MARG_RMDIR, MARG_SYMLINK,
    MARG_DUP2, MARG_LENGTH, MARG_PAIR, MARG_OFFSET, MARG_VECTOR, MARG_FIVE, MARG_REMAP,
};

static inline uint64_t mips_pair(uint32_t a, uint32_t b)
{
    return lx_arch_big ? ((uint64_t)a << 32) | b : ((uint64_t)b << 32) | a;
}

static inline bool mips_files(rl_ctx *c, uint8_t *mem, lx_mips_abi abi, uint32_t nr, const uint64_t a[6], int64_t *result)
{
    static const struct {
        uint16_t number[3];
        uint16_t call;
        enum mips_args shape;
    } calls[] = {
        {{4009, 6084, 5084}, NR_linkat, MARG_TWO_PATHS},
        {{4010, 6085, 5085}, NR_unlinkat, MARG_UNLINK},
        {{4012, 6078, 5078}, NR_chdir, MARG_DIRECT},
        {{4015, 6088, 5088}, NR_fchmodat, MARG_AT},
        {{4033, 6020, 5020}, NR_faccessat, MARG_AT},
        {{4038, 6080, 5080}, NR_renameat, MARG_TWO_PATHS},
        {{4039, 6081, 5081}, NR_mkdirat, MARG_AT},
        {{4040, 6082, 5082}, NR_unlinkat, MARG_RMDIR},
        {{4041, 6031, 5031}, NR_dup, MARG_DIRECT},
        {{4063, 6032, 5032}, NR_dup3, MARG_DUP2},
        {{4083, 6086, 5086}, NR_symlinkat, MARG_SYMLINK},
        {{4085, 6087, 5087}, NR_readlinkat, MARG_AT},
        {{4092, 6074, 5074}, NR_truncate, MARG_LENGTH},
        {{4093, 6075, 5075}, NR_ftruncate, MARG_LENGTH},
        {{4094, 6089, 5089}, NR_fchmod, MARG_DIRECT},
        {{4118, 6072, 5072}, NR_fsync, MARG_DIRECT},
        {{4133, 6079, 5079}, NR_fchdir, MARG_DIRECT},
        {{4143, 6071, 5071}, NR_flock, MARG_DIRECT},
        {{4144, 6025, 5025}, NR_msync, MARG_DIRECT},
        {{4152, 6073, 5073}, NR_fdatasync, MARG_DIRECT},
        {{4154, 6146, 5146}, NR_mlock, MARG_DIRECT},
        {{4155, 6147, 5147}, NR_munlock, MARG_DIRECT},
        {{4167, 6024, 5024}, NR_mremap, MARG_REMAP},
        {{4200, 6016, 5016}, NR_pread64, MARG_OFFSET},
        {{4201, 6017, 5017}, NR_pwrite64, MARG_OFFSET},
        {{4203, 6077, 5077}, NR_getcwd, MARG_DIRECT},
        {{4211, 0, 0}, NR_truncate, MARG_PAIR},
        {{4212, 0, 0}, NR_ftruncate, MARG_PAIR},
        {{4217, 6026, 5026}, NR_mincore, MARG_DIRECT},
        {{4218, 6027, 5027}, NR_madvise, MARG_DIRECT},
        {{4219, 6299, 5308}, NR_getdents64, MARG_DIRECT},
        {{4289, 6252, 5248}, NR_mkdirat, MARG_DIRECT},
        {{4294, 6257, 5253}, NR_unlinkat, MARG_DIRECT},
        {{4295, 6258, 5254}, NR_renameat, MARG_DIRECT},
        {{4296, 6259, 5255}, NR_linkat, MARG_FIVE},
        {{4297, 6260, 5256}, NR_symlinkat, MARG_DIRECT},
        {{4298, 6261, 5257}, NR_readlinkat, MARG_DIRECT},
        {{4299, 6262, 5258}, NR_fchmodat, MARG_DIRECT},
        {{4300, 6263, 5259}, NR_faccessat, MARG_DIRECT},
        {{4327, 6290, 5286}, NR_dup3, MARG_DIRECT},
        {{4330, 6293, 5289}, NR_preadv, MARG_VECTOR},
        {{4331, 6294, 5290}, NR_pwritev, MARG_VECTOR},
        {{4351, 6315, 5311}, NR_renameat2, MARG_FIVE},
        {{4439, 6439, 5439}, NR_faccessat2, MARG_DIRECT},
    };
    if (!nr)
        return false;
    unsigned i = 0;
    while (i < sizeof calls / sizeof *calls && calls[i].number[abi] != nr)
        ++i;
    if (i == sizeof calls / sizeof *calls)
        return false;
    const uint64_t cwd = (uint64_t)(int64_t)L_AT_FDCWD;
    uint64_t args[6];
    for (unsigned j = 0; j < 6; ++j)
        args[j] = abi == LX_MIPS_N64 ? a[j] : (uint32_t)a[j];
    enum mips_args shape = calls[i].shape;
    if (abi == LX_MIPS_O32 && (shape == MARG_OFFSET || shape == MARG_VECTOR || shape == MARG_FIVE ||
        (shape == MARG_REMAP && (args[3] & L_MREMAP_FIXED)))) {
        uint32_t stack[2] = {0};
        if (!lx_get_u32s(lx_arch_sp(c) + 16, stack, shape == MARG_OFFSET ? 2 : 1)) {
            *result = -L_EFAULT;
            return true;
        }
        args[4] = stack[0];
        args[5] = stack[1];
    }
    switch (shape) {
    case MARG_AT:
        args[3] = args[2];
        args[2] = args[1];
        args[1] = args[0];
        args[0] = cwd;
        break;
    case MARG_TWO_PATHS:
        args[3] = args[1];
        args[2] = cwd;
        args[1] = args[0];
        args[0] = cwd;
        args[4] = 0;
        break;
    case MARG_UNLINK:
    case MARG_RMDIR:
        args[2] = shape == MARG_RMDIR ? L_AT_REMOVEDIR : 0;
        args[1] = args[0];
        args[0] = cwd;
        break;
    case MARG_SYMLINK:
        args[2] = args[1];
        args[1] = cwd;
        break;
    case MARG_DUP2:
        if ((int)args[0] == (int)args[1]) {
            args[1] = L_F_GETFD;
            int64_t r = lx_dispatch(c, mem, NR_fcntl, args);
            *result = r < 0 ? r : (int)args[0];
            return true;
        }
        args[2] = 0;
        break;
    case MARG_LENGTH:
        args[1] = abi == LX_MIPS_O32 ? (uint64_t)(int64_t)(int32_t)a[1] : a[1];
        break;
    case MARG_PAIR:
        args[1] = mips_pair((uint32_t)a[2], (uint32_t)a[3]);
        break;
    case MARG_OFFSET:
        args[3] = abi == LX_MIPS_O32 ? mips_pair((uint32_t)args[4], (uint32_t)args[5]) : a[3];
        break;
    case MARG_VECTOR:
        if (abi != LX_MIPS_N64)
            args[3] |= args[4] << 32;
        break;
    case MARG_DIRECT:
    case MARG_FIVE:
    case MARG_REMAP:
        break;
    }
    *result = lx_mips_file_result(c, lx_arch_name, lx_dispatch(c, mem, calls[i].call, args));
    return true;
}

#endif
