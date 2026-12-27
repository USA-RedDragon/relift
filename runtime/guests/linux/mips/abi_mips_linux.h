#ifndef RELIFT_LINUX_MIPS_ABI_H
#define RELIFT_LINUX_MIPS_ABI_H

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

typedef enum lx_mips_abi {
    LX_MIPS_O32,
    LX_MIPS_N32,
    LX_MIPS_N64,
} lx_mips_abi;

typedef enum lx_mips_call {
    LX_MIPS_UNMAPPED,
    LX_MIPS_READ,
    LX_MIPS_WRITE,
    LX_MIPS_FSTAT64_LAYOUT,
    LX_MIPS_EXIT,
    LX_MIPS_EXIT_GROUP,
} lx_mips_call;

typedef struct lx_mips_call_numbers {
    uint16_t read;
    uint16_t write;
    uint16_t fstat;
    uint16_t exit;
    uint16_t exit_group;
} lx_mips_call_numbers;

/** @brief Identify bootstrap calls; this table does not install handlers. */
static inline lx_mips_call lx_mips_call_id(lx_mips_abi abi, uint32_t number)
{
    static const lx_mips_call_numbers table[] = {
        [LX_MIPS_O32] = {4003, 4004, 4215, 4001, 4246},
        [LX_MIPS_N32] = {6000, 6001, 6005, 6058, 6205},
        [LX_MIPS_N64] = {5000, 5001, 5005, 5058, 5205},
    };
    if ((unsigned)abi >= sizeof table / sizeof *table)
        return LX_MIPS_UNMAPPED;
    const lx_mips_call_numbers *n = &table[abi];
    if (number == n->read) return LX_MIPS_READ;
    if (number == n->write) return LX_MIPS_WRITE;
    if (number == n->fstat) return LX_MIPS_FSTAT64_LAYOUT;
    if (number == n->exit) return LX_MIPS_EXIT;
    if (number == n->exit_group) return LX_MIPS_EXIT_GROUP;
    return LX_MIPS_UNMAPPED;
}

enum { LX_MIPS_ENOSYS = 89, LX_MIPS_STAT64_BYTES = 104, LX_MIPS_O32_SET_THREAD_AREA = 4283 };

typedef struct lx_mips_result {
    uint64_t v0;
    uint64_t a3;
} lx_mips_result;

/** @brief A successful return in GPR 2; GPR 7 is cleared. */
static inline lx_mips_result lx_mips_success(uint64_t value) { return (lx_mips_result){value, 0}; }
/** @brief A failed return; guest_errno is already a positive MIPS errno. */
static inline lx_mips_result lx_mips_error(uint32_t guest_errno) { return (lx_mips_result){guest_errno, 1}; }

typedef struct lx_mips_stat64 {
    uint32_t dev, mode, nlink, uid, gid, rdev;
    uint64_t ino, size, blocks;
    uint32_t atime, atime_ns, mtime, mtime_ns, ctime, ctime_ns, blksize;
} lx_mips_stat64;

static inline void lx_mips_store(uint8_t *out, uint64_t value, unsigned bytes, bool big)
{
    for (unsigned i = 0; i < bytes; ++i) {
        out[big ? bytes - 1 - i : i] = (uint8_t)value;
        value >>= 8;
    }
}

/** @brief The common 104-byte o32 fstat64 and n32/n64 fstat output. */
static inline void lx_mips_pack_stat64(uint8_t out[LX_MIPS_STAT64_BYTES], const lx_mips_stat64 *st, bool big)
{
    memset(out, 0, LX_MIPS_STAT64_BYTES);
    lx_mips_store(out + 0, st->dev, 4, big);
    lx_mips_store(out + 16, st->ino, 8, big);
    lx_mips_store(out + 24, st->mode, 4, big);
    lx_mips_store(out + 28, st->nlink, 4, big);
    lx_mips_store(out + 32, st->uid, 4, big);
    lx_mips_store(out + 36, st->gid, 4, big);
    lx_mips_store(out + 40, st->rdev, 4, big);
    lx_mips_store(out + 56, st->size, 8, big);
    lx_mips_store(out + 64, st->atime, 4, big);
    lx_mips_store(out + 68, st->atime_ns, 4, big);
    lx_mips_store(out + 72, st->mtime, 4, big);
    lx_mips_store(out + 76, st->mtime_ns, 4, big);
    lx_mips_store(out + 80, st->ctime, 4, big);
    lx_mips_store(out + 84, st->ctime_ns, 4, big);
    lx_mips_store(out + 88, st->blksize, 4, big);
    lx_mips_store(out + 96, st->blocks, 8, big);
}

#endif
