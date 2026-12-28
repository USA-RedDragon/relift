#ifndef RL_LINUX_MIPS_STAT_H
#define RL_LINUX_MIPS_STAT_H

#include "gorder.h"
#include "mips_open.h"
#include "sys_fs.h"

static inline int64_t lx_mips_stat_call(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)mem;
    l_stat st;
    int64_t rc = a[4] ? lx_fstat((int)a[0], &st) : lx_stat_at((int32_t)a[0], a[1], a[3], &st);
    if (rc < 0)
        return lx_mips_file_result(c, lx_arch_name, rc);
    if (a[5]) {
        if (st.st_ino > UINT32_MAX || st.st_size > INT32_MAX || st.st_size < INT32_MIN || st.st_blocks > INT32_MAX)
            return -L_EOVERFLOW;
        const uint32_t words[36] = {
            [0] = (uint32_t)st.st_dev, [4] = (uint32_t)st.st_ino, [5] = st.st_mode,
            [6] = st.st_nlink, [7] = st.st_uid, [8] = st.st_gid, [9] = (uint32_t)st.st_rdev,
            [12] = (uint32_t)st.st_size, [14] = (uint32_t)st.st_atime_sec, [15] = (uint32_t)st.st_atime_ns,
            [16] = (uint32_t)st.st_mtime_sec, [17] = (uint32_t)st.st_mtime_ns,
            [18] = (uint32_t)st.st_ctime_sec, [19] = (uint32_t)st.st_ctime_ns,
            [20] = (uint32_t)st.st_blksize, [21] = (uint32_t)st.st_blocks,
        };
        return lx_put_u32s(a[2], words, 36) ? 0 : -L_EFAULT;
    }
    lx_mips_stat64 value = {
        .dev = (uint32_t)st.st_dev, .ino = st.st_ino, .mode = st.st_mode,
        .nlink = st.st_nlink, .uid = st.st_uid, .gid = st.st_gid,
        .rdev = (uint32_t)st.st_rdev, .size = (uint64_t)st.st_size,
        .atime = (uint32_t)st.st_atime_sec, .atime_ns = (uint32_t)st.st_atime_ns,
        .mtime = (uint32_t)st.st_mtime_sec, .mtime_ns = (uint32_t)st.st_mtime_ns,
        .ctime = (uint32_t)st.st_ctime_sec, .ctime_ns = (uint32_t)st.st_ctime_ns,
        .blksize = (uint32_t)st.st_blksize, .blocks = (uint64_t)st.st_blocks,
    };
    uint8_t out[LX_MIPS_STAT64_BYTES];
    lx_mips_pack_stat64(out, &value, lx_arch_big);
    return lx_put(a[2], out, sizeof out) ? 0 : -L_EFAULT;
}

static inline int64_t lx_mips_stat(rl_ctx *c, uint8_t *mem, uint64_t fd, uint64_t path, uint64_t out, uint32_t flags, bool by_fd, bool legacy)
{
    if (flags & ~(uint32_t)(L_AT_SYMLINK_NOFOLLOW | L_AT_EMPTY_PATH)) {
        rl_guest_stop_at(c, lx_arch_name, c->pc - 4, "unsupported %s fstatat flags 0x%x", lx_arch_name, flags);
        return LX_PENDING;
    }
    const uint64_t args[6] = {fd, path, out, flags, by_fd, legacy};
    return lx_io_call(lx_mips_stat_call, c, mem, args);
}

#endif
