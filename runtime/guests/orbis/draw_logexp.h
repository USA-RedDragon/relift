/** @file draw_logexp.h
 * @brief Immutable PS5 fragment coefficients and corrections. The catalog
 * version and SPIR-V must agree before set 1 is created. Old catalog sources
 * initialize the trailing field to zero and retain their Private arrays.
 */
#ifndef RELIFT_ORBIS_DRAW_LOGEXP_H
#define RELIFT_ORBIS_DRAW_LOGEXP_H

#include "vkdev.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

enum { LOGEXP_ABI = 1, LOGEXP_RSQ_ABI = 2, LOGEXP_BINDING = 2, LOGEXP_WORDS = 8020, LOGEXP_RSQ_WORDS = LOGEXP_WORDS + 31464 };
static const uint32_t logexp_words[] = {
#include "logexp_table.inc"
#include "rsq_table.inc"
};
_Static_assert(sizeof logexp_words == LOGEXP_RSQ_WORDS * 4, "LOG/EXP/RSQ table size");

static uint32_t logexp_size(unsigned abi)
{
    return abi == LOGEXP_ABI ? LOGEXP_WORDS * 4 : abi == LOGEXP_RSQ_ABI ? LOGEXP_RSQ_WORDS * 4 : 0;
}

/** @brief Match an exact declaration in the trusted AOT module, independent of ID allocation. */
static const uint32_t *logexp_decl(const uint32_t *spv, size_t n, uint32_t header, unsigned operand, uint32_t id)
{
    for (size_t i = 5; i < n;) {
        const uint32_t *p = spv + i;
        unsigned words = p[0] >> 16;
        if (!words || words > n - i || (p[0] & 65535) == 54)
            break;
        if (p[0] == header && p[operand] == id)
            return p;
        i += words;
    }
    return NULL;
}

/** @brief Binding two is reserved in the pixel set. Validate the single
 * NonWritable Block member, not merely the presence of a binding number. */
static bool logexp_matches(const uint32_t *spv, size_t bytes, unsigned abi)
{
    const size_t n = bytes / 4;
    if (!spv || bytes % 4 || n < 5)
        return !abi;
    uint32_t id = 0;
    for (size_t i = 5; i < n;) {
        const uint32_t *p = spv + i;
        unsigned words = p[0] >> 16, opcode = p[0] & 65535;
        if (!words || words > n - i)
            return false;
        if (opcode >= 19 && opcode <= 39)
            break;
        if (p[0] == 0x40047 && p[2] == 33 && p[3] == LOGEXP_BINDING) {
            if (id || !p[1])
                return false;
            id = p[1];
        }
        i += words;
    }
    if (!id || !logexp_size(abi))
        return !id && !abi;
    const uint32_t *var = logexp_decl(spv, n, 0x4003b, 2, id);
    const uint32_t *ptr = var && var[3] == 12 ? logexp_decl(spv, n, 0x40020, 1, var[1]) : NULL;
    const uint32_t *block = ptr && ptr[2] == 12 ? logexp_decl(spv, n, 0x3001e, 1, ptr[3]) : NULL;
    const uint32_t *array = block ? logexp_decl(spv, n, 0x4001c, 1, block[2]) : NULL;
    const uint32_t *word = array ? logexp_decl(spv, n, 0x40015, 1, array[2]) : NULL;
    const uint32_t *length = array ? logexp_decl(spv, n, 0x4002b, 2, array[3]) : NULL;
    if (!word || word[2] != 32 || word[3] || !length || length[1] != word[1] || length[3] != logexp_size(abi) / 4)
        return false;
    bool set = false, readonly = false, layout = false, offset = false, stride = false;
    for (size_t i = 5; i < n; i += spv[i] >> 16) {
        const uint32_t *p = spv + i;
        unsigned opcode = p[0] & 65535;
        if (opcode >= 19 && opcode <= 39)
            break;
        set |= p[0] == 0x40047 && p[1] == id && p[2] == 34 && p[3] == 1;
        readonly |= p[0] == 0x30047 && p[1] == id && p[2] == 24;
        layout |= p[0] == 0x30047 && p[1] == block[1] && p[2] == 2;
        offset |= p[0] == 0x50048 && p[1] == block[1] && !p[2] && p[3] == 35 && !p[4];
        stride |= p[0] == 0x40047 && p[1] == array[1] && p[2] == 6 && p[3] == 4;
    }
    return set && readonly && layout && offset && stride;
}

/** @brief One cache reference per live core device plus a reference per job.
 * A reset unpublishes immediately; retired jobs release only after the reaper
 * proves completion or device loss. No cache entry owns a caller's dispatch pointer. */
typedef struct logexp_bank {
    rlvk_dev owner;
    rlvk_buf buffer;
    atomic_uint refs;
} logexp_bank;

static pthread_mutex_t logexp_lock = PTHREAD_MUTEX_INITIALIZER;
static logexp_bank *logexp_current;
static bool logexp_cleanup;

static void logexp_release(logexp_bank *bank)
{
    if (bank && atomic_fetch_sub(&bank->refs, 1) == 1) {
        rl_vkdev_buf_free(&bank->owner, &bank->buffer);
        free(bank);
    }
}

static void logexp_clear(void)
{
    pthread_mutex_lock(&logexp_lock);
    logexp_bank *old = logexp_current;
    logexp_current = NULL;
    pthread_mutex_unlock(&logexp_lock);
    logexp_release(old);
}

static logexp_bank *logexp_make(const rlvk_dev *v)
{
    logexp_bank *bank = calloc(1, sizeof *bank);
    if (!bank)
        return NULL;
    bank->owner = *v;
    atomic_init(&bank->refs, 1);
    rlvk_buf *b = &bank->buffer;
    if (!rl_vkdev_buf_make(v, b, sizeof logexp_words, RLVK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true, true)) {
        logexp_release(bank);
        return NULL;
    }
    memcpy(b->map, logexp_words, sizeof logexp_words);
    if (!b->coherent) {
        rlvk_mapped_memory_range range = { .sType = RLVK_ST_MAPPED_MEMORY_RANGE, .memory = b->memory, .size = UINT64_MAX };
        if (rl_vkdev_result(v->vkFlushMappedMemoryRanges(v->device, 1, &range))) {
            logexp_release(bank);
            return NULL;
        }
    }
    return bank;
}

static logexp_bank *logexp_acquire(const rlvk_dev *v)
{
    pthread_mutex_lock(&logexp_lock);
    if (!logexp_cleanup)
        logexp_cleanup = atexit(logexp_clear) == 0;
    if (!logexp_current && logexp_cleanup && !rl_vkdev_lost())
        logexp_current = logexp_make(v);
    logexp_bank *bank = logexp_current;
    if (bank && bank->owner.device == v->device && !rl_vkdev_lost())
        atomic_fetch_add(&bank->refs, 1);
    else
        bank = NULL;
    pthread_mutex_unlock(&logexp_lock);
    return bank;
}

#endif
