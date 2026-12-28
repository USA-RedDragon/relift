#include "nvn_memory.h"
/**
 * @file nvn_cmd.c
 * @brief NVN2 command buffers: recording into relift's own command lists and
 * handing them to the queue at submit.
 *
 * A command buffer records each command proc as one entry: which proc and
 * its argument registers (x0 to x7, d0 to d7). The game's command and
 * control memory is accounted for (the game sizes and refills it through
 * the Get*Memory* procs and the memory callback) but never written.
 * EndRecording turns the entries recorded since BeginRecording into a
 * command set and returns its handle.
 */
#include "nvn_priv.h"
#include "nvn_sched.h"
#include "nvn_capture.h"
#include "vkf.h"
#include "nvn_async.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>

/** @brief Top bits of a command handle relift returns; the low bits index the set table. */
#define HANDLE_TAG 0x524c000000000000ull
#define HANDLE_INDEX(h) ((uint32_t)((h) & 0xffffffffu))
/** @brief Fallback packet size and the separate command-set overlap index granularity. */
#define NVN_CMD_BYTES 16u

uint64_t nvn_cmd_span(uint32_t n, uint64_t memory, uint64_t consumed)
{
    uint64_t span = (uint64_t)n * NVN_CMD_BYTES;
    if (memory) {
        uint64_t room = memory > consumed ? memory - consumed : 0;
        if (span > room)
            span = room;
    }
    return span;
}

typedef struct nvn_cmdbuf {
    nvn_obj o;
    uint64_t device;
    uint64_t cmd_pool, cmd_offset, cmd_size;
    uint64_t ctl_memory, ctl_size;
    uint64_t callback, callback_data;
    uint32_t row_stride, image_stride, recording_mode;
    uint64_t recording_epoch;
    bool recording;
    /** @brief The bytes of the added command memory the recordings since nvnCommandBufferAddCommandMemory took. */
    uint64_t consumed;
    uint64_t cmd_used, ctl_used;
    /** @brief cmd_used when the recording began: the bytes it wrote are what cmd_used grew by. */
    uint64_t used0;
    bool cmd_enabled, ctl_enabled, segment, descriptor;
    nvn_cmdset *record;
    uint32_t n, cap, hint;
    uint8_t *bytes;
    uint32_t nbytes, capbytes;
} nvn_cmdbuf;

static struct {
    pthread_mutex_t lock;
    nvn_cmdset **sets;
    uint32_t n, cap;
    /** @brief The sets alive, in no order (each knows its place), so a recording finds what it writes over without scanning every set made. */
    nvn_cmdset **liv;
    uint32_t nliv, capliv;
    /** @brief Who wrote over each ended set, by slot: the recording's buffer and first byte; for naming a handle called after. */
    struct { uint64_t buffer, start, span, vbuffer, vstart, vspan; uint32_t vn; } *tomb;
    uint64_t live, bytes, made, overwritten;
    /**
     * @brief The sets alive with command memory, by the page of their first byte (pool and start >> 12, hashed), so a
     * recording looks only at the pages it covers and those a set as long as the longest one alive could start on.
     */
    nvn_cmdset **index;
    uint32_t nindex, nindexed;
    /** @brief The most bytes any set ever covered (only grows: a bound on how far back an overlapping set starts). */
    uint64_t longest;
    bool index_failed;
} sets = { .lock = PTHREAD_MUTEX_INITIALIZER };

#define INDEX_PAGE 12u

/**
 * @brief A recording finds the sets it writes over through the index; otherwise by scanning
 * every set alive (tens of thousands in a 3D scene, under the lock every EndRecording takes).
 */
static int set_index_cache = -1;

static int set_index_on(void) { return set_index_cache != 0; }

void nvn_cmdset_index_force(int on) { set_index_cache = on; }

static uint32_t index_bucket(uint64_t pool, uint64_t page)
{
    uint64_t h = (pool * 0x9E3779B97F4A7C15ull) ^ (page * 0xC2B2AE3D27D4EB4Full);
    return (uint32_t)(h ^ (h >> 29)) & (sets.nindex - 1);
}

static void index_link(nvn_cmdset *s)
{
    nvn_cmdset **head = &sets.index[index_bucket(s->pool, s->start >> INDEX_PAGE)];
    s->inext = *head;
    if (*head)
        (*head)->iprev = &s->inext;
    s->iprev = head;
    *head = s;
}

static void index_unlink(nvn_cmdset *s)
{
    if (!s->iprev)
        return;
    *s->iprev = s->inext;
    if (s->inext)
        s->inext->iprev = s->iprev;
    s->inext = NULL;
    s->iprev = NULL;
    sets.nindexed--;
}

/** @brief Adds s to the index (sets.lock held), growing it to twice the sets indexed; false when out of memory. */
static bool index_add(nvn_cmdset *s)
{
    s->inext = NULL;
    s->iprev = NULL;
    if (!s->pool || !s->n)
        return true;
    if (sets.nindexed + 1 > sets.nindex / 2) {
        uint32_t n = sets.nindex ? sets.nindex * 2 : 4096;
        nvn_cmdset **v = calloc(n, sizeof *v);
        if (!v)
            return false;
        nvn_cmdset **old = sets.index;
        uint32_t nold = sets.nindex;
        sets.index = v;
        sets.nindex = n;
        for (uint32_t b = 0; b < nold; b++)
            for (nvn_cmdset *o = old[b], *next; o; o = next) {
                next = o->inext;
                index_link(o);
            }
        free(old);
    }
    index_link(s);
    sets.nindexed++;
    uint64_t len = (uint64_t)s->n * 16u;
    if (len > sets.longest)
        sets.longest = len;
    return true;
}

/**
 * @brief The set of a recording that made no commands: one shared set for all of them. It holds no bytes, so no recording
 * writes over it and nothing would ever end it; sharing keeps the games' empty recordings (thousands per second of play)
 * from piling up.
 */
static nvn_cmdset g_empty = { .refs = 1u << 30 };

/** @brief One returned array per power of two, 1K through 16K commands (under 4.2 MiB total).
 * The last replay holder may release it on a different thread from the next recorder. */
#define MOVE_MIN 1024u
#define MOVE_MAX 16384u
static _Atomic(nvn_cmdset *) spares[5];

static unsigned spare_index(uint32_t cap)
{
    unsigned i = 0;
    while (cap > MOVE_MIN) {
        cap >>= 1;
        i++;
    }
    return i;
}

static size_t set_bytes(const nvn_cmdset *s)
{
    return sizeof *s + (size_t)(s->capacity ? s->capacity : s->n) * sizeof(nvn_cmd) + s->nbytes;
}

void nvn_cmdset_hold(const nvn_cmdset *s)
{
    if (s)
        atomic_fetch_add(&((nvn_cmdset *)(uintptr_t)s)->refs, 1);
}

void nvn_cmdset_release(const nvn_cmdset *cs)
{
    nvn_cmdset *s = (nvn_cmdset *)(uintptr_t)cs;
    if (!s || atomic_fetch_sub(&s->refs, 1) != 1)
        return;
    if (s->capacity) {
        free(s->bytes);
        s = atomic_exchange(&spares[spare_index(s->capacity)], s);
    }
    free(s);
}

/** @brief Takes the set out of the table (sets.lock held), returning the table's hold for the caller to release. */
static nvn_cmdset *unlist_locked(uint32_t idx)
{
    nvn_cmdset *s = sets.sets[idx];
    if (s == &g_empty) {
        sets.sets[idx] = NULL;
        return NULL;
    }
    if (s) {
        sets.sets[idx] = NULL;
        index_unlink(s);
        sets.liv[s->livepos] = sets.liv[--sets.nliv];
        sets.liv[s->livepos]->livepos = s->livepos;
        sets.live--;
        sets.bytes -= set_bytes(s);
    }
    return s;
}

/**
 * @brief The recording that made s writes its bytes over the sets whose bytes overlap them, whichever buffer made
 * them: on the console their handles now name garbage, so they end here (runs still replaying one keep it until they
 * finish). sets.lock held; the ended sets are returned in *gone for the caller to release after unlocking.
 */
/** @brief Notes in o's tomb that s wrote over it: both sets' buffers and command memory. */
static void tomb_note(const nvn_cmdset *s, const nvn_cmdset *o)
{
    sets.tomb[o->slot].buffer = s->buffer;
    sets.tomb[o->slot].start = s->start;
    sets.tomb[o->slot].span = s->span;
    sets.tomb[o->slot].vbuffer = o->buffer;
    sets.tomb[o->slot].vstart = o->start;
    sets.tomb[o->slot].vspan = o->span;
    sets.tomb[o->slot].vn = o->n;
}

static uint32_t overwrite_locked(const nvn_cmdset *s, nvn_cmdset ***gone)
{
    uint32_t ngone = 0;
    uint64_t end = s->start + s->span;
    *gone = NULL;
    if (!s->pool || !s->span)
        return 0;
    if (sets.index && set_index_on()) {
        /* an overlapping set starts at most sets.longest bytes before s, so only those pages' buckets can hold one */
        uint64_t lo = s->start > sets.longest ? s->start - sets.longest : 0;
        for (uint64_t pg = lo >> INDEX_PAGE; pg <= (end - 1) >> INDEX_PAGE; pg++)
            for (nvn_cmdset *o = sets.index[index_bucket(s->pool, pg)], *next; o; o = next) {
                next = o->inext;
                /* a set holds its clamped span, as the scan below reads it: the model counts more bytes per command
                 * than the driver writes, and the memory the game gave the buffer bounds them */
                if (o == s || o->pool != s->pool || o->start >> INDEX_PAGE != pg || o->start >= end ||
                    o->start + o->span <= s->start)
                    continue;
                nvn_cmdset **g = realloc(*gone, (ngone + 1) * sizeof **gone);
                if (!g)
                    return ngone;
                *gone = g;
                tomb_note(s, o);
                (*gone)[ngone++] = unlist_locked(o->slot);
                sets.overwritten++;
            }
        return ngone;
    }
    for (uint32_t i = 0; i < sets.nliv;) {
        nvn_cmdset *o = sets.liv[i];
        if (o != s && o->pool == s->pool && o->start < end && o->start + o->span > s->start) {
            nvn_cmdset **g = realloc(*gone, (ngone + 1) * sizeof **gone);
            if (!g)
                return ngone;
            *gone = g;
            tomb_note(s, o);
            (*gone)[ngone++] = unlist_locked(o->slot);
            sets.overwritten++;
            continue;
        }
        i++;
    }
    return ngone;
}

bool nvn_cmdset_gone_note(uint64_t handle, char *out, size_t n)
{
    bool found = false;
    pthread_mutex_lock(&sets.lock);
    uint32_t i = HANDLE_INDEX(handle);
    if (i < sets.n && !sets.sets[i] && sets.tomb[i].start + 1) {
        snprintf(out, n,
                 "buffer 0x%llx recorded over its bytes at pool offset 0x%llx (+0x%llx); the set was buffer 0x%llx's, "
                 "%u commands at 0x%llx (+0x%llx)",
                 (unsigned long long)sets.tomb[i].buffer, (unsigned long long)sets.tomb[i].start,
                 (unsigned long long)sets.tomb[i].span, (unsigned long long)sets.tomb[i].vbuffer, sets.tomb[i].vn,
                 (unsigned long long)sets.tomb[i].vstart, (unsigned long long)sets.tomb[i].vspan);
        found = true;
    } else if (i >= sets.n) {
        snprintf(out, n, "only %u sets were made", sets.n);
        found = true;
    }
    pthread_mutex_unlock(&sets.lock);
    return found;
}

static int by_buffer(const void *a, const void *b)
{
    const nvn_cmdset *x = *(nvn_cmdset *const *)a, *y = *(nvn_cmdset *const *)b;
    return x->buffer != y->buffer ? (x->buffer < y->buffer ? -1 : 1) : x->pool != y->pool ? (x->pool < y->pool ? -1 : 1) : 0;
}

void nvn_cmdset_where(char *out, size_t n)
{
    out[0] = 0;
    pthread_mutex_lock(&sets.lock);
    nvn_cmdset **copy = sets.nliv ? malloc(sets.nliv * sizeof *copy) : NULL;
    if (copy) {
        memcpy(copy, sets.liv, sets.nliv * sizeof *copy);
        qsort(copy, sets.nliv, sizeof *copy, by_buffer);
        struct { uint64_t buffer, pool, lo, hi; uint32_t sets; uint64_t cmds; } top[4] = { { 0 } };
        for (uint32_t i = 0; i < sets.nliv;) {
            uint32_t j = i;
            uint64_t lo = ~0ull, hi = 0, cmds = 0;
            for (; j < sets.nliv && !by_buffer(&copy[i], &copy[j]); j++) {
                lo = copy[j]->start < lo ? copy[j]->start : lo;
                hi = copy[j]->start > hi ? copy[j]->start : hi;
                cmds += copy[j]->n;
            }
            uint32_t cnt = j - i;
            for (int t = 0; t < 4; t++)
                if (cnt > top[t].sets) {
                    for (int m = 3; m > t; m--)
                        top[m] = top[m - 1];
                    top[t].buffer = copy[i]->buffer;
                    top[t].pool = copy[i]->pool;
                    top[t].lo = lo;
                    top[t].hi = hi;
                    top[t].sets = cnt;
                    top[t].cmds = cmds;
                    break;
                }
            i = j;
        }
        size_t at = 0;
        for (int t = 0; t < 4 && top[t].sets && at < n; t++)
            at += (size_t)snprintf(out + at, n - at, "%sbuffer 0x%llx pool 0x%llx: %u sets, %llu commands, starts 0x%llx..0x%llx", t ? "; " : "",
                                   (unsigned long long)top[t].buffer, (unsigned long long)top[t].pool, top[t].sets,
                                   (unsigned long long)top[t].cmds, (unsigned long long)top[t].lo, (unsigned long long)top[t].hi);
        free(copy);
    }
    pthread_mutex_unlock(&sets.lock);
}

void nvn_cmdset_stats(uint64_t *live, uint64_t *bytes, uint64_t *made, uint64_t *overwritten)
{
    pthread_mutex_lock(&sets.lock);
    *live = sets.live;
    *bytes = sets.bytes;
    *made = sets.made;
    *overwritten = sets.overwritten;
    pthread_mutex_unlock(&sets.lock);
}

static nvn_cmdbuf *cb_of(rl_ctx *c) { return (nvn_cmdbuf *)nvn_obj_get(c->x[0], NVN_CMDBUF); }

const nvn_cmd *nvn_recording_storage(uint64_t buffer)
{
    nvn_cmdbuf *b = (nvn_cmdbuf *)nvn_obj_get(buffer, NVN_CMDBUF);
    return b && b->recording && b->record ? b->record->cmds : NULL;
}

static void cb_drop(nvn_obj *o)
{
    free(((nvn_cmdbuf *)o)->record);
    free(((nvn_cmdbuf *)o)->bytes);
}

/** @brief An argument of a recorded command that points at guest bytes the command buffer copies when it records. */
typedef struct nvn_snap_rule {
    uint32_t op;
    /** @brief The argument register holding the pointer. */
    uint8_t reg;
    /** @brief The register holding the element count, or 0xff for one element. */
    uint8_t count_reg;
    /** @brief Bytes per element; 0 for one NVNtextureView (snap_view). */
    uint16_t elem;
} nvn_snap_rule;

#define ONE 0xffu
#define VIEW 0u
static const nvn_snap_rule snap_rules[] = {
    { NVN_CMD_CLEAR_COLOR, 2, ONE, 16 },
    { NVN_CMD_CLEAR_COLORI, 2, ONE, 16 },
    { NVN_CMD_CLEAR_COLORUI, 2, ONE, 16 },
    { NVN_CMD_CLEAR_TEXTURE, 2, ONE, VIEW },
    { NVN_CMD_CLEAR_TEXTURE, 3, ONE, sizeof(nvn_region) },
    { NVN_CMD_CLEAR_TEXTURE, 4, ONE, 16 },
    { NVN_CMD_CLEAR_TEXTUREI, 2, ONE, VIEW },
    { NVN_CMD_CLEAR_TEXTUREI, 3, ONE, sizeof(nvn_region) },
    { NVN_CMD_CLEAR_TEXTUREI, 4, ONE, 16 },
    { NVN_CMD_CLEAR_TEXTUREUI, 2, ONE, VIEW },
    { NVN_CMD_CLEAR_TEXTUREUI, 3, ONE, sizeof(nvn_region) },
    { NVN_CMD_CLEAR_TEXTUREUI, 4, ONE, 16 },
    { NVN_CMD_CALL_COMMANDS, 2, 1, 8 },
    { NVN_CMD_BIND_UNIFORM_BUFFERS, 4, 3, 16 },
    { NVN_CMD_BIND_STORAGE_BUFFERS, 4, 3, 16 },
    { NVN_CMD_BIND_VERTEX_BUFFERS, 3, 2, 16 },
    { NVN_CMD_BIND_TRANSFORM_FEEDBACK_BUFFERS, 3, 2, 16 },
    { NVN_CMD_BIND_TEXTURES, 4, 3, 8 },
    { NVN_CMD_BIND_SEPARATE_TEXTURES, 4, 3, 8 },
    { NVN_CMD_BIND_SEPARATE_SAMPLERS, 4, 3, 8 },
    { NVN_CMD_BIND_IMAGES, 4, 3, 8 },
    { NVN_CMD_DRAW_TEXTURE, 2, ONE, 16 },
    { NVN_CMD_DRAW_TEXTURE, 3, ONE, 16 },
    { NVN_CMD_SET_VIEWPORTS, 3, 2, 16 },
    { NVN_CMD_UPDATE_UNIFORM_BUFFER, 5, 4, 1 },
    { NVN_CMD_PUSH_COMPUTE_CONSTANTS, 4, 3, 1 },
    { NVN_CMD_PUSH_GRAPHICS_CONSTANTS, 4, 3, 1 },
    { NVN_CMD_SET_SCISSORS, 3, 2, 16 },
    { NVN_CMD_SET_DEPTH_RANGES, 3, 2, 8 },
    { NVN_CMD_SET_VIEWPORT_SWIZZLES, 3, 2, 16 },
    { NVN_CMD_SET_INNER_TESSELLATION_LEVELS, 1, ONE, 8 },
    { NVN_CMD_SET_OUTER_TESSELLATION_LEVELS, 1, ONE, 16 },
    { NVN_CMD_SET_BLEND_COLOR, 1, ONE, 16 },
    { NVN_CMD_BIND_COVERAGE_MODULATION_TABLE, 1, ONE, 64 },
    { NVN_CMD_SHADING_RATE_IMAGE_PALETTE, 3, 2, 4 },
    { NVN_CMD_SET_RENDER_TARGETS, 2, 1, 8 },
    { NVN_CMD_SET_RENDER_TARGETS, 3, 1, 8 },
    { NVN_CMD_SET_RENDER_TARGETS, 5, ONE, VIEW },
    { NVN_CMD_BIND_BLEND_STATE, 1, ONE, 8 },
    { NVN_CMD_BIND_COLOR_STATE, 1, ONE, 4 },
    { NVN_CMD_BIND_CHANNEL_MASK_STATE, 1, ONE, 4 },
    { NVN_CMD_BIND_DEPTH_STENCIL_STATE, 1, ONE, 8 },
    { NVN_CMD_BIND_MULTISAMPLE_STATE, 1, ONE, 24 },
    { NVN_CMD_BIND_POLYGON_STATE, 1, ONE, 4 },
    { NVN_CMD_BIND_VERTEX_ATTRIB_STATE, 2, 1, 4 },
    { NVN_CMD_BIND_VERTEX_STREAM_STATE, 2, 1, 8 },
    { NVN_CMD_DOWNSAMPLE_TEXTURE_VIEW, 2, ONE, VIEW },
    { NVN_CMD_DOWNSAMPLE_TEXTURE_VIEW, 4, ONE, VIEW },
    { NVN_CMD_TILED_DOWNSAMPLE_TEXTURE_VIEW, 2, ONE, VIEW },
    { NVN_CMD_TILED_DOWNSAMPLE_TEXTURE_VIEW, 4, ONE, VIEW },
    { NVN_CMD_COPY_TEXTURE_TO_TEXTURE, 2, ONE, VIEW },
    { NVN_CMD_COPY_TEXTURE_TO_TEXTURE, 3, ONE, sizeof(nvn_region) },
    { NVN_CMD_COPY_TEXTURE_TO_TEXTURE, 5, ONE, VIEW },
    { NVN_CMD_COPY_TEXTURE_TO_TEXTURE, 6, ONE, sizeof(nvn_region) },
    { NVN_CMD_COPY_BUFFER_TO_TEXTURE, 3, ONE, VIEW },
    { NVN_CMD_COPY_BUFFER_TO_TEXTURE, 4, ONE, sizeof(nvn_region) },
    { NVN_CMD_COPY_TEXTURE_TO_BUFFER, 2, ONE, VIEW },
    { NVN_CMD_COPY_TEXTURE_TO_BUFFER, 3, ONE, sizeof(nvn_region) },
    { NVN_CMD_EVALUATE_DLSS, 2, ONE, NVN_DLSS_PARAMS_BYTES },
    { NVN_CMD_CUDA_LAUNCH, 3, 4, 1 },
};
#undef VIEW
#undef ONE

static bool snap_data(nvn_cmdbuf *b, const uint8_t *data, uint64_t n, uint64_t *out)
{
    uint64_t size = n;
    n = (n + 7) & ~7ull;
    if (n > 0x10000 || b->nbytes + n > 0x7fffffffu)
        return false;
    if (b->nbytes + n > b->capbytes) {
        uint32_t cap = b->capbytes ? b->capbytes : 1024;
        while (cap < b->nbytes + n)
            cap *= 2;
        uint8_t *nb = realloc(b->bytes, cap);
        if (!nb)
            return false;
        b->bytes = nb;
        b->capbytes = cap;
    }
    if (size)
        memcpy(b->bytes + b->nbytes, data, size);
    if (size != n)
        memset(b->bytes + b->nbytes + size, 0, n - size);
    *out = NVN_SNAP | b->nbytes;
    b->nbytes += (uint32_t)n;
    return true;
}

static bool snap(nvn_cmdbuf *b, const uint8_t *mem, uint64_t addr, uint64_t size, uint64_t *out)
{
    if (addr)
        return snap_data(b, mem + addr, size, out);
    *out = 0;
    return true;
}

const void *nvn_cmd_bytes(const nvn_cmdset *s, uint64_t v)
{
    if (!(v & NVN_SNAP))
        return NULL;
    uint64_t off = v & ~NVN_SNAP;
    return off < s->nbytes ? s->bytes + off : NULL;
}

static uint64_t not_cb(rl_ctx *c, const char *proc)
{
    return (uint64_t)rl_guest_fatal(c, "nvn", "%s on 0x%llx, not a command buffer", proc, (unsigned long long)c->x[0]);
}

/** @brief nvnCommandBufferInitialize(NVNcommandBuffer *, NVNdevice *): NVNboolean. */
uint64_t nvnh_nvnCommandBufferInitialize(rl_ctx *c, const uint8_t *mem)
{
    (void)mem;
    nvn_cmdbuf *b = (nvn_cmdbuf *)nvn_obj_new(c->x[0], NVN_CMDBUF, sizeof *b);
    if (b) {
        b->device = c->x[1];
        b->cmd_enabled = b->ctl_enabled = true;
        b->o.drop = cb_drop;
    }
    c->x[0] = nvn_obj_publish((nvn_obj *)b) != NULL;
    return nvn_ret(c);
}

/** @brief nvnCommandBufferFinalize(NVNcommandBuffer *). */
uint64_t nvnh_nvnCommandBufferFinalize(rl_ctx *c, const uint8_t *mem)
{
    (void)mem;
    nvn_obj_free(nvn_obj_get(c->x[0], NVN_CMDBUF));
    return nvn_ret(c);
}

/**
 * The NVN1 and NVN2 drivers reserve the last 16 control bytes for a link to the next arena.
 * The getters include this space. Both call back with (buffer, event, minimum bytes, data):
 * command event 0 asks for at least 512, control event 1 for at least 256 including the link.
 * No set-table or object lock may span a guest call. AddCommandMemory can itself need control
 * memory, so save the interrupted proc's arguments on this stack, not in the command buffer.
 */
static int reserve_memory(rl_ctx *c, const uint8_t *mem, nvn_cmdbuf *b, bool control, uint64_t need)
{
    uint64_t room = control ? b->ctl_size - b->ctl_used : b->cmd_size - b->cmd_used;
    if (control)
        need += 16;
    if (room >= need || !b->callback || !(control ? b->ctl_enabled : b->cmd_enabled))
        return RL_OK;
    uint64_t minimum = control ? 256 : 512;
    uint64_t args[] = { c->x[0], control, need > minimum ? need : minimum, b->callback_data };
    uint64_t x[8];
    rl_v128 v[8];
    memcpy(x, c->x, sizeof x);
    memcpy(v, c->v, sizeof v);
    uint64_t serial = b->o.serial, epoch = b->recording_epoch;
    int rc = nvn_guest_call(c, mem, b->callback, args, 4, NULL);
    if (rc != RL_OK)
        return rc;
    memcpy(c->x, x, sizeof x);
    memcpy(c->v, v, sizeof v);
    nvn_cmdbuf *live = cb_of(c);
    if (!live || live->o.serial != serial)
        return rl_guest_fatal(c, "nvn", "memory callback destroyed its command buffer");
    if (live->recording_epoch != epoch)
        return rl_guest_fatal(c, "nvn", "memory callback replaced its command recording");
    room = control ? live->ctl_size - live->ctl_used : live->cmd_size - live->cmd_used;
    if (room < need)
        return rl_guest_fatal(c, "nvn", "memory callback supplied too little %s memory", control ? "control" : "command");
    return RL_OK;
}

/** A missing or disabled callback leaves the host recording usable, but cannot grow the guest arena. */
static int control_record(rl_ctx *c, const uint8_t *mem, nvn_cmdbuf *b, uint64_t bytes)
{
    int rc = reserve_memory(c, mem, b, true, bytes);
    if (rc != RL_OK)
        return rc;
    uint64_t room = b->ctl_size - b->ctl_used;
    b->ctl_used += bytes < room ? bytes : room;
    return RL_OK;
}

/** A run of command words closes into an eight-byte header followed by 24-byte segment descriptors. */
static int close_segment(rl_ctx *c, const uint8_t *mem, nvn_cmdbuf *b)
{
    if (!b->segment)
        return RL_OK;
    int rc = reserve_memory(c, mem, b, true, 32);
    if (rc != RL_OK)
        return rc;
    uint64_t bytes = b->descriptor ? 24 : 32, room = b->ctl_size - b->ctl_used;
    b->ctl_used += bytes < room ? bytes : room;
    b->descriptor = true;
    b->segment = false;
    return RL_OK;
}

/** @brief nvnCommandBufferSetCommandMemoryCallbackEnabled(NVNcommandBuffer *, NVNboolean). */
uint64_t nvnh_nvnCommandBufferSetCommandMemoryCallbackEnabled(rl_ctx *c, const uint8_t *mem)
{
    (void)mem;
    nvn_cmdbuf *b = cb_of(c);
    if (!b)
        return not_cb(c, "nvnCommandBufferSetCommandMemoryCallbackEnabled");
    b->cmd_enabled = (uint8_t)c->x[1] != 0;
    return nvn_ret(c);
}

/** @brief nvnCommandBufferSetControlMemoryCallbackEnabled(NVNcommandBuffer *, NVNboolean). */
uint64_t nvnh_nvnCommandBufferSetControlMemoryCallbackEnabled(rl_ctx *c, const uint8_t *mem)
{
    (void)mem;
    nvn_cmdbuf *b = cb_of(c);
    if (!b)
        return not_cb(c, "nvnCommandBufferSetControlMemoryCallbackEnabled");
    b->ctl_enabled = (uint8_t)c->x[1] != 0;
    return nvn_ret(c);
}

/** @brief nvnCommandBufferAddCommandMemory(NVNcommandBuffer *, const NVNmemoryPool *, ptrdiff_t offset, size_t size). */
uint64_t nvnh_nvnCommandBufferAddCommandMemory(rl_ctx *c, const uint8_t *mem)
{
    (void)mem;
    nvn_cmdbuf *b = cb_of(c);
    if (!b)
        return not_cb(c, "nvnCommandBufferAddCommandMemory");
    int rc = close_segment(c, mem, b);
    if (rc != RL_OK)
        return (uint64_t)rc;
    b->cmd_used = 0;
    b->cmd_pool = c->x[1];
    b->cmd_offset = c->x[2];
    b->cmd_size = c->x[3];
    b->consumed = 0;
    return nvn_ret(c);
}

/** @brief nvnCommandBufferAddControlMemory(NVNcommandBuffer *, void *memory, size_t size). */
uint64_t nvnh_nvnCommandBufferAddControlMemory(rl_ctx *c, const uint8_t *mem)
{
    (void)mem;
    nvn_cmdbuf *b = cb_of(c);
    if (!b)
        return not_cb(c, "nvnCommandBufferAddControlMemory");
    b->ctl_used = 0;
    b->descriptor = false;
    b->ctl_memory = c->x[1];
    b->ctl_size = c->x[2];
    return nvn_ret(c);
}

/** @brief nvnCommandBufferGetCommandMemorySize(const NVNcommandBuffer *). */
uint64_t nvnh_nvnCommandBufferGetCommandMemorySize(rl_ctx *c, const uint8_t *mem)
{
    (void)mem;
    nvn_cmdbuf *b = cb_of(c);
    c->x[0] = b ? b->cmd_size : 0;
    return nvn_ret(c);
}

/** @brief nvnCommandBufferGetCommandMemoryUsed(const NVNcommandBuffer *). */
uint64_t nvnh_nvnCommandBufferGetCommandMemoryUsed(rl_ctx *c, const uint8_t *mem)
{
    (void)mem;
    nvn_cmdbuf *b = cb_of(c);
    c->x[0] = b ? b->cmd_used : 0;
    return nvn_ret(c);
}

/** @brief nvnCommandBufferGetCommandMemoryFree(const NVNcommandBuffer *): the memory added, less what the commands use. */
uint64_t nvnh_nvnCommandBufferGetCommandMemoryFree(rl_ctx *c, const uint8_t *mem)
{
    (void)mem;
    nvn_cmdbuf *b = cb_of(c);
    c->x[0] = b ? b->cmd_size - b->cmd_used : 0;
    return nvn_ret(c);
}

/** @brief nvnCommandBufferGetControlMemorySize(const NVNcommandBuffer *). */
uint64_t nvnh_nvnCommandBufferGetControlMemorySize(rl_ctx *c, const uint8_t *mem)
{
    (void)mem;
    nvn_cmdbuf *b = cb_of(c);
    c->x[0] = b ? b->ctl_size : 0;
    return nvn_ret(c);
}

/** @brief nvnCommandBufferGetControlMemoryUsed(const NVNcommandBuffer *). */
uint64_t nvnh_nvnCommandBufferGetControlMemoryUsed(rl_ctx *c, const uint8_t *mem)
{
    (void)mem;
    nvn_cmdbuf *b = cb_of(c);
    c->x[0] = b ? b->ctl_used : 0;
    return nvn_ret(c);
}

/** @brief nvnCommandBufferGetControlMemoryFree(const NVNcommandBuffer *). */
uint64_t nvnh_nvnCommandBufferGetControlMemoryFree(rl_ctx *c, const uint8_t *mem)
{
    (void)mem;
    nvn_cmdbuf *b = cb_of(c);
    c->x[0] = b ? b->ctl_size - b->ctl_used : 0;
    return nvn_ret(c);
}

/** @brief nvnCommandBufferSetMemoryCallback(NVNcommandBuffer *, PFNNVNCOMMANDBUFFERMEMORYCALLBACKPROC). */
uint64_t nvnh_nvnCommandBufferSetMemoryCallback(rl_ctx *c, const uint8_t *mem)
{
    (void)mem;
    nvn_cmdbuf *b = cb_of(c);
    if (!b)
        return not_cb(c, "nvnCommandBufferSetMemoryCallback");
    b->callback = c->x[1];
    return nvn_ret(c);
}

/** @brief nvnCommandBufferSetMemoryCallbackData(NVNcommandBuffer *, void *). */
uint64_t nvnh_nvnCommandBufferSetMemoryCallbackData(rl_ctx *c, const uint8_t *mem)
{
    (void)mem;
    nvn_cmdbuf *b = cb_of(c);
    if (!b)
        return not_cb(c, "nvnCommandBufferSetMemoryCallbackData");
    b->callback_data = c->x[1];
    return nvn_ret(c);
}

/**
 * @brief nvnCommandBufferGetMemoryCallback(const NVNcommandBuffer *): the callback nvnCommandBufferSetMemoryCallback
 * gave. The driver returns a word of the command buffer object (a one-load getter in every NVN1 and NVN2 driver
 * read) that its own setter fills; the layer keeps the callback in its record of the command buffer instead, so the
 * driver's word is never written. 0 before any is set, as in a driver-initialized command buffer.
 */
uint64_t nvnh_nvnCommandBufferGetMemoryCallback(rl_ctx *c, const uint8_t *mem)
{
    (void)mem;
    nvn_cmdbuf *b = cb_of(c);
    if (!b)
        return not_cb(c, "nvnCommandBufferGetMemoryCallback");
    c->x[0] = b->callback;
    return nvn_ret(c);
}

/** @brief nvnCommandBufferGetMemoryCallbackData(const NVNcommandBuffer *): the pointer nvnCommandBufferSetMemoryCallbackData gave. */
uint64_t nvnh_nvnCommandBufferGetMemoryCallbackData(rl_ctx *c, const uint8_t *mem)
{
    (void)mem;
    nvn_cmdbuf *b = cb_of(c);
    if (!b)
        return not_cb(c, "nvnCommandBufferGetMemoryCallbackData");
    c->x[0] = b->callback_data;
    return nvn_ret(c);
}

/**
 * @brief nvnCommandBufferIsRecording(const NVNcommandBuffer *): NVNboolean. The driver returns a byte its own
 * nvnCommandBufferBeginRecording sets and nvnCommandBufferEndRecording clears; both are the layer's, which keeps
 * the state in its record of the command buffer.
 */
uint64_t nvnh_nvnCommandBufferIsRecording(rl_ctx *c, const uint8_t *mem)
{
    (void)mem;
    nvn_cmdbuf *b = cb_of(c);
    if (!b)
        return not_cb(c, "nvnCommandBufferIsRecording");
    c->x[0] = b->recording;
    return nvn_ret(c);
}

/**
 * @brief nvnCommandBufferSetCopyRowStride(NVNcommandBuffer *, ptrdiff_t):
 * the bytes between rows of the buffer side of later buffer and texture
 * copies, 0 for rows packed tight. As in the driver, where it is one store
 * into the command buffer object that BeginRecording leaves alone, it is
 * state of the command buffer, not a command: each copy takes the value
 * current when it is recorded.
 */
uint64_t nvnh_nvnCommandBufferSetCopyRowStride(rl_ctx *c, const uint8_t *mem)
{
    (void)mem;
    nvn_cmdbuf *b = cb_of(c);
    if (!b)
        return not_cb(c, "nvnCommandBufferSetCopyRowStride");
    b->row_stride = (uint32_t)c->x[1];
    return nvn_ret(c);
}

/** @brief nvnCommandBufferSetCopyImageStride(NVNcommandBuffer *, ptrdiff_t): as SetCopyRowStride, between layers. */
uint64_t nvnh_nvnCommandBufferSetCopyImageStride(rl_ctx *c, const uint8_t *mem)
{
    (void)mem;
    nvn_cmdbuf *b = cb_of(c);
    if (!b)
        return not_cb(c, "nvnCommandBufferSetCopyImageStride");
    b->image_stride = (uint32_t)c->x[1];
    return nvn_ret(c);
}

/** @brief nvnCommandBufferGetCopyRowStride(const NVNcommandBuffer *). */
uint64_t nvnh_nvnCommandBufferGetCopyRowStride(rl_ctx *c, const uint8_t *mem)
{
    (void)mem;
    nvn_cmdbuf *b = cb_of(c);
    if (!b)
        return not_cb(c, "nvnCommandBufferGetCopyRowStride");
    c->x[0] = (uint64_t)(int64_t)(int32_t)b->row_stride;
    return nvn_ret(c);
}

/** @brief nvnCommandBufferGetCopyImageStride(const NVNcommandBuffer *). */
uint64_t nvnh_nvnCommandBufferGetCopyImageStride(rl_ctx *c, const uint8_t *mem)
{
    (void)mem;
    nvn_cmdbuf *b = cb_of(c);
    if (!b)
        return not_cb(c, "nvnCommandBufferGetCopyImageStride");
    c->x[0] = (uint64_t)(int64_t)(int32_t)b->image_stride;
    return nvn_ret(c);
}

/** @brief nvnCommandBufferSetRecordingMode(NVNcommandBuffer *, mode). */
uint64_t nvnh_nvnCommandBufferSetRecordingMode(rl_ctx *c, const uint8_t *mem)
{
    (void)mem;
    nvn_cmdbuf *b = cb_of(c);
    if (!b)
        return not_cb(c, "nvnCommandBufferSetRecordingMode");
    b->recording_mode = (uint32_t)c->x[1];
    return nvn_ret(c);
}

/** @brief nvnCommandBufferBeginRecording(NVNcommandBuffer *). */
uint64_t nvnh_nvnCommandBufferBeginRecording(rl_ctx *c, const uint8_t *mem)
{
    (void)mem;
    nvn_cmdbuf *b = cb_of(c);
    if (!b)
        return not_cb(c, "nvnCommandBufferBeginRecording");
    b->recording_epoch++;
    b->recording = true;
    b->descriptor = b->segment = false;
    b->used0 = b->cmd_used;
    int rc = control_record(c, mem, b, 16);
    if (rc != RL_OK)
        return (uint64_t)rc;
    b->n = 0;
    b->nbytes = 0;
    return nvn_ret(c);
}

bool nvn_set_log_on(void);

/** @brief RELIFT_NVN_SET_LOG=1: a log line when a command set ends recording and when it is submitted, to read how long a set waits between. */
bool nvn_set_log_on(void)
{
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("RELIFT_NVN_SET_LOG");
        on = e && *e == '1';
    }
    return on;
}

/** @brief nvnCommandBufferEndRecording(NVNcommandBuffer *): NVNcommandHandle. */
uint64_t nvnh_nvnCommandBufferEndRecording(rl_ctx *c, const uint8_t *mem)
{
    (void)mem;
    nvn_cmdbuf *b = cb_of(c);
    if (!b)
        return not_cb(c, "nvnCommandBufferEndRecording");
    if (!b->recording) {
        int rc = nvn_debug_error(c, mem, b->device, 1, "EndRecording without BeginRecording");
        if (rc != RL_OK)
            return (uint64_t)rc;
        c->x[0] = 0;
        return nvn_ret(c);
    }
    int rc = close_segment(c, mem, b);
    if (rc == RL_OK)
        rc = control_record(c, mem, b, 8);
    if (rc != RL_OK)
        return (uint64_t)rc;
    bool empty = !b->n && !b->nbytes;
    /* Hand a full recording to the table. Compact small or sparse sets instead of keeping
     * an entire large recorder alive for the lifetime of a short command handle. */
    static _Thread_local int enabled = -1;
    static _Thread_local int8_t is_ab = -1;
    bool move = b->n >= MOVE_MIN && b->cap <= MOVE_MAX && b->n > b->cap / 2 &&
                nvn_flag_on("RELIFT_NVN_MOVE_RECORDING", &enabled, &is_ab);
    nvn_cmdset *s = empty ? &g_empty : b->record;
    if (!empty && !move)
        s = malloc(sizeof *s + (size_t)b->n * sizeof(nvn_cmd) + b->nbytes);
    if (!s)
        return (uint64_t)rl_guest_fatal(c, "nvn", "out of memory for a command set of %u commands", b->n);
    if (!empty) {
        atomic_init(&s->refs, 1);
        s->pool = b->cmd_size ? b->cmd_pool : 0;
        s->start = b->cmd_offset + b->consumed;
        s->span = nvn_cmd_span(b->n, b->cmd_size, b->consumed);
        /* The bytes the driver wrote are the command memory the recording used (a refill during it restarted the count),
         * not 16 a command: a setter is 4. The model's span ended neighbours whose bytes were never touched (oot-ab 12/13). */
        if (b->cmd_size) {
            uint64_t wrote = b->cmd_used >= b->used0 ? b->cmd_used - b->used0 : b->cmd_used;
            if (wrote < s->span)
                s->span = wrote;
        }
        s->buffer = c->x[0];
        s->n = b->n;
        s->nbytes = b->nbytes;
        s->capacity = move ? b->cap : 0;
        if (move) {
            s->bytes = b->bytes;
            b->bytes = NULL;
            b->capbytes = 0;
            b->hint = b->cap;
            b->record = NULL;
            b->cap = 0;
        } else {
            s->bytes = (uint8_t *)(s->cmds + b->n);
            if (b->n)
                memcpy(s->cmds, b->record->cmds, (size_t)b->n * sizeof(nvn_cmd));
            if (b->nbytes)
                memcpy(s->bytes, b->bytes, b->nbytes);
        }
    }
    b->recording_epoch++;
    b->recording = false;
    b->consumed += empty ? 0 : s->span;
    b->n = 0;
    b->nbytes = 0;
    pthread_mutex_lock(&sets.lock);
    if (sets.n == sets.cap) {
        uint32_t cap = sets.cap ? sets.cap * 2 : 256;
        nvn_cmdset **ns = realloc(sets.sets, cap * sizeof *ns);
        if (ns)
            sets.sets = ns;
        void *nt = ns ? realloc(sets.tomb, cap * sizeof *sets.tomb) : NULL;
        if (nt)
            sets.tomb = nt;
        if (!ns || !nt) {
            pthread_mutex_unlock(&sets.lock);
            if (!empty)
                nvn_cmdset_release(s);
            return (uint64_t)rl_guest_fatal(c, "nvn", "out of memory for command sets");
        }
        sets.cap = cap;
    }
    if (sets.nliv == sets.capliv) {
        uint32_t cap = sets.capliv ? sets.capliv * 2 : 256;
        nvn_cmdset **nl = realloc(sets.liv, cap * sizeof *nl);
        if (!nl) {
            pthread_mutex_unlock(&sets.lock);
            if (!empty)
                nvn_cmdset_release(s);
            return (uint64_t)rl_guest_fatal(c, "nvn", "out of memory for command sets");
        }
        sets.liv = nl;
        sets.capliv = cap;
    }
    uint32_t idx = sets.n++;
    sets.sets[idx] = s;
    sets.tomb[idx].start = ~0ull;
    nvn_cmdset **gone = NULL;
    uint32_t ngone = 0;
    if (!empty) {
        s->slot = idx;
        s->livepos = sets.nliv;
        sets.liv[sets.nliv++] = s;
        /* an index that cannot grow is dropped for good: the scan of every live set gives the same answer */
        if (!sets.index_failed && !index_add(s)) {
            for (uint32_t i = 0; i < sets.nliv; i++) {
                sets.liv[i]->inext = NULL;
                sets.liv[i]->iprev = NULL;
            }
            free(sets.index);
            sets.index = NULL;
            sets.nindex = sets.nindexed = 0;
            sets.index_failed = true;
        }
        ngone = overwrite_locked(s, &gone);
        sets.live++;
        sets.bytes += set_bytes(s);
    }
    sets.made++;
    pthread_mutex_unlock(&sets.lock);
    for (uint32_t i = 0; i < ngone; i++)
        nvn_cmdset_release(gone[i]);
    free(gone);
    if (nvn_set_log_on())
        rl_log(RL_LOG_INFO, "nvn", "set %u ended at %.3f ms (%u commands)", idx, (double)rl_clock_ns() / 1e6, s->n);
    c->x[0] = HANDLE_TAG | idx;
    return nvn_ret(c);
}

/** Reserve the driver's worst-case packet, then advance only by the words it actually emits. */
static int command_words(rl_ctx *c, const uint8_t *mem, nvn_cmdbuf *b, uint64_t reserve, uint64_t bytes)
{
    int rc = reserve_memory(c, mem, b, false, reserve);
    if (rc != RL_OK)
        return rc;
    uint64_t room = b->cmd_size - b->cmd_used;
    b->cmd_used += bytes < room ? bytes : room;
    b->segment |= bytes != 0;
    return RL_OK;
}

/**
 * Packet lengths from the NVN1 and NVN2 write-pointer increments, not sizeof(nvn_cmd).
 * For example a stencil setter checks space for both faces but emits one word per selected face.
 * NVN2 brackets a clear with recording-mode words; NVN1 checks 14 words and writes 12.
 */
static int account_command(rl_ctx *c, const uint8_t *mem, nvn_cmdbuf *b, uint32_t op, const uint64_t *x)
{
    uint64_t bytes;
    switch (op) {
    case NVN_CMD_SET_STENCIL_REF:
    case NVN_CMD_SET_STENCIL_MASK:
    case NVN_CMD_SET_STENCIL_VALUE_MASK:
        return command_words(c, mem, b, 8, 4 * ((x[1] & 1) + ((x[1] >> 1) & 1)));
    case NVN_CMD_CLEAR_COLOR:
    case NVN_CMD_CLEAR_COLORI:
    case NVN_CMD_CLEAR_COLORUI: {
        if (nvn_generation() == 1)
            return command_words(c, mem, b, 56, 48);
        uint64_t mode = b->recording_mode <= 4 ? 4 : 0;
        int rc = command_words(c, mem, b, 4, mode);
        if (rc == RL_OK)
            rc = command_words(c, mem, b, 48, 48);
        return rc == RL_OK ? command_words(c, mem, b, 4, mode) : rc;
    }
    case NVN_CMD_DISPATCH_COMPUTE:
    case NVN_CMD_DISPATCH_COMPUTE_INDIRECT: {
        int rc = close_segment(c, mem, b);
        if (rc != RL_OK)
            return rc;
        b->descriptor = false;
        return control_record(c, mem, b, 16);
    }
    case NVN_CMD_RESOLVE_DEPTH_BUFFER:
        return command_words(c, mem, b, 196, 4);
    case NVN_CMD_SET_SUBPIXEL_PRECISION_BIAS:
        bytes = 16 * 4;
        break;
    case NVN_CMD_SET_PATCH_SIZE:
    case NVN_CMD_SET_RASTERIZER_DISCARD:
        bytes = 4;
        break;
    case NVN_CMD_SET_DEPTH_CLAMP:
    case NVN_CMD_SET_ALPHA_REF:
        bytes = 8;
        break;
    case NVN_CMD_SET_LINE_WIDTH:
    case NVN_CMD_SET_POINT_SIZE:
    case NVN_CMD_SET_PRIMITIVE_RESTART:
        bytes = 12;
        break;
    case NVN_CMD_SET_BLEND_COLOR:
    case NVN_CMD_SET_SAMPLE_MASK:
    case NVN_CMD_BIND_STORAGE_BUFFER:
        bytes = 20;
        break;
    case NVN_CMD_DRAW_ELEMENTS:
    case NVN_CMD_BIND_VERTEX_BUFFER:
        bytes = 24;
        break;
    case NVN_CMD_DRAW_ARRAYS_INSTANCED:
        return command_words(c, mem, b, 32, (uint32_t)x[4] ? 28 : 24);
    case NVN_CMD_DRAW_ELEMENTS_INSTANCED:
        return command_words(c, mem, b, 52, (uint32_t)(x[5] | x[6]) ? 48 : 44);
    case NVN_CMD_SET_DEPTH_BOUNDS:
        return command_words(c, mem, b, 16, (uint8_t)x[1] ? 16 : 4);
    case NVN_CMD_DRAW_TEXTURE:
        return nvn_generation() == 1 ? command_words(c, mem, b, 208, 176) : command_words(c, mem, b, 188, 188);
    case NVN_CMD_DRAW_ARRAYS:
        bytes = 16;
        break;
    default:
        /* Keep the prior estimate for packets whose encoding depends on other driver state. */
        bytes = NVN_CMD_BYTES;
        break;
    }
    return command_words(c, mem, b, bytes, bytes);
}

static bool snap_arg(nvn_cmdbuf *b, const uint8_t *mem, const nvn_cmdset *owned,
                     uint64_t value, uint64_t size, uint64_t *out)
{
    if (!owned || !value)
        return snap(b, mem, value, size, out);
    uint64_t offset = value & ~NVN_SNAP;
    if (!(value & NVN_SNAP) || offset > owned->nbytes || size > owned->nbytes - offset)
        return false;
    return snap_data(b, size ? owned->bytes + offset : NULL, size, out);
}

/** @brief snap_arg of one NVNtextureView: from the guest, its bytes as nvn_view_take reads them. */
static bool snap_view(nvn_cmdbuf *b, const uint8_t *mem, const nvn_cmdset *owned, uint64_t value, uint64_t *out)
{
    if (owned || !value)
        return snap_arg(b, mem, owned, value, NVN_VIEW_BYTES, out);
    uint8_t view[NVN_VIEW_BYTES];
    nvn_view_take(mem, value, view);
    return snap_data(b, view, sizeof view, out);
}

static int append_command(rl_ctx *c, const uint8_t *mem, nvn_cmdbuf *b, nvn_cmd packet, const nvn_cmdset *owned)
{
    uint32_t op = packet.op;
    int rc = account_command(c, mem, b, op, packet.x);
    if (rc != RL_OK)
        return rc;
    if (b->n == b->cap) {
        uint32_t cap = b->cap ? b->cap * 2 : 64;
        nvn_cmdset *nc = NULL;
        if (!b->cap && b->hint) {
            cap = b->hint;
            nc = atomic_exchange(&spares[spare_index(cap)], NULL);
        }
        if (!nc && cap)
            nc = realloc(b->record, sizeof *nc + (size_t)cap * sizeof(nvn_cmd));
        if (!nc)
            return rl_guest_fatal(c, "nvn", "out of memory recording %s", nvn_cmd_name(op));
        b->record = nc;
        b->cap = cap;
    }
    if (!owned) {
        if (op == NVN_CMD_WAIT_EVENT || op == NVN_CMD_SIGNAL_EVENT)
            packet.x[1] = nvn_event_word(packet.x[1]);
        if (op == NVN_CMD_COPY_BUFFER_TO_TEXTURE || op == NVN_CMD_COPY_TEXTURE_TO_BUFFER) {
            packet.x[NVN_COPY_ROW_STRIDE_ARG] = b->row_stride;
            packet.x[NVN_COPY_IMAGE_STRIDE_ARG] = b->image_stride;
        }
    } else if (op == NVN_CMD_DEBUG && packet.x[2]) {
        const char *text = nvn_cmd_bytes(owned, packet.x[2]);
        const char *end = text ? memchr(text, 0, owned->nbytes - (packet.x[2] & ~NVN_SNAP)) : NULL;
        if (!end || !snap_arg(b, mem, owned, packet.x[2], (uint64_t)(end - text) + 1, &packet.x[2]))
            return rl_guest_fatal(c, "nvn", "CopyCommands: invalid saved debug label");
    }
    for (size_t i = 0; i < sizeof snap_rules / sizeof snap_rules[0]; i++) {
        const nvn_snap_rule *r = &snap_rules[i];
        if (r->op != op)
            continue;
        uint64_t count = r->count_reg == 0xffu ? 1 : (uint64_t)(uint32_t)packet.x[r->count_reg];
        uint64_t elem = r->elem ? r->elem : NVN_VIEW_BYTES;
        bool kept = r->elem ? snap_arg(b, mem, owned, packet.x[r->reg], count * elem, &packet.x[r->reg])
                            : snap_view(b, mem, owned, packet.x[r->reg], &packet.x[r->reg]);
        if (!kept)
            return rl_guest_fatal(c, "nvn", "%s: cannot keep %llu bytes of argument %u", nvn_cmd_name(op),
                                  (unsigned long long)(count * elem), r->reg);
    }
    uint64_t list = 0;
    uint32_t views = 0;
    if (op == NVN_CMD_SET_RENDER_TARGETS) {
        list = packet.x[3];
        views = (uint32_t)packet.x[1];
    } else if (op == NVN_CMD_EVALUATE_DLSS) {
        list = packet.x[2];
        views = NVN_DLSS_PARAM_TEXTURES;
    }
    if (list & NVN_SNAP)
        for (uint32_t i = 0; i < views; i++) {
            uint64_t at = (list & ~NVN_SNAP) + (op == NVN_CMD_SET_RENDER_TARGETS ? 8u * i : nvn_dlss_texture_offsets[i] + 8u);
            uint64_t view, saved;
            memcpy(&view, b->bytes + at, sizeof view);
            if (!snap_view(b, mem, owned, view, &saved))
                return rl_guest_fatal(c, "nvn", "%s: cannot keep texture view %u", nvn_cmd_name(op), i);
            memcpy(b->bytes + at, &saved, sizeof saved);
        }
    b->record->cmds[b->n++] = packet;
    nvn_stats_cmd(op, NVN_STATS_REC);
    return RL_OK;
}

uint64_t nvn_cmd_record(rl_ctx *c, const uint8_t *mem, uint32_t op)
{
    if (op == NVN_CMD_EVALUATE_DLSS && nvn_dlss_game())
        return nvn_dlss_evaluate(c, mem);
    if (op == NVN_CMD_BIND_PROGRAM)
        nvn_program_bound(c->x[1]);
    nvn_cmdbuf *b = cb_of(c);
    if (!b)
        return not_cb(c, nvn_cmd_name(op));
    nvn_cmd packet = { .op = op };
    for (unsigned i = 0; i < 8; i++) {
        packet.x[i] = c->x[i];
        packet.d[i] = c->v[i].d[0];
    }
    packet.edit = nvn_record_edit(&packet);
    int rc = append_command(c, mem, b, packet, NULL);
    return rc == RL_OK ? nvn_ret(c) : (uint64_t)rc;
}

static bool copy_handle(const uint8_t *mem, uint64_t addr, uint64_t *handle)
{
    uint64_t start;
    if (!nvn_guest_range(nvn_guest(mem), addr, sizeof *handle, &start))
        return false;
    pthread_mutex_lock(&vkf_placement_lock);
    hos_lock();
    bool readable = nvn_vm_contains(start, sizeof *handle);
    for (uint64_t pos = start; readable && pos < start + sizeof *handle;) {
        rl_vm_block block = nvn_vm_query(pos);
        readable = (block.perm & RL_VM_R) != 0;
        pos = block.addr + block.size;
    }
    if (readable)
        *handle = rl_ld64(mem, addr);
    hos_unlock();
    pthread_mutex_unlock(&vkf_placement_lock);
    return readable;
}

uint64_t nvnh_nvnCommandBufferCopyCommands(rl_ctx *c, const uint8_t *mem)
{
    nvn_cmdbuf *b = cb_of(c);
    if (!b)
        return not_cb(c, "nvnCommandBufferCopyCommands");
    uint32_t count = (uint32_t)c->x[1], limit = 1024 * 1024;
    uint64_t addr = c->x[2];
    if (count > limit || 8ull * count > UINT64_MAX - addr)
        return (uint64_t)rl_guest_fatal(c, "nvn", "CopyCommands: invalid handle list size");
    nvn_sched_item *items = NULL;
    uint32_t n = 0, cap = 0, budget = limit - count;
    int rc = RL_OK;
    for (uint32_t i = 0; i < count && rc == RL_OK; i++) {
        uint64_t handle = 0, bad = 0;
        const nvn_cmdset *set = copy_handle(mem, addr + 8ull * i, &handle) ? nvn_cmdset_acquire(handle) : NULL;
        if (!set) {
            rc = rl_guest_fatal(c, "nvn", "CopyCommands: unreadable or invalid source %u (0x%llx)", i,
                                (unsigned long long)handle);
            break;
        }
        int flat = nvn_sched_extend(set, &items, &n, &cap, &bad, &budget);
        nvn_cmdset_release(set);
        if (flat < 0)
            rc = rl_guest_fatal(c, "nvn", "CopyCommands: command expansion exceeded memory or traversal limits");
        else if (flat)
            rc = rl_guest_fatal(c, "nvn", "CopyCommands: invalid nested handle 0x%llx", (unsigned long long)bad);
    }
    uint32_t byte_start = b->nbytes;
    for (uint32_t i = 0; i < n && rc == RL_OK; i++) {
        nvn_cmd packet = *items[i].e;
        packet.x[0] = c->x[0];
        rc = append_command(c, mem, b, packet, items[i].s);
        if (rc == RL_OK && b->nbytes - byte_start > 128u * 1024 * 1024)
            rc = rl_guest_fatal(c, "nvn", "CopyCommands: copied arguments exceed 128 MiB");
    }
    nvn_sched_items_release(items, n);
    free(items);
    return rc == RL_OK ? nvn_ret(c) : (uint64_t)rc;
}

const nvn_cmdset *nvn_cmdset_of(uint64_t handle)
{
    if ((handle & ~0xffffffffull) != HANDLE_TAG)
        return NULL;
    pthread_mutex_lock(&sets.lock);
    const nvn_cmdset *s = HANDLE_INDEX(handle) < sets.n ? sets.sets[HANDLE_INDEX(handle)] : NULL;
    pthread_mutex_unlock(&sets.lock);
    return s;
}

void nvn_cmdsets_held(uint32_t *sets_n, uint64_t *cmds, uint64_t *bytes)
{
    *sets_n = 0;
    *cmds = *bytes = 0;
    pthread_mutex_lock(&sets.lock);
    for (uint32_t i = 0; i < sets.n; i++)
        if (sets.sets[i]) {
            (*sets_n)++;
            *cmds += sets.sets[i]->n;
            *bytes += set_bytes(sets.sets[i]);
        }
    pthread_mutex_unlock(&sets.lock);
}

const nvn_cmdset *nvn_cmdset_acquire(uint64_t handle)
{
    if ((handle & ~0xffffffffull) != HANDLE_TAG)
        return NULL;
    pthread_mutex_lock(&sets.lock);
    nvn_cmdset *s = HANDLE_INDEX(handle) < sets.n ? sets.sets[HANDLE_INDEX(handle)] : NULL;
    if (s)
        atomic_fetch_add(&s->refs, 1);
    pthread_mutex_unlock(&sets.lock);
    return s;
}

void nvn_cmdset_free(uint64_t handle)
{
    if ((handle & ~0xffffffffull) != HANDLE_TAG)
        return;
    nvn_cmdset *s = NULL;
    pthread_mutex_lock(&sets.lock);
    if (HANDLE_INDEX(handle) < sets.n)
        s = unlist_locked(HANDLE_INDEX(handle));
    pthread_mutex_unlock(&sets.lock);
    nvn_cmdset_release(s);
}

static const char *const cmd_names[] = {
#define NVN_CMD_NAME(op, proc) [op] = #proc,
    NVN_RECORDED(NVN_CMD_NAME)
#undef NVN_CMD_NAME
    [NVN_CMD_DEBUG] = "nvnCommandBufferDebug",
    [NVN_CMD_CUDA_LAUNCH] = "cuLaunchKernel (console DLSS)",
};

const char *nvn_cmd_name(uint32_t op)
{
    if (op < sizeof cmd_names / sizeof cmd_names[0] && cmd_names[op])
        return cmd_names[op];
    const char *n = op >= NVN_CMD_COUNT ? nvn_slot_name(op - NVN_CMD_COUNT) : NULL;
    return n ? n : "?";
}

/** @brief Keep guest strings in the same immutable byte store as other command arguments. */
static uint64_t debug_record(rl_ctx *c, const uint8_t *mem, unsigned engine, unsigned action, bool legacy)
{
    if (!nvn_label_on())
        return nvn_ret(c);
    nvn_cmdbuf *b = cb_of(c);
    if (!b || !b->recording)
        return nvn_ret(c);
    bool implicit = legacy && nvn_generation() == 1;
    uint64_t saved = 0;
    if (action != NVN_POP) {
        uint64_t addr = c->x[implicit ? 1 : 2];
        const char *text = nvn_str(mem, addr, 65536);
        if (!text || !snap(b, mem, addr, strlen(text) + 1, &saved))
            return nvn_ret(c);
    }
    c->x[1] = implicit ? 0 : (uint32_t)c->x[1];
    c->x[2] = saved;
    c->x[3] = engine;
    c->x[4] = action;
    return nvn_cmd_record(c, mem, NVN_CMD_DEBUG);
}

#define DEBUG_PROC(name, engine, action, legacy) \
    uint64_t nvnh_nvnCommandBuffer##name(rl_ctx *c, const uint8_t *mem) \
    { \
        return debug_record(c, mem, engine, action, legacy); \
    }
DEBUG_PROC(PushDebugGroup, NVN_ALL, NVN_PUSH, false)
DEBUG_PROC(PushDebugGroupDynamic, NVN_ALL, NVN_PUSH, false)
DEBUG_PROC(PushDebugGroupStatic, NVN_ALL, NVN_PUSH, false)
DEBUG_PROC(PushDebugGroupCompute, NVN_COMPUTE, NVN_PUSH, false)
DEBUG_PROC(PushDebugGroupGraphics, NVN_GRAPHICS, NVN_PUSH, false)
DEBUG_PROC(PopDebugGroup, NVN_ALL, NVN_POP, true)
DEBUG_PROC(PopDebugGroupId, NVN_ALL, NVN_POP, false)
DEBUG_PROC(PopDebugGroupCompute, NVN_COMPUTE, NVN_POP, false)
DEBUG_PROC(PopDebugGroupGraphics, NVN_GRAPHICS, NVN_POP, false)
DEBUG_PROC(InsertDebugMarker, NVN_ALL, NVN_MARK, true)
DEBUG_PROC(InsertDebugMarkerDynamic, NVN_ALL, NVN_MARK, false)
DEBUG_PROC(InsertDebugMarkerStatic, NVN_ALL, NVN_MARK, false)
DEBUG_PROC(InsertDebugMarkerCompute, NVN_COMPUTE, NVN_MARK, false)
DEBUG_PROC(InsertDebugMarkerGraphics, NVN_GRAPHICS, NVN_MARK, false)
#undef DEBUG_PROC

#define NVN_RECORDER(op, proc)                                                                                         \
    uint64_t nvnh_##proc(rl_ctx *c, const uint8_t *mem) { return nvn_cmd_record(c, mem, op); }
NVN_RECORDED(NVN_RECORDER)
#undef NVN_RECORDER

/** @brief A submit queued for the replay worker: the guest context as the game's thread had it, and what to replay. */
typedef struct async_submit {
    rl_ctx *c;
    const uint8_t *mem;
    uint64_t queue;
    const nvn_cmdset *s;
    nvn_deferred_snap snap;
    nvn_sched_item *items;
    uint64_t *fences;
    uint32_t n, nfences;
    bool called;
} async_submit;

static bool prepare_calls(async_submit *a)
{
    uint64_t bad;
    if (nvn_sched_flatten(a->s, &a->items, &a->n, &bad))
        return false;
    uint32_t count = 0;
    for (uint32_t i = 0; i < a->n; i++)
        if (a->items[i].e->op == NVN_CMD_FENCE_SYNC && a->items[i].s != a->s)
            count++;
    if (count) {
        a->fences = malloc((size_t)count * sizeof *a->fences);
        if (!a->fences)
            return false;
        for (uint32_t i = 0; i < a->n; i++) {
            const nvn_sched_item *item = &a->items[i];
            if (item->e->op == NVN_CMD_FENCE_SYNC && item->s != a->s) {
                a->fences[a->nfences++] = item->e->x[1];
                nvn_sync_queue_mark(item->e->x[1], 1);
            }
        }
    }
    return true;
}

static void unmark_fences(async_submit *a)
{
    for (uint32_t i = 0; i < a->s->n; i++)
        if (a->s->cmds[i].op == NVN_CMD_FENCE_SYNC)
            nvn_sync_queue_mark(a->s->cmds[i].x[1], -1);
    for (uint32_t i = 0; i < a->nfences; i++)
        nvn_sync_queue_mark(a->fences[i], -1);
    free(a->fences);
}

typedef struct deferred_update {
    struct deferred_update *next;
    uint64_t submit, addr;
    uint32_t pos;
    unsigned skip;
    uint8_t bytes[16];
} deferred_update;

typedef struct nvn_deferred_reports {
    struct nvn_deferred_reports *next, *prev;
    deferred_update *updates;
    uint64_t registration;
    uint32_t n;
    bool failed;
    _Atomic bool changed;
    struct {
        uint64_t addr, size;
    } ranges[];
} deferred_reports;

static _Atomic uint32_t report_producers;
static _Thread_local bool selected_report;

void nvn_deferred_producer(nvn_deferred_snap *snap)
{
    if (!snap->producer) {
        snap->producer = true;
        atomic_fetch_add(&report_producers, 1);
    }
}

static pthread_mutex_t deferred_mu = PTHREAD_MUTEX_INITIALIZER;
static _Atomic(deferred_reports *) deferred_head;
static pthread_cond_t deferred_idle = PTHREAD_COND_INITIALIZER;
static uint32_t publishing;
static uint64_t registration;

uint64_t nvn_deferred_write_begin(void)
{
    pthread_mutex_lock(&deferred_mu);
    publishing++;
    uint64_t cut = registration;
    pthread_mutex_unlock(&deferred_mu);
    return cut;
}

void nvn_deferred_write_end(void)
{
    pthread_mutex_lock(&deferred_mu);
    if (!--publishing)
        pthread_cond_broadcast(&deferred_idle);
    pthread_mutex_unlock(&deferred_mu);
}

static void deferred_remove(deferred_reports *p)
{
    pthread_mutex_lock(&deferred_mu);
    if (p->prev)
        p->prev->next = p->next;
    else
        deferred_head = p->next;
    if (p->next)
        p->next->prev = p->prev;
    pthread_mutex_unlock(&deferred_mu);
    while (p->updates) {
        deferred_update *u = p->updates;
        p->updates = u->next;
        free(u);
    }
    free(p);
}

static bool before_bind(const deferred_update *u, uint64_t submit, uint32_t pos)
{
    return u->submit < submit || (u->submit == submit && u->pos < pos);
}

void nvn_deferred_publish(uint64_t cut, uint64_t submit, uint32_t pos, uint64_t addr, uint64_t value,
                          uint64_t ticks, unsigned skip)
{
    if (!deferred_head || (skip & 0xffffu) == 0xffffu)
        return;
    pthread_mutex_lock(&deferred_mu);
    for (deferred_reports *p = deferred_head; p; p = p->next) {
        if (p->registration > cut)
            continue;
        uint32_t i = 0;
        while (i < p->n && (addr >= p->ranges[i].addr + p->ranges[i].size || addr + 16 <= p->ranges[i].addr))
            i++;
        if (i == p->n)
            continue;
        deferred_update *u = malloc(sizeof *u);
        if (u) {
            deferred_update **link = &p->updates;
            while (*link && before_bind(*link, submit, pos))
                link = &(*link)->next;
            *u = (deferred_update){ .next = *link, .submit = submit, .pos = pos, .addr = addr, .skip = skip };
            rl_st64(u->bytes, 0, value);
            rl_st64(u->bytes, 8, ticks);
            *link = u;
        } else
            p->failed = true;
        atomic_store(&p->changed, true);
    }
    pthread_mutex_unlock(&deferred_mu);
}

uint64_t nvn_deferred_address(const nvn_deferred_snap *snap, uint32_t i) { return snap->reports->ranges[i].addr; }

bool nvn_deferred_overlay(const nvn_deferred_snap *snap, uint32_t i, uint64_t submit, uint32_t pos, uint8_t **out)
{
    deferred_reports *p = snap->reports;
    if (!atomic_load(&p->changed))
        return true;
    uint64_t addr = p->ranges[i].addr, size = p->ranges[i].size;
    pthread_mutex_lock(&deferred_mu);
    bool ok = !p->failed;
    for (const deferred_update *u = p->updates; ok && u && before_bind(u, submit, pos); u = u->next) {
        if (u->addr >= addr + size || u->addr + 16 <= addr)
            continue;
        if (!*out) {
            *out = malloc((size_t)size);
            if (!*out) {
                ok = false;
                break;
            }
            memcpy(*out, snap->bytes + snap->at[i], (size_t)size);
        }
        for (unsigned k = 0; k < 16; k++) {
            uint64_t off = u->addr + k - addr;
            if (off < size && !(u->skip & (1u << k)))
                (*out)[off] = u->bytes[k];
        }
    }
    pthread_mutex_unlock(&deferred_mu);
    return ok;
}

static bool deferred_op(uint32_t op)
{
    return op == NVN_CMD_BIND_TEXTURES_DEFERRED || op == NVN_CMD_BIND_IMAGES_DEFERRED ||
           op == NVN_CMD_BIND_SEPARATE_TEXTURES_DEFERRED || op == NVN_CMD_BIND_SEPARATE_SAMPLERS_DEFERRED ||
           op == NVN_CMD_BIND_UNIFORM_BUFFERS_DEFERRED || op == NVN_CMD_BIND_STORAGE_BUFFERS_DEFERRED;
}

void nvn_deferred_drop(nvn_deferred_snap *snap)
{
    if (snap->producer)
        atomic_fetch_sub(&report_producers, 1);
    if (snap->reports)
        deferred_remove(snap->reports);
    else
        free(snap->at);
    if (snap->refs)
        nvn_sched_items_release(snap->refs, snap->n);
    free(snap->indirect);
    free(snap->refs);
    *snap = (nvn_deferred_snap){ 0 };
}

static void discard_bind_copy(nvn_deferred_snap *snap)
{
    nvn_deferred_snap keep = { .producer = snap->producer, .indirect = snap->indirect };
    snap->producer = false;
    snap->indirect = NULL;
    nvn_deferred_drop(snap);
    *snap = keep;
}

static bool capture_deferred(const nvn_cmd *e)
{
    if (e->op == NVN_CMD_REPORT_VALUE || e->op == NVN_CMD_REPORT_COUNTER)
        selected_report = true;
    return deferred_op(e->op) && e->x[3] && e->x[4] && e->x[3] <= 0x1000u;
}

/**
 * @brief Copies the arrays the submit's deferred binds name, as the game's memory holds them at the submit: the
 * console's driver reads them when the submit is made, and the game fills the next frame's tables as soon as it
 * returns, so a replay on the render thread that read them later bound the next frame's handles (missing geometry).
 * The reference recompiler takes them at submit the same way (design only).
 */
void nvn_deferred_take(nvn_deferred_snap *snap, const uint8_t *mem, const nvn_cmdset *s)
{
    *snap = (nvn_deferred_snap){ .indirect = nvn_indirect_take(mem, s) };
    uint64_t bad;
    selected_report = false;
    if (nvn_sched_select(s, &snap->refs, &snap->n, &bad, capture_deferred))
        return;
    if (selected_report)
        nvn_deferred_producer(snap);
    if (!snap->n)
        return;
    uint64_t bytes = 0;
    for (uint32_t i = 0; i < snap->n; i++)
        bytes += snap->refs[i].e->x[3] * 16;
    bool track = atomic_load(&report_producers) || nvn_counters_have_reports();
    uint64_t extra = track ? sizeof(deferred_reports) + (uint64_t)snap->n * sizeof *snap->reports->ranges : 0;
    uint64_t total = extra + (uint64_t)snap->n * (sizeof *snap->at + sizeof *snap->e) + bytes;
    uint8_t *block = total <= SIZE_MAX ? malloc((size_t)total) : NULL;
    if (!block) {
        discard_bind_copy(snap);
        return;
    }
    snap->at = (uint64_t *)(block + extra);
    snap->e = (const nvn_cmd **)(snap->at + snap->n);
    snap->bytes = (uint8_t *)(snap->e + snap->n);
    if (track) {
        deferred_reports *p = (deferred_reports *)block;
        *p = (deferred_reports){ .n = snap->n };
        snap->reports = p;
        atomic_init(&p->changed, false);
        for (uint32_t i = 0; i < p->n; i++) {
            const nvn_cmd *e = snap->refs[i].e;
            p->ranges[i].addr = nvn_gpu_guest(e->x[4]);
            p->ranges[i].size = e->x[3] * 16;
        }
        for (uint32_t i = 0; i < p->n; i++) {
            if (!nvn_rd("deferred bind snapshot", mem, p->ranges[i].addr, p->ranges[i].size)) {
                snap->reports = NULL;
                snap->at = NULL;
                free(p);
                discard_bind_copy(snap);
                return;
            }
        }
        pthread_mutex_lock(&deferred_mu);
        while (publishing)
            pthread_cond_wait(&deferred_idle, &deferred_mu);
        p->registration = ++registration;
        p->next = deferred_head;
        if (p->next)
            p->next->prev = p;
        deferred_head = p;
    }
    uint64_t offset = 0;
    for (uint32_t i = 0; i < snap->n; i++) {
        const nvn_cmd *e = snap->refs[i].e;
        uint64_t len = e->x[3] * 16;
        uint64_t guest = track ? snap->reports->ranges[i].addr : nvn_gpu_guest(e->x[4]);
        const void *data = track ? mem + guest : nvn_rd("deferred bind snapshot", mem, guest, len);
        if (!data) {
            discard_bind_copy(snap);
            return;
        }
        memcpy(snap->bytes + offset, data, len);
        snap->e[i] = e;
        snap->at[i] = offset;
        offset += len;
    }
    if (track)
        pthread_mutex_unlock(&deferred_mu);
}

static void async_submit_run(void *arg)
{
    async_submit *a = arg;
    nvn_deferred_now = a->snap.indirect ? &a->snap : NULL;
    int rc = nvn_vk_run_items(a->c, a->mem, a->queue, a->s, a->called ? &a->items : NULL, a->n, &a->snap);
    nvn_deferred_now = NULL;
    nvn_deferred_drop(&a->snap);
    unmark_fences(a);
    if (rc == RL_PENDING && a->c->pend.kind == RL_PEND_EXIT_PROCESS) {
        /* the pended exit lands on this copy of the context, which no guest thread runs */
        rl_process_exit(a->c->pend.code);
    } else if (rc != RL_OK) {
        rl_log(RL_LOG_ERROR, "nvn", "a submit replayed on the worker returned %d", rc);
    }
    /* the hold nvn_cmd_submit took with nvn_cmdset_acquire, as its own path releases after nvn_vk_run */
    nvn_cmdset_release(a->s);
    free(a->c);
    free(a);
}

int nvn_cmd_submit(rl_ctx *c, const uint8_t *mem, uint64_t queue, uint64_t handle)
{
    const nvn_cmdset *s = nvn_cmdset_acquire(handle);
    if (!s)
        return rl_guest_fatal(c, "nvn", "queue 0x%llx: 0x%llx is not a command handle relift made",
                              (unsigned long long)queue, (unsigned long long)handle);
    if (rl_cfg()->trace_os)
        for (uint32_t i = 0; i < s->n; i++)
            rl_log(RL_LOG_INFO, "nvn", "  submit %s(0x%llx, 0x%llx, 0x%llx, 0x%llx, 0x%llx)", nvn_cmd_name(s->cmds[i].op),
                   (unsigned long long)s->cmds[i].x[1], (unsigned long long)s->cmds[i].x[2],
                   (unsigned long long)s->cmds[i].x[3], (unsigned long long)s->cmds[i].x[4],
                   (unsigned long long)s->cmds[i].x[5]);
    if (nvn_set_log_on())
        rl_log(RL_LOG_INFO, "nvn", "set %u submitted at %.3f ms", (unsigned)(handle & 0xffffffffu), (double)rl_clock_ns() / 1e6);
    if (nvn_async_enabled()) {
        async_submit *a = malloc(sizeof *a);
        if (a && (a->c = nvn_async_snapshot(c)) != NULL) {
            a->mem = mem;
            a->queue = queue;
            a->s = s;
            nvn_deferred_take(&a->snap, mem, s);
            a->items = NULL;
            a->fences = NULL;
            a->n = a->nfences = 0;
            a->called = false;
            for (uint32_t i = 0; i < s->n; i++) {
                uint32_t op = s->cmds[i].op;
                if (op == NVN_CMD_FENCE_SYNC)
                    nvn_sync_queue_mark(s->cmds[i].x[1], 1);
                else if (op == NVN_CMD_CALL_COMMAND || op == NVN_CMD_CALL_COMMANDS)
                    a->called = true;
            }
            if ((!a->called || prepare_calls(a)) &&
                nvn_async_post_submit("nvnQueueSubmitCommands", async_submit_run, a, queue, s))
                return RL_OK;
            unmark_fences(a);
            nvn_sched_items_release(a->items, a->n);
            free(a->items);
            free(a->c);
            nvn_deferred_drop(&a->snap);
        }
        free(a);
        nvn_async_drain();
    }
    int64_t t0 = rl_clock_ns();
    nvn_deferred_snap diag = { .indirect = nvn_indirect_take(mem, s) };
    const nvn_deferred_snap *prev = nvn_deferred_now;
    if (diag.indirect)
        nvn_deferred_now = &diag;
    int rc = nvn_vk_run(c, mem, queue, s);
    if (diag.indirect) {
        nvn_deferred_now = prev;
        free(diag.indirect);
    }
    if (nvn_set_log_on())
        rl_log(RL_LOG_INFO, "nvn", "set %u replayed in %.3f ms", (unsigned)(handle & 0xffffffffu), (double)(rl_clock_ns() - t0) / 1e6);
    nvn_cmdset_release(s);
    return rc;
}

_Thread_local const nvn_deferred_snap *nvn_deferred_now;

void nvn_evlog(const char *what, uint64_t a)
{
    if (nvn_set_log_on())
        rl_log(RL_LOG_INFO, "nvn", "event %s 0x%llx at %.3f ms", what, (unsigned long long)a, (double)rl_clock_ns() / 1e6);
}