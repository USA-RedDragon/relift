#include "nvn_memory.h"
/**
 * @file nvn_zstd.c
 * @brief The host zstd decoder a bundled mod calls (relift/zstd.h), on the vendored decoder the shader tables use.
 */
#define ZSTD_STATIC_LINKING_ONLY
#include "zstd.h"
#include "zstd_errors.h"

#include <relift/zstd.h>

#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#define DICTS 64
#define SPARE 32

struct rl_zstd_dict {
    uint64_t key;
    const void *content;
    size_t size;
    uint32_t id;
    bool entropy;
    uint8_t *ident;
    size_t ident_size;
    ZSTD_DDict *dd;
    int refs;
    bool live;
};

struct rl_zstd_stream {
    ZSTD_DCtx *z;
    rl_zstd_dict *dict;
};

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static rl_zstd_dict g_dict[DICTS];
static ZSTD_DCtx *g_spare[SPARE];
static int g_nspare;

bool rl_zstd_is_error(size_t r) { return ZSTD_isError(r) != 0; }

bool rl_zstd_room_error(size_t r) { return ZSTD_isError(r) && ZSTD_getErrorCode(r) == ZSTD_error_dstSize_tooSmall; }

static void dict_free(rl_zstd_dict *d)
{
    ZSTD_freeDDict(d->dd);
    free(d->ident);
    memset(d, 0, sizeof *d);
}

rl_zstd_dict *rl_zstd_dict_get(uint64_t key, const void *content, size_t size, uint32_t id, bool entropy,
                               const void *ident, size_t ident_size)
{
    pthread_mutex_lock(&g_lock);
    rl_zstd_dict *spot = NULL;
    for (int i = 0; i < DICTS; i++) {
        rl_zstd_dict *d = &g_dict[i];
        if (!d->dd) {
            if (!spot)
                spot = d;
            continue;
        }
        if (!d->live || d->key != key)
            continue;
        if (d->content == content && d->size == size && d->id == id && d->entropy == entropy &&
            d->ident_size == ident_size && !memcmp(d->ident, ident, ident_size)) {
            d->refs++;
            pthread_mutex_unlock(&g_lock);
            return d;
        }
        d->live = false;
        if (!d->refs) {
            dict_free(d);
            if (!spot)
                spot = d;
        }
    }
    if (!spot) {
        pthread_mutex_unlock(&g_lock);
        return NULL;
    }
    ZSTD_DDict *dd = ZSTD_createDDict_advanced(content, size, ZSTD_dlm_byRef,
                                               entropy ? ZSTD_dct_fullDict : ZSTD_dct_rawContent, ZSTD_defaultCMem);
    uint8_t *copy = malloc(ident_size ? ident_size : 1);
    if (!dd || !copy || ZSTD_getDictID_fromDDict(dd) != id) {
        ZSTD_freeDDict(dd);
        free(copy);
        pthread_mutex_unlock(&g_lock);
        return NULL;
    }
    memcpy(copy, ident, ident_size);
    *spot = (rl_zstd_dict){ key, content, size, id, entropy, copy, ident_size, dd, 1, true };
    pthread_mutex_unlock(&g_lock);
    return spot;
}

void rl_zstd_dict_put(rl_zstd_dict *d)
{
    if (!d)
        return;
    pthread_mutex_lock(&g_lock);
    if (--d->refs == 0 && !d->live)
        dict_free(d);
    pthread_mutex_unlock(&g_lock);
}

static ZSTD_DCtx *ctx_take(void)
{
    pthread_mutex_lock(&g_lock);
    ZSTD_DCtx *z = g_nspare ? g_spare[--g_nspare] : NULL;
    pthread_mutex_unlock(&g_lock);
    return z ? z : ZSTD_createDCtx();
}

static void ctx_give(ZSTD_DCtx *z)
{
    pthread_mutex_lock(&g_lock);
    if (g_nspare < SPARE) {
        g_spare[g_nspare++] = z;
        z = NULL;
    }
    pthread_mutex_unlock(&g_lock);
    ZSTD_freeDCtx(z);
}

size_t rl_zstd_decode_frames(void *dst, size_t room, const void *src, size_t n, rl_zstd_dict *d)
{
    ZSTD_DCtx *z = ctx_take();
    if (!z)
        return (size_t)-ZSTD_error_memory_allocation;
    size_t r = d ? ZSTD_decompress_usingDDict(z, dst, room, src, n, d->dd) : ZSTD_decompressDCtx(z, dst, room, src, n);
    ctx_give(z);
    return r;
}

int rl_zstd_frame_info(const void *src, size_t n, uint64_t *content)
{
    ZSTD_FrameHeader fh;
    *content = 0;
    if (ZSTD_getFrameHeader_advanced(&fh, src, n, ZSTD_f_zstd1) != 0)
        return RL_ZSTD_FRAME_BAD;
    if (fh.frameType == ZSTD_skippableFrame)
        return RL_ZSTD_FRAME_OK;
    if (fh.frameContentSize == ZSTD_CONTENTSIZE_UNKNOWN)
        return RL_ZSTD_FRAME_UNKNOWN_SIZE;
    *content = fh.frameContentSize;
    return RL_ZSTD_FRAME_OK;
}

rl_zstd_stream *rl_zstd_stream_begin(rl_zstd_dict *d)
{
    rl_zstd_stream *s = malloc(sizeof *s);
    ZSTD_DCtx *z = s ? ctx_take() : NULL;
    if (!z) {
        free(s);
        return NULL;
    }
    if (d) {
        pthread_mutex_lock(&g_lock);
        d->refs++;
        pthread_mutex_unlock(&g_lock);
    }
    ZSTD_decompressBegin_usingDDict(z, d ? d->dd : NULL);
    s->z = z;
    s->dict = d;
    return s;
}

size_t rl_zstd_stream_want(rl_zstd_stream *s) { return ZSTD_nextSrcSizeToDecompress(s->z); }

size_t rl_zstd_stream_piece(rl_zstd_stream *s, void *dst, size_t room, const void *src, size_t n)
{
    return ZSTD_decompressContinue(s->z, dst, room, src, n);
}

void rl_zstd_stream_end(rl_zstd_stream *s)
{
    if (!s)
        return;
    rl_zstd_dict_put(s->dict);
    ctx_give(s->z);
    free(s);
}
