#include "nvn_memory.h"
/**
 * @file nvn_objmotion.c
 * @brief Per-object motion vectors for frame generation and upscalers (any game): each depth-tested triangle draw
 * whose vertex program has a position capture variant (gpus/nv io::poscap) is drawn a second time with that variant
 * and rasterizer discard, which stores each vertex's clip position into a relift-owned record buffer and nothing
 * the game can see (no guest store, no page mark, no read back). The draw is paired with the frame before's
 * (core/drawpair: same buffers, program, count and base), whose records hold where its vertices were then, computed
 * by the same program from the inputs of that frame. After the camera motion pass (cammotion.comp) a relift draw on
 * the game's index buffer reads both records by vertex index and writes the clip-space difference as screen motion
 * where its depth matches the scene's (scenein's motion hook). Draws with no variant or no pair keep camera motion.
 * Replay thread only.
 */
#include <relift/sceneup.h>
#include "nvn_vk.h"
#include "nvn_module.h"
#include "nvn_objmotion_spv.h"

#include <relift/drawpair.h>
#include <relift/framegen.h>
#include <relift/upscale.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The error bounds below assume each product and sum is rounded on its own: an arm64 compiler would fuse them. */
#pragma STDC FP_CONTRACT OFF

/* io::poscap's scratch layout */
#define PC_FIRST 64u
#define PC_PER_INSTANCE 68u
#define PC_REMAPS 72u
#define PC_CAPACITY 76u
#define PC_RECORDS 4096u
#define PC_RECORD_BYTES 16u

#define RING 3u
#define ARENA_BYTES (96u << 20)
#define MAX_DRAWS 4096u
#define MV_BANK_BYTES 512u

typedef struct om_draw {
    uint64_t at, depth;
    uint32_t capacity, count, ivk;
    int32_t first, base;
    bool indexed;
    uint32_t topology, restart;
    VkBuffer ibuf;
    VkDeviceSize ioff;
    /* RELIFT_OBJECT_MOTION_RECORDS: the key and the vertex banks as the guest held them at the draw */
    uint64_t key[3];
    uint32_t bank_at;
    uint16_t bank_len[NVN_UBO_SLOTS];
} om_draw;

typedef struct om_frame {
    staging arena, dump;
    uint32_t dump_w, dump_h;
    uint64_t dump_frame;
    uint64_t gpu, used;
    om_draw draws[MAX_DRAWS];
    uint32_t n;
    VkDescriptorPool pool;
    /* the frame's number (nvn_objmotion_gen while it was open) and, once ended, its pairing (npaired entries) */
    uint64_t gen;
    bool ended;
    uint32_t npaired;
    uint32_t *before;
    uint8_t *banks;
    uint32_t banks_len, banks_cap;
} om_frame;

static struct {
    int on;
    rl_drawpair *pairs;
    om_frame f[RING];
    uint32_t cur;
    uint64_t gen, want;
    bool failed;
    VkDescriptorSetLayout set_layout;
    VkPipelineLayout layout;
    VkPipeline pipes[3][2];
    VkShaderModule vs, fs;
    uint64_t captured, skipped, full, drawn, unpaired, frames, other_target;
    /* frames whose motion draw did not run: no captures this frame, the pairing's count not this frame's, none the
     * frame before, the field a reset; and frames with captures whose field never came (no hook call) */
    uint64_t hook_none, hook_count, hook_before, hook_reset, hook_calls, frames_captured;
    /* hook calls for a frame already ended (its field made after its present), and the last one's frame numbers:
     * the one the field is for and the one open when it came */
    uint64_t hook_ended, hook_gen, hook_open;
    /* the window's first hook call: the frame it asked for (0: none named), the open frame, the pairing's count and
     * the open slot's captures; and records files written */
    uint64_t first_want, first_gen, recs_written;
    uint32_t first_count, first_n, first_prev_n, first_prev_depth;
    bool first_seen;
    char dump_dir[400];
    uint32_t dump_every;
    bool dump_read;
    /* RELIFT_OBJECT_MOTION_RECORDS=<dir>:<first frame>:<frames> */
    char rec_dir[400];
    uint64_t rec_from, rec_to;
} O;

/**
 * @brief RELIFT_OBJECT_MOTION_DUMP=<dir>[:<every>]: every <every> frames (default 60) the motion image after the
 * object draw is copied to a relift buffer and written, three frames later, to <dir>/motion-<frame>.rg16f (u32 width,
 * u32 height, then RG16F texels, rows from the top); runtime/tools/motion_png.py makes a picture of it.
 */
static void dump_setup(void)
{
    if (O.dump_read)
        return;
    O.dump_read = true;
    const char *rc = getenv("RELIFT_OBJECT_MOTION_RECORDS");
    if (rc && *rc) {
        snprintf(O.rec_dir, sizeof O.rec_dir, "%s", rc);
        char *c2 = strrchr(O.rec_dir, ':');
        if (c2) {
            *c2 = 0;
            char *c1 = strrchr(O.rec_dir, ':');
            if (c1) {
                *c1 = 0;
                O.rec_from = strtoull(c1 + 1, NULL, 10);
                O.rec_to = O.rec_from + strtoull(c2 + 1, NULL, 10);
            }
        }
    }
    const char *e = getenv("RELIFT_OBJECT_MOTION_DUMP");
    if (!e || !*e)
        return;
    snprintf(O.dump_dir, sizeof O.dump_dir, "%s", e);
    char *c = strrchr(O.dump_dir, ':');
    O.dump_every = 60;
    if (c) {
        *c = 0;
        O.dump_every = (uint32_t)strtoul(c + 1, NULL, 10);
    }
    if (!O.dump_every)
        O.dump_every = 60;
}

/** @brief A host-visible buffer the device copies into (for the dump). */
static bool dump_buffer_new(staging *s, uint64_t size)
{
    memset(s, 0, sizeof *s);
    VkBufferCreateInfo bci = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = size,
                               .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT };
    if (VK(vkCreateBuffer)(g.dev, &bci, NULL, &s->buf) != VK_SUCCESS)
        return false;
    VkMemoryRequirements req;
    VK(vkGetBufferMemoryRequirements)(g.dev, s->buf, &req);
    int32_t t = nvn_vk_mem_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                                        VK_MEMORY_PROPERTY_HOST_COHERENT_BIT |
                                                        VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
    if (t < 0)
        t = nvn_vk_mem_type(req.memoryTypeBits,
                            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    VkMemoryAllocateInfo mai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = req.size,
                                 .memoryTypeIndex = (uint32_t)t };
    void *p = NULL;
    if (t < 0 || VK(vkAllocateMemory)(g.dev, &mai, NULL, &s->memory) != VK_SUCCESS ||
        VK(vkBindBufferMemory)(g.dev, s->buf, s->memory, 0) != VK_SUCCESS ||
        VK(vkMapMemory)(g.dev, s->memory, 0, VK_WHOLE_SIZE, 0, &p) != VK_SUCCESS) {
        nvn_vk_staging_free(s);
        return false;
    }
    s->map = p;
    s->size = size;
    return true;
}

/** @brief The frame is in RELIFT_OBJECT_MOTION_RECORDS' window. */
static bool rec_on(uint64_t gen)
{
    dump_setup();
    return O.rec_dir[0] && gen >= O.rec_from && gen < O.rec_to;
}

/**
 * @brief RELIFT_OBJECT_MOTION_RECORDS: writes an ended frame's captures (when its ring slot is taken again, its
 * device work long done) to <dir>/rec-<frame>.bin: u32 'OMRC', u32 version 1, u64 frame, u32 draws, u32 paired (0:
 * no pairing kept); per draw: u64 vbuf, ibuf, program, depth image; u32 count, i32 first, i32 base, u32 capacity,
 * u32 indexed, u32 before (its pair's index in the frame before, ~0 none), u32 records written (at most 4096);
 * u16 bank bytes per vertex bank slot (14), then those bytes (the guest's, at the draw), then the records (vec4
 * clip positions by vertex index - first). runtime/tools/objrec.py reads it.
 */
static void rec_write(om_frame *f)
{
    if (!f->n || !rec_on(f->gen))
        return;
    char path[480];
    snprintf(path, sizeof path, "%s/rec-%06llu.bin", O.rec_dir, (unsigned long long)f->gen);
    FILE *o = fopen(path, "wb");
    if (!o)
        return;
    O.recs_written++;
    uint32_t hd[2] = { 0x43524d4fu, 1 };
    uint64_t gen = f->gen;
    uint32_t nn[2] = { f->n, f->ended && f->npaired == f->n ? f->n : 0 };
    fwrite(hd, sizeof hd, 1, o);
    fwrite(&gen, 8, 1, o);
    fwrite(nn, sizeof nn, 1, o);
    for (uint32_t i = 0; i < f->n; i++) {
        const om_draw *d = &f->draws[i];
        uint64_t q[4] = { d->key[0], d->key[1], d->key[2], d->depth };
        uint32_t recs = d->capacity < 4096 ? d->capacity : 4096;
        int32_t v[7] = { (int32_t)d->count, d->first, d->base, (int32_t)d->capacity, d->indexed,
                         (int32_t)(nn[1] ? f->before[i] : RL_DRAWPAIR_NONE), (int32_t)recs };
        fwrite(q, sizeof q, 1, o);
        fwrite(v, sizeof v, 1, o);
        fwrite(d->bank_len, sizeof d->bank_len, 1, o);
        uint32_t bl = 0;
        for (uint32_t b = 0; b < NVN_UBO_SLOTS; b++)
            bl += d->bank_len[b];
        if (bl)
            fwrite(f->banks + d->bank_at, bl, 1, o);
        void *records = nvn_vk_snapshot(f->arena.map + d->at + PC_RECORDS, (size_t)PC_RECORD_BYTES * recs);
        if (!records)
            break;
        fwrite(records, PC_RECORD_BYTES, recs, o);
        free(records);
    }
    fclose(o);
}

static void dump_write(om_frame *f)
{
    if (!f->dump_frame || !f->dump.map)
        return;
    char path[480];
    snprintf(path, sizeof path, "%s/motion-%06llu.rg16f", O.dump_dir, (unsigned long long)f->dump_frame);
    FILE *o = fopen(path, "wb");
    if (o) {
        uint32_t hd[2] = { f->dump_w, f->dump_h };
        fwrite(hd, sizeof hd, 1, o);
        size_t pixels = (size_t)f->dump_w * f->dump_h;
        void *data = nvn_vk_snapshot(f->dump.map, 4 * pixels);
        if (data)
            fwrite(data, 4, pixels, o);
        free(data);
        fclose(o);
    }
    f->dump_frame = 0;
}

static void hook(void *user, uint64_t cmd, uint64_t image, uint64_t view, uint32_t w, uint32_t h,
                 const rl_upscale_inputs *in);

uint32_t nvn_objmotion_span(const uint8_t *p, uint32_t itype, uint32_t count, bool restart)
{
    uint32_t hi = 0, cut = itype == 0 ? 0xffu : itype == 1 ? 0xffffu : 0xffffffffu;
    for (uint32_t i = 0; i < count; i++) {
        uint32_t v = itype == 0   ? p[i]
                     : itype == 1 ? (uint32_t)p[2 * i] | (uint32_t)p[2 * i + 1] << 8
                                  : (uint32_t)p[4 * i] | (uint32_t)p[4 * i + 1] << 8 | (uint32_t)p[4 * i + 2] << 16 |
                                        (uint32_t)p[4 * i + 3] << 24;
        if (restart && v == cut)
            continue;
        if (v > hi)
            hi = v;
    }
    return hi + 1;
}

void nvn_objmotion_header(uint8_t *h, int32_t first, uint32_t capacity)
{
    memset(h, 0, PC_RECORDS);
    memcpy(h + PC_FIRST, &first, 4);
    memcpy(h + PC_PER_INSTANCE, &capacity, 4);
    memcpy(h + PC_CAPACITY, &capacity, 4);
}

bool nvn_objmotion_pixel(const float now[4], const float then[4], uint32_t w, uint32_t h, bool y_up, float out[2])
{
    /* objmotion.frag's math, for the tests: keep the two alike */
    if (now[3] <= 1e-6f || then[3] <= 1e-6f)
        return false;
    float dx = (then[0] / then[3] - now[0] / now[3]) * 0.5f * (float)w;
    float dy = (then[1] / then[3] - now[1] / now[3]) * 0.5f * (float)h;
    if (y_up)
        dy = -dy;
    if (dx > 16384.0f || dx < -16384.0f || dy > 16384.0f || dy < -16384.0f)
        return false;
    out[0] = dx;
    out[1] = dy;
    return true;
}

bool nvn_objmotion_on(void)
{
    if (!O.on) {
        const char *e = getenv("RELIFT_OBJECT_MOTION");
        /* 0 off; all: every capturable draw (no moved-draw test); capture and allcapture: the same captures with
         * no motion draw (to time the two parts) */
        O.on = !e ? 1
               : !strcmp(e, "0") ? -1
               : !strcmp(e, "all") ? 2
               : !strcmp(e, "capture") ? 3
               : !strcmp(e, "allcapture") ? 4
                                          : 1;
        if (O.on > 0)
            rl_scenein_set_motion_hook(hook, NULL);
    }
    return O.on > 0 && !O.failed && rl_motion_wanted();
}

/** @brief The frame's arena, made on first use. */
static om_frame *frame_now(void)
{
    om_frame *f = &O.f[O.cur];
    if (!f->arena.buf && !nvn_vk_xfb_scratch_new(&f->arena, ARENA_BYTES, &f->gpu)) {
        O.failed = true;
        return NULL;
    }
    return f;
}

uint32_t nvn_objmotion_file(const rl_drawkey *k)
{
    if (!O.pairs) {
        O.pairs = rl_drawpair_new(1.0f);
        if (!O.pairs) {
            O.failed = true;
            return RL_DRAWPAIR_NONE;
        }
        rl_drawpair_begin(O.pairs);
    }
    om_frame *f = &O.f[O.cur];
    if (f->n >= MAX_DRAWS)
        return RL_DRAWPAIR_NONE;
    const float place[3] = { 0, 0, 0 };
    uint32_t i = rl_drawpair_add(O.pairs, k, place);
    if (i == RL_DRAWPAIR_NONE || i != f->n)
        return RL_DRAWPAIR_NONE;
    f->draws[f->n++] = (om_draw){ 0 };
    return i;
}

uint64_t nvn_objmotion_gen(void) { return O.gen; }

void nvn_objmotion_field_for(uint64_t gen) { O.want = gen + 1; }

void nvn_objmotion_field_done(void) { O.want = 0; }

static struct {
    bool pending;
    uint64_t gen;
} D;

bool nvn_objmotion_field_defer(uint64_t gen)
{
    D.pending = true;
    D.gen = gen;
    return true;
}

bool nvn_objmotion_field_due(uint64_t *gen)
{
    if (!D.pending)
        return false;
    D.pending = false;
    *gen = D.gen;
    return true;
}

uint32_t nvn_objmotion_field_pairs(uint64_t gen, uint32_t *slot, uint32_t *slot_before, uint32_t **before)
{
    *before = NULL;
    if (!O.pairs)
        return 0;
    uint32_t s = RING;
    for (uint32_t i = 0; i < RING; i++)
        if (O.f[i].gen == gen && (i == O.cur || O.f[i].ended))
            s = i;
    if (s == RING)
        return 0;
    om_frame *f = &O.f[s];
    uint32_t sb = (s + RING - 1) % RING;
    *slot = s;
    *slot_before = sb;
    uint32_t n;
    if (s == O.cur && !f->ended) {
        n = rl_drawpair_count(O.pairs);
        if (n != f->n)
            return n ? UINT32_MAX : 0;
        *before = n ? malloc(n * sizeof **before) : NULL;
        if (n && !*before)
            return 0;
        if (n)
            rl_drawpair_pair(O.pairs, *before);
        return n;
    }
    O.hook_ended++;
    O.hook_gen = gen;
    O.hook_open = O.gen;
    n = f->npaired;
    if (n != f->n)
        return n ? UINT32_MAX : 0;
    *before = n ? malloc(n * sizeof **before) : NULL;
    if (n && !*before)
        return 0;
    if (n)
        memcpy(*before, f->before, n * sizeof **before);
    return n;
}

uint64_t nvn_objmotion_slot(replay *r, uint64_t vbuf, uint64_t iaddr, uint64_t program, bool indexed, uint32_t itype,
                            uint32_t count, int32_t first, int32_t base, uint32_t topology, uint32_t restart,
                            VkBuffer ibuf, VkDeviceSize ioff, uint32_t ivk, uint64_t depth_image)
{
    if (!O.pairs) {
        O.pairs = rl_drawpair_new(1.0f);
        if (!O.pairs) {
            O.failed = true;
            return 0;
        }
        rl_drawpair_begin(O.pairs);
    }
    om_frame *f = frame_now();
    if (!f)
        return 0;
    /* the records a draw holds: its vertex span (indices scanned) */
    uint32_t capacity = count;
    if (indexed) {
        static const uint32_t isize[3] = { 1, 2, 4 };
        if (itype > 2 || !nvn_gpu_mapped(iaddr, (uint64_t)count * isize[itype]))
            return 0;
        capacity = nvn_objmotion_span(r->mem + nvn_gpu_guest(iaddr), itype, count, restart != 0);
    }
    uint64_t need = PC_RECORDS + (uint64_t)capacity * PC_RECORD_BYTES;
    need = (need + 255) & ~255ull;
    if (f->n >= MAX_DRAWS || f->used + need > ARENA_BYTES) {
        O.full++;
        return 0;
    }
    rl_drawkey k = { .vbuf = vbuf, .ibuf = iaddr, .program = program, .count = count, .base_vertex = indexed ? base : first };
    if (nvn_objmotion_file(&k) == RL_DRAWPAIR_NONE)
        return 0;
    if (indexed && (!ibuf || ibuf == g.arena.buf)) /* indices in the upload arena are gone by the motion draw */
        ibuf = NULL;
    om_draw *d = &f->draws[f->n - 1];
    *d = (om_draw){ .at = f->used, .capacity = capacity, .count = count, .first = first, .base = base,
                    .indexed = indexed, .topology = topology, .restart = restart, .ibuf = ibuf, .ioff = ioff,
                    .ivk = ivk, .depth = depth_image };
    nvn_objmotion_header(f->arena.map + f->used, indexed ? base : first, capacity);
    d->key[0] = vbuf;
    d->key[1] = iaddr;
    d->key[2] = program;
    if (rec_on(O.gen)) {
        nvn_gfx *gs = r->st;
        d->bank_at = f->banks_len;
        for (uint32_t b = 0; b < NVN_UBO_SLOTS; b++) {
            uint64_t a = gs->ubo[NVN_STAGE_VERTEX][b].addr, size = gs->ubo[NVN_STAGE_VERTEX][b].size;
            uint32_t len = size < MV_BANK_BYTES ? (uint32_t)size : MV_BANK_BYTES;
            if (!a || !len || !nvn_gpu_mapped(a, len))
                continue;
            if (f->banks_len + len > f->banks_cap) {
                uint32_t cap = f->banks_cap ? f->banks_cap * 2 : 1u << 20;
                uint8_t *nb = realloc(f->banks, cap);
                if (!nb)
                    break;
                f->banks = nb;
                f->banks_cap = cap;
            }
            memcpy(f->banks + f->banks_len, r->mem + nvn_gpu_guest(a), len);
            f->banks_len += len;
            d->bank_len[b] = (uint16_t)len;
        }
    }
    f->used += need;
    O.captured++;
    return f->gpu + d->at;
}

static uint64_t g_why[8];
void nvn_objmotion_skip(int why)
{
    O.skipped++;
    g_why[why & 7]++;
}

/* The moved-draw test's copies of each draw's own banks, this frame's and the frame before's */
#define MV_CAP 8192u
typedef struct mv_entry {
    uint64_t key;
    uint32_t nth, off;
    uint16_t len[NVN_UBO_SLOTS];
    bool used;
} mv_entry;
typedef struct mv_table {
    mv_entry *e;
    uint32_t n;
    uint8_t *blob;
    uint32_t blob_len, blob_cap;
} mv_table;
static struct {
    mv_table t[2];
    uint32_t cur;
    uint64_t tested, moved, explained, unexplained;
    /* the found camera as stored, per frame (read at the frame's first tested draw) */
    float cam[2][16];
    bool cam_ok[2], cam_read;
} MV;

static bool inv4_d(const double m[16], double o[16])
{
    double a[4][8];
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 8; c++)
            a[r][c] = c < 4 ? m[4 * r + c] : (c - 4 == r);
    for (int c = 0; c < 4; c++) {
        int p = c;
        for (int r = c + 1; r < 4; r++)
            if (fabs(a[r][c]) > fabs(a[p][c]))
                p = r;
        if (fabs(a[p][c]) < 1e-30)
            return false;
        for (int k = 0; k < 8; k++) {
            double t = a[c][k];
            a[c][k] = a[p][k];
            a[p][k] = t;
        }
        double d = a[c][c];
        for (int k = 0; k < 8; k++)
            a[c][k] /= d;
        for (int r = 0; r < 4; r++)
            if (r != c && a[r][c] != 0) {
                double f = a[r][c];
                for (int k = 0; k < 8; k++)
                    a[r][k] -= f * a[c][k];
            }
    }
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 4; c++)
            o[4 * r + c] = a[r][c + 4];
    return true;
}

/* gamma_4 for float: the rounding bound of a 4-term float dot product, 4u / (1 - 4u) with u = 2^-24 (Higham) */
#define GAMMA4 (4.0 / 16777216.0 / (1.0 - 4.0 / 16777216.0))

static void mul_dd(const double x[16], const double y[16], double out[16])
{
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 4; c++)
            out[4 * r + c] = x[4 * r] * y[c] + x[4 * r + 1] * y[4 + c] + x[4 * r + 2] * y[8 + c] + x[4 * r + 3] * y[12 + c];
}

static void absm(const double x[16], double out[16])
{
    for (int i = 0; i < 16; i++)
        out[i] = fabs(x[i]);
}

/**
 * @brief now == cn K and before == cp K for one K (left), or now == K cn and before == K cp (right), up to the float
 * rounding of the game's own products: K from before (K = cp^-1 before, in double), now predicted as cn K, and each
 * element's difference held to the error bound of the two float products: gamma_4 (|cn| |K| + |cn cp^-1| |cp| |K|)
 * (the second term is before's rounding carried through cp^-1 to cn). No tolerance relative to the largest element:
 * that let a translation of ~2700 hide rotation terms off by ~2.7 (W14).
 */
static bool same_k(const float now[16], const float before[16], const double cn[16], const double cp[16], bool right)
{
    double ip[16], k[16], pred[16], m[16], t[16], ac[16], ak[16], am[16], ap[16], e1[16], e2[16], b[16];
    if (!inv4_d(cp, ip))
        return false;
    for (int i = 0; i < 16; i++)
        b[i] = before[i];
    if (!right) {
        mul_dd(ip, b, k);
        mul_dd(cn, k, pred);
        mul_dd(cn, ip, m);
    } else {
        mul_dd(b, ip, k);
        mul_dd(k, cn, pred);
        mul_dd(ip, cn, m);
    }
    absm(cn, ac);
    absm(k, ak);
    absm(m, am);
    absm(cp, ap);
    if (!right) {
        mul_dd(ac, ak, e1);
        mul_dd(ap, ak, t);
        mul_dd(am, t, e2);
    } else {
        mul_dd(ak, ac, e1);
        mul_dd(ak, ap, t);
        mul_dd(t, am, e2);
    }
    for (int i = 0; i < 16; i++)
        if (fabs(now[i] - pred[i]) > GAMMA4 * (e1[i] + e2[i]) + 1e-30)
            return false;
    return true;
}

bool nvn_objmotion_camera_explains(const float now[16], const float before[16], const float cam_now[16],
                                   const float cam_prev[16])
{
    for (int i = 0; i < 16; i++)
        if (!isfinite(now[i]) || !isfinite(before[i]) || !isfinite(cam_now[i]) || !isfinite(cam_prev[i]))
            return false;
    /* the block is the camera times an unchanged matrix, on either side, with the camera in the found layout or
     * transposed (W14: bank 5 row 8 stores cam^T K, K equal every frame) */
    double cn[16], cp[16], tn[16], tp[16];
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 4; c++) {
            cn[4 * r + c] = cam_now[4 * r + c];
            cp[4 * r + c] = cam_prev[4 * r + c];
            tn[4 * r + c] = cam_now[4 * c + r];
            tp[4 * r + c] = cam_prev[4 * c + r];
        }
    return same_k(now, before, cn, cp, false) || same_k(now, before, cn, cp, true) ||
           same_k(now, before, tn, tp, false) || same_k(now, before, tn, tp, true);
}

bool nvn_objmotion_block_changed(const uint8_t *a, uint32_t la, const uint8_t *b, uint32_t lb)
{
    if (la != lb)
        return true;
    uint32_t run = 0;
    for (uint32_t w = 0; w < la / 16; w++) {
        run = memcmp(a + 16 * w, b + 16 * w, 16) ? run + 1 : 0;
        if (run >= 4)
            return true;
    }
    return false;
}

static uint64_t mv_mix(uint64_t h)
{
    h ^= h >> 31;
    h *= 0x7fb5d329728ea185ull;
    h ^= h >> 27;
    h *= 0x81dadef4bc2dd44dull;
    return h ^ (h >> 33);
}

static mv_entry *mv_find(mv_table *t, uint64_t key, uint32_t nth, bool *fresh)
{
    if (!t->e) {
        t->e = calloc(MV_CAP, sizeof *t->e);
        if (!t->e)
            return NULL;
    }
    for (uint32_t i = (uint32_t)mv_mix(key + nth) & (MV_CAP - 1), k = 0; k < MV_CAP; k++, i = (i + 1) & (MV_CAP - 1)) {
        mv_entry *e = &t->e[i];
        if (!e->used) {
            if (!fresh || t->n >= MV_CAP / 2)
                return NULL;
            *fresh = true;
            memset(e, 0, sizeof *e);
            e->used = true;
            e->key = key;
            e->nth = nth;
            t->n++;
            return e;
        }
        if (e->key == key && e->nth == nth)
            return e;
    }
    return NULL;
}

bool nvn_objmotion_moved(replay *r, uint64_t vbuf, uint64_t iaddr, uint64_t program, uint32_t count, int32_t base)
{
    if (O.on == 2 || O.on == 4)
        return true;
    bool camera = false;
    for (uint32_t b = 0; b < NVN_UBO_SLOTS && !camera; b++)
        camera = nvn_motion_shared_bank(b) != 0;
    if (!camera)
        return false;
    nvn_gfx *gs = r->st;
    const uint8_t *bank[NVN_UBO_SLOTS];
    uint32_t len[NVN_UBO_SLOTS];
    for (uint32_t b = 0; b < NVN_UBO_SLOTS; b++) {
        uint64_t a = gs->ubo[NVN_STAGE_VERTEX][b].addr, size = gs->ubo[NVN_STAGE_VERTEX][b].size;
        uint32_t n = size < MV_BANK_BYTES ? (uint32_t)size : MV_BANK_BYTES;
        bool own = a && a != nvn_motion_shared_bank(b) && n && nvn_gpu_mapped(a, n);
        bank[b] = own ? r->mem + nvn_gpu_guest(a) : NULL;
        len[b] = own ? n : 0;
    }
    uint64_t key = mv_mix(mv_mix(mv_mix(vbuf) ^ iaddr) ^ program) ^ ((uint64_t)count << 32 | (uint32_t)base);
    if (!MV.cam_read) {
        MV.cam_read = true;
        MV.cam_ok[MV.cur] = nvn_motion_camera_raw(r, MV.cam[MV.cur]);
    }
    bool both = MV.cam_ok[MV.cur] && MV.cam_ok[MV.cur ^ 1];
    return nvn_objmotion_moved_banks(key, bank, len, both ? MV.cam[MV.cur] : NULL, both ? MV.cam[MV.cur ^ 1] : NULL);
}

/**
 * @brief RELIFT_OBJECT_MOTION_BLOCKS=<file>: appends the first 4 blocks a frame that the camera did not explain (for
 * telling why a draw counts as moved): frame, bank, row, the block now and before, the camera now and before (0s for
 * none), 16 floats each.
 */
static void mv_dump_block(uint32_t bank, uint32_t row, const float *x, const float *y, const float *cn, const float *cp)
{
    static FILE *f;
    static bool read;
    static uint64_t frame = ~0ull;
    static uint32_t n;
    if (!read) {
        read = true;
        const char *e = getenv("RELIFT_OBJECT_MOTION_BLOCKS");
        if (e && *e)
            f = fopen(e, "wb");
    }
    if (!f)
        return;
    if (frame != O.frames)
        frame = O.frames, n = 0;
    if (n++ >= 4)
        return;
    uint32_t hdr[4] = { 0x4b4c424du, (uint32_t)frame, bank, row };
    static const float zero[16];
    fwrite(hdr, sizeof hdr, 1, f);
    fwrite(x, 64, 1, f);
    fwrite(y, 64, 1, f);
    fwrite(cn ? cn : zero, 64, 1, f);
    fwrite(cp ? cp : zero, 64, 1, f);
    fflush(f);
}

/** @brief Rows of a and b (n of them) differ in a run of 4 that the camera does not explain. */
static bool rows_moved(const uint8_t *a, const uint8_t *b, uint32_t rows, const float *cn, const float *cp,
                       uint32_t bank)
{
    uint32_t i = 0;
    while (i + 4 <= rows) {
        if (memcmp(a + 16 * i, b + 16 * i, 16)) {
            uint32_t run = 1;
            while (i + run < rows && memcmp(a + 16 * (i + run), b + 16 * (i + run), 16))
                run++;
            /* cover the run with camera-explained 4-row blocks; rows left over (under 4) count as single rows */
            uint32_t j = i;
            while (j + 4 <= i + run) {
                float x[16], y[16];
                memcpy(x, a + 16 * j, 64);
                memcpy(y, b + 16 * j, 64);
                if (!cn || !nvn_objmotion_camera_explains(x, y, cn, cp)) {
                    mv_dump_block(bank, j, x, y, cn, cp);
                    MV.unexplained++;
                    return true;
                }
                MV.explained++;
                j += 4;
            }
            i += run;
        } else {
            i++;
        }
    }
    return false;
}

bool nvn_objmotion_moved_banks(uint64_t key, const uint8_t *const bank[], const uint32_t len[], const float *cam_now,
                               const float *cam_prev)
{
    mv_table *t = &MV.t[MV.cur];
    mv_entry *e = NULL;
    for (uint32_t nth = 0;; nth++) {
        bool fresh = false;
        e = mv_find(t, key, nth, &fresh);
        if (!e)
            return false;
        if (fresh)
            break;
    }
    e->off = t->blob_len;
    for (uint32_t b = 0; b < NVN_UBO_SLOTS; b++) {
        uint32_t n = len[b] < MV_BANK_BYTES ? len[b] : MV_BANK_BYTES;
        if (!bank[b] || !n)
            continue;
        if (t->blob_len + n > t->blob_cap) {
            uint32_t cap = t->blob_cap ? t->blob_cap * 2 : 1u << 20;
            uint8_t *nb = realloc(t->blob, cap);
            if (!nb)
                return false;
            t->blob = nb;
            t->blob_cap = cap;
        }
        memcpy(t->blob + t->blob_len, bank[b], n);
        t->blob_len += n;
        e->len[b] = (uint16_t)n;
    }
    MV.tested++;
    mv_table *pt = &MV.t[MV.cur ^ 1];
    mv_entry *p = pt->n ? mv_find(pt, key, e->nth, NULL) : NULL;
    if (!p)
        return false;
    const uint8_t *pa = t->blob + e->off, *pb = pt->blob + p->off;
    for (uint32_t b = 0; b < NVN_UBO_SLOTS; b++) {
        if ((e->len[b] || p->len[b]) &&
            (e->len[b] != p->len[b] || rows_moved(pa, pb, e->len[b] / 16, cam_now, cam_prev, b))) {
            MV.moved++;
            return true;
        }
        pa += e->len[b];
        pb += p->len[b];
    }
    return false;
}

/** @brief Starts the moved-draw test's next frame. */
static void mv_frame_end(void)
{
    MV.cur ^= 1;
    MV.cam_read = false;
    MV.cam_ok[MV.cur] = false;
    mv_table *t = &MV.t[MV.cur];
    if (t->e && t->n)
        memset(t->e, 0, MV_CAP * sizeof *t->e);
    t->n = 0;
    t->blob_len = 0;
}

/** @brief The motion draw's pipeline for triangle topology t (list, strip, fan) with primitive restart or not. */
static bool make_layout(void);

static VkPipeline make_pipe(uint32_t t, uint32_t restart)
{
    if (t < VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST || t > VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN)
        return NULL;
    VkPipeline *slot = &O.pipes[t - VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST][restart ? 1 : 0];
    if (*slot)
        return *slot;
    if (!O.layout && !make_layout())
        return NULL;
    VkPipelineShaderStageCreateInfo st[2] = {
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT,
          .module = O.vs, .pName = "main" },
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
          .module = O.fs, .pName = "main" },
    };
    VkPipelineVertexInputStateCreateInfo vi = { .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
    VkPipelineInputAssemblyStateCreateInfo ia = { .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
                                                  .topology = (VkPrimitiveTopology)t,
                                                  .primitiveRestartEnable = restart ? VK_TRUE : VK_FALSE };
    VkPipelineViewportStateCreateInfo vp = { .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
                                             .viewportCount = 1, .scissorCount = 1 };
    VkPipelineRasterizationStateCreateInfo rs = { .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
                                                  .polygonMode = VK_POLYGON_MODE_FILL,
                                                  .cullMode = VK_CULL_MODE_NONE,
                                                  .lineWidth = 1.0f };
    VkPipelineMultisampleStateCreateInfo ms = { .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
                                                .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT };
    VkPipelineColorBlendAttachmentState ba = { .colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT };
    VkPipelineColorBlendStateCreateInfo cb = { .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
                                               .attachmentCount = 1, .pAttachments = &ba };
    VkDynamicState dyn[2] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
    VkPipelineDynamicStateCreateInfo ds = { .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
                                            .dynamicStateCount = 2, .pDynamicStates = dyn };
    VkFormat fmt = VK_FORMAT_R16G16_SFLOAT;
    VkPipelineRenderingCreateInfo ri = { .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
                                         .colorAttachmentCount = 1, .pColorAttachmentFormats = &fmt };
    VkGraphicsPipelineCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = &ri,
                                        .stageCount = 2, .pStages = st, .pVertexInputState = &vi,
                                        .pInputAssemblyState = &ia, .pViewportState = &vp,
                                        .pRasterizationState = &rs, .pMultisampleState = &ms,
                                        .pColorBlendState = &cb, .pDynamicState = &ds, .layout = O.layout };
    if (VK(vkCreateGraphicsPipelines)(g.dev, NULL, 1, &ci, NULL, slot) != VK_SUCCESS)
        *slot = NULL;
    return *slot;
}

static bool make_layout(void)
{
    VkDescriptorSetLayoutBinding b = { 0, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL };
    VkDescriptorSetLayoutCreateInfo dl = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                                           .bindingCount = 1, .pBindings = &b };
    if (VK(vkCreateDescriptorSetLayout)(g.dev, &dl, NULL, &O.set_layout) != VK_SUCCESS)
        return false;
    VkPushConstantRange pr = { VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, 48 };
    VkPipelineLayoutCreateInfo pl = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1,
                                      .pSetLayouts = &O.set_layout, .pushConstantRangeCount = 1,
                                      .pPushConstantRanges = &pr };
    if (VK(vkCreatePipelineLayout)(g.dev, &pl, NULL, &O.layout) != VK_SUCCESS)
        return false;
    VkShaderModuleCreateInfo mv = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                    .codeSize = sizeof objmotion_vert, .pCode = objmotion_vert };
    VkShaderModuleCreateInfo mf = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                    .codeSize = sizeof objmotion_frag, .pCode = objmotion_frag };
    return VK(vkCreateShaderModule)(g.dev, &mv, NULL, &O.vs) == VK_SUCCESS &&
           VK(vkCreateShaderModule)(g.dev, &mf, NULL, &O.fs) == VK_SUCCESS;
}

typedef struct om_push {
    uint64_t cur, prev;
    int32_t first;
    uint32_t capacity;
    int32_t origin[2], size[2];
    int32_t flags, pad;
} om_push;
_Static_assert(sizeof(om_push) == 48, "objmotion push");

/** @brief scenein's motion hook: draws the paired draws' own motion over the camera's (see the file comment). */
static void hook(void *user, uint64_t cmd, uint64_t image, uint64_t view, uint32_t w, uint32_t h,
                 const rl_upscale_inputs *in)
{
    (void)user;
    if (!nvn_objmotion_on() || !O.pairs || O.on >= 3)
        return;
    /* the field is for the frame nvn_objmotion_field_for named, which may have ended already (its scene's depth
     * bound up to its present, so the field comes after nvn_objmotion_frame_end) */
    uint32_t s = 0, sb = 0, *before = NULL;
    /* O.want 0: a field made in the frame (a game's upscaler call), for the open frame */
    if (!O.first_seen) {
        O.first_seen = true;
        O.first_want = O.want;
        O.first_gen = O.gen;
        O.first_count = rl_drawpair_count(O.pairs);
        O.first_n = O.f[O.cur].n;
        /* the frame ended last: its captures, and how many were drawn on this field's depth image */
        const om_frame *pf = &O.f[(O.cur + RING - 1) % RING];
        O.first_prev_n = pf->n;
        O.first_prev_depth = 0;
        for (uint32_t i = 0; i < pf->n; i++)
            O.first_prev_depth += pf->draws[i].depth == in->depth.image;
    }
    uint32_t n = nvn_objmotion_field_pairs(O.want ? O.want - 1 : O.gen, &s, &sb, &before);
    O.hook_calls++;
    om_frame *f = &O.f[s], *fb = &O.f[sb];
    bool fb_ok = n && n != UINT32_MAX && fb->ended && fb->gen + 1 == f->gen && fb->n;
    if (!n || n == UINT32_MAX || !fb_ok || in->reset) {
        if (!n)
            O.hook_none++;
        else if (n == UINT32_MAX)
            O.hook_count++;
        else if (!fb_ok)
            O.hook_before++;
        else
            O.hook_reset++;
        free(before);
        return;
    }
    if (!O.layout && !make_layout()) {
        O.failed = true;
        free(before);
        return;
    }
    if (!f->pool) {
        VkDescriptorPoolSize ps = { VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 4 };
        VkDescriptorPoolCreateInfo pi = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 4,
                                          .poolSizeCount = 1, .pPoolSizes = &ps };
        if (VK(vkCreateDescriptorPool)(g.dev, &pi, NULL, &f->pool) != VK_SUCCESS) {
            free(before);
            return;
        }
    }
    VkDescriptorSet set;
    VkDescriptorSetAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                                       .descriptorPool = f->pool, .descriptorSetCount = 1,
                                       .pSetLayouts = &O.set_layout };
    if (VK(vkAllocateDescriptorSets)(g.dev, &ai, &set) != VK_SUCCESS) {
        free(before);
        return;
    }
    VkDescriptorImageInfo di = { .imageView = (VkImageView)(uintptr_t)in->depth.handle,
                                 .imageLayout = VK_IMAGE_LAYOUT_GENERAL };
    VkWriteDescriptorSet wr = { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .descriptorCount = 1,
                                .descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, .pImageInfo = &di };
    VK(vkUpdateDescriptorSets)(g.dev, 1, &wr, 0, NULL);
    VkCommandBuffer cb = (VkCommandBuffer)(uintptr_t)cmd;
    VkMemoryBarrier mb = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
                           .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT,
                           .dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT };
    VK(vkCmdPipelineBarrier)(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT,
                             VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT |
                                 VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                             0, 1, &mb, 0, NULL, 0, NULL);
    VkRenderingAttachmentInfo ca = { .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
                                     .imageView = (VkImageView)(uintptr_t)view,
                                     .imageLayout = VK_IMAGE_LAYOUT_GENERAL, .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD,
                                     .storeOp = VK_ATTACHMENT_STORE_OP_STORE };
    VkRect2D area = { { 0, 0 }, { w, h } };
    VkRenderingInfo ri = { .sType = VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = area, .layerCount = 1,
                           .colorAttachmentCount = 1, .pColorAttachments = &ca };
    bool y_up = in->clip_y_up;
    VkViewport vp = { 0, y_up ? (float)h : 0, (float)w, y_up ? -(float)h : (float)h, 0, 1 };
    VK(vkCmdBeginRendering)(cb, &ri);
    VK(vkCmdSetViewport)(cb, 0, 1, &vp);
    VK(vkCmdSetScissor)(cb, 0, 1, &area);
    VK(vkCmdBindDescriptorSets)(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, O.layout, 0, 1, &set, 0, NULL);
    for (uint32_t i = 0; i < n; i++) {
        if (before[i] == RL_DRAWPAIR_NONE || before[i] >= fb->n) {
            O.unpaired++;
            continue;
        }
        const om_draw *d = &f->draws[i], *e = &fb->draws[before[i]];
        /* only the scene's own draws: a shadow map's positions are in the light's clip space */
        if (d->capacity != e->capacity || (d->indexed && !d->ibuf) || d->depth != in->depth.image) {
            O.other_target++;
            continue;
        }
        om_push p = { .cur = f->gpu + d->at + PC_RECORDS, .prev = fb->gpu + e->at + PC_RECORDS,
                      .first = d->indexed ? d->base : d->first, .capacity = d->capacity,
                      .origin = { (int32_t)in->in.x, (int32_t)in->in.y }, .size = { (int32_t)w, (int32_t)h },
                      .flags = (y_up ? 2 : 0) };
        VK(vkCmdPushConstants)(cb, O.layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof p, &p);
        VkPipeline pipe = make_pipe(d->topology, d->indexed && d->restart);
        if (!pipe)
            continue;
        VK(vkCmdBindPipeline)(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
        if (d->indexed) {
            VK(vkCmdBindIndexBuffer)(cb, d->ibuf, d->ioff, (VkIndexType)d->ivk);
            VK(vkCmdDrawIndexed)(cb, d->count, 1, 0, d->base, 0);
        } else {
            VK(vkCmdDraw)(cb, d->count, 1, (uint32_t)d->first, 0);
        }
        O.drawn++;
    }
    VK(vkCmdEndRendering)(cb);
    dump_setup();
    if (O.dump_dir[0] && O.frames % O.dump_every == 0) {
        uint64_t bytes = (uint64_t)w * h * 4;
        if (f->dump.size < bytes) {
            if (f->dump.buf)
                nvn_vk_staging_free(&f->dump);
            if (!dump_buffer_new(&f->dump, bytes))
                memset(&f->dump, 0, sizeof f->dump);
        }
        if (f->dump.buf) {
            VkMemoryBarrier tb = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
                                   .srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                                   .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT };
            VK(vkCmdPipelineBarrier)(cb, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                     0, 1, &tb, 0, NULL, 0, NULL);
            VkBufferImageCopy bc = { .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
                                     .imageExtent = { w, h, 1 } };
            VK(vkCmdCopyImageToBuffer)(cb, (VkImage)(uintptr_t)image, VK_IMAGE_LAYOUT_GENERAL, f->dump.buf, 1, &bc);
            f->dump_w = w;
            f->dump_h = h;
            f->dump_frame = O.frames + 1;
        }
    }
    VkMemoryBarrier mb2 = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
                            .srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                            .dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT |
                                             VK_ACCESS_TRANSFER_READ_BIT };
    VK(vkCmdPipelineBarrier)(cb, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb2, 0,
                             NULL, 0, NULL);
    free(before);
}

void nvn_objmotion_frame_end(void)
{
    mv_frame_end();
    if (!O.pairs) /* frame numbers start with the first capture, like O.frames (dump and records names) */
        return;
    {
        /* keep the ended frame's pairing: its field may come after this (see the hook) */
        om_frame *e = &O.f[O.cur];
        uint32_t n = rl_drawpair_count(O.pairs);
        e->npaired = 0;
        if (n) {
            uint32_t *b = realloc(e->before, n * sizeof *b);
            if (b) {
                e->before = b;
                rl_drawpair_pair(O.pairs, b);
                e->npaired = n;
            }
        }
        e->ended = true;
    }
    O.gen++;
    O.frames++;
    if (O.f[O.cur].n)
        O.frames_captured++;
    if (O.frames % 300 == 0)
        rl_log(RL_LOG_INFO, "nvn",
               "object motion: of 300 frames %llu had captures; motion hook called %llu times, skipped for no "
               "captures %llu, pairing count %llu, none the frame before %llu, field reset %llu; for an ended frame %llu "
               "(last: field for frame %llu, frame %llu open); first call: asked %llu (0 none), open %llu, pairing %u, "
               "captures %u, frame ended last %u captures (%u on this depth); records files %llu",
               (unsigned long long)O.frames_captured, (unsigned long long)O.hook_calls,
               (unsigned long long)O.hook_none, (unsigned long long)O.hook_count, (unsigned long long)O.hook_before,
               (unsigned long long)O.hook_reset, (unsigned long long)O.hook_ended, (unsigned long long)O.hook_gen,
               (unsigned long long)O.hook_open, (unsigned long long)O.first_want, (unsigned long long)O.first_gen,
               O.first_count, O.first_n, O.first_prev_n, O.first_prev_depth, (unsigned long long)O.recs_written);
    if (O.frames % 300 == 0)
        O.frames_captured = O.hook_calls = O.hook_none = O.hook_count = O.hook_before = O.hook_reset =
            O.hook_ended = 0;
    if (O.frames % 300 == 0)
        O.first_seen = false;
    if (O.frames % 300 == 0)
        rl_log(RL_LOG_INFO, "nvn",
               "object motion: %.1f draws captured a frame, %.1f drawn with a pair, %.1f with no pair, %.1f without a "
               "variant or not capturable, %.1f over the arena, %.1f on another depth target; moved test: %.1f "
               "tested, %.1f moved a frame (4x4 blocks: %.1f explained by the camera, %.1f not)",
               O.captured / 300.0, O.drawn / 300.0, O.unpaired / 300.0, O.skipped / 300.0, O.full / 300.0,
               O.other_target / 300.0, MV.tested / 300.0, MV.moved / 300.0, MV.explained / 300.0,
               MV.unexplained / 300.0);
    if (O.frames % 300 == 0)
        MV.tested = MV.moved = MV.explained = MV.unexplained = 0;
    if (O.frames % 300 == 0)
        rl_log(RL_LOG_INFO, "nvn",
               "object motion: not captured for: other stages %llu, xfb %llu, counters %llu, instanced %llu, not "
               "triangles %llu, no variant %llu, no slot %llu, not moved %llu",
               (unsigned long long)g_why[0], (unsigned long long)g_why[1], (unsigned long long)g_why[2],
               (unsigned long long)g_why[3], (unsigned long long)g_why[4], (unsigned long long)g_why[5],
               (unsigned long long)g_why[6], (unsigned long long)g_why[7]);
    if (O.frames % 300 == 0)
        memset(g_why, 0, sizeof g_why);
    if (O.frames % 300 == 0)
        O.captured = O.drawn = O.unpaired = O.skipped = O.full = O.other_target = 0;
    O.cur = (O.cur + 1) % RING;
    om_frame *f = &O.f[O.cur];
    dump_write(f);
    rec_write(f);
    f->n = 0;
    f->used = 0;
    f->banks_len = 0;
    f->gen = O.gen;
    f->ended = false;
    f->npaired = 0;
    if (f->pool)
        VK(vkResetDescriptorPool)(g.dev, f->pool, 0);
    rl_drawpair_begin(O.pairs);
}