#include "nvn_memory.h"
/**
 * @file nvn_texset.c
 * @brief The texture set (descriptor set 2) the translated programs sample
 * through: the guest's texture and sampler pools as descriptor arrays
 * indexed by pool id.
 *
 * Binding 0 holds the sampler pool, binding 1 + 10 kind + dim the textures
 * of numeric kind kind (0 float, 1 signed, 2 unsigned) seen as dimension
 * dim (the translator's Dim), binding 31 a storage buffer with a word per
 * texture id (its Dim in bits 0..8, its numeric kind from bit 8, which the
 * programs select the array of a bound handle with), and binding 32 + 8 kind + dim the images registered with
 * nvnTexturePoolRegisterImage as storage images of the translator's
 * ImageKind kind and ImageDim dim: formatted kinds through a view of the
 * image's own numeric kind, raw kinds through an unsigned view of the
 * access size, atomics through R32ui. One set serves every draw; an element is written the
 * first time a draw reads its handle, and written again when the pool
 * entry changed. Elements no draw named are left unwritten (the arrays are
 * partially bound), and the programs only read the ones their handles name.
 */
#include "nvn_vk.h"
#include "nvn_rec.h"
#include "nvn_slots.h"

#include <relift/frame.h>
#include <relift/settings.h>
#include <relift/upscale.h>

#include <math.h>
#include <stdlib.h>

#define SAMPLERS 4096u
#define SAMPLER_DESCRIPTORS (g.integer_sampler_bank ? 2u * SAMPLERS : SAMPLERS)
#define KINDS 3u
#define DIMS 9u
#define DIMS_BINDING 31u
#define IMAGE_KINDS 9u
#define IMAGE_DIMS 6u
#define IMAGE_BINDING(k, d) (32u + 8u * (k) + (d))

enum { IK_FLOAT, IK_SINT, IK_UINT, IK_RAW8, IK_RAW16, IK_RAW32, IK_RAW64, IK_RAW128, IK_ATOMIC32 };
enum { ID_1D, ID_BUFFER, ID_1D_ARRAY, ID_2D, ID_2D_ARRAY, ID_3D };

enum { DIM_1D, DIM_2D, DIM_3D, DIM_CUBE, DIM_1D_ARRAY, DIM_2D_ARRAY, DIM_CUBE_ARRAY, DIM_2D_MS, DIM_2D_MS_ARRAY };

/** @brief How many replaced views one batch holds before the replacing bind waits for the device instead. */
#define DEAD_VIEWS 512u

/** @brief When nvn_texset_sync_named last refreshed an id: the frame (present + 1), watch stamp and GPU write stamp. */
struct named_stamp {
    uint64_t frame, watch, written;
};

static struct {
    bool tried, ok;
    /**
     * @brief Texture ids the arrays hold: as many as the device's
     * update-after-bind sampled image budget allows across the kind and
     * dimension arrays, at most the 2^20 a handle can name.
     */
    uint32_t ntex;
    /**
     * @brief The storage image arrays the layout declares (bit k * IMAGE_DIMS + d for kind k and dimension d): those
     * the shader table's programs use (all when the table does not say).
     */
    uint64_t img_used;
    /**
     * @brief Slots that also hold storage images: as many as the device's update-after-bind storage image budget
     * allows across the declared arrays, at most ntex.
     */
    uint32_t nimg;
    /**
     * @brief Texture ids and slots. A handle names one of 2^20 texture ids, the arrays hold ntex slots: the ids below
     * pinned are their own slots (a program that reads a handle out of memory names the id, which the host cannot
     * rewrite). pinned is all but a sixteenth of the slots, so every id of a texture pool up to that size (an id is an
     * index into the pool) has a slot of its own. The others share the slots from pinned on: id_slot maps an id to its
     * slot plus one and slot_id a slot to its id plus one (0: free). Slots are handed out from the free stack, then in turn; taking one that holds a
     * texture waits for the work that may still use it. Everything below is indexed by slot, and the handle a program
     * reads from a constant bank has its id replaced by the slot.
     */
    nvn_slots slots;
    /** @brief The ids nvn_texset_sync_registered keeps in their slots, the flag of each (by id below the pinned ones) and the frame it last refreshed them. */
    uint32_t *synced, nsynced, capsynced;
    bool *is_synced;
    uint64_t sync_frame;
    /** @brief The frame (present + 1) the full sweep of the synced ids last ran in. */
    uint64_t swept_frame;
    /** @brief By id: when nvn_texset_sync_named last refreshed it (NULL until its first use). */
    struct named_stamp *named_at;
    /**
     * @brief What the last refresh of every synced id saw: the watch stamp (nvn_watch_stamp), the synced count and the
     * GPU write stamp; and the synced ids whose image has no write watch, which every frame checks by their bytes.
     */
    uint64_t seen_stamp, seen_written;
    uint32_t seen_count;
    uint32_t *loose, nloose, caploose;
    VkDescriptorSetLayout layout;
    VkDescriptorPool pool;
    VkDescriptorSet set;
    staging dims;
    /** @brief A host-cached copy of dims' words (RELIFT_NVN_DIMS_SHADOW): dims is mapped device memory, uncached on
     * devices that share memory with the CPU, so a draw reads the copy. */
    uint32_t *dims_host;
    /** @brief nvn_texset_gen at the last sweep of the registered textures (RELIFT_NVN_SWEEP_QUIET). */
    uint64_t sweep_gen;
    /** @brief RELIFT_NVN_SWEEP_LOG: the watch write log's cursor and map generation, and the synced textures by
     * storage (lo, hi, id) for the generation and count they were made for, with the ones always visited. */
    uint64_t log_cursor, log_map_gen;
    struct sweep_ent {
        uint64_t lo, hi;
        uint32_t id;
    } *by_storage;
    uint32_t nby, capby, *always, nalways, capalways, index_count;
    uint64_t index_gen;
    /** @brief The image each texture id's elements hold, the guest texture and view bytes registered then, and the views made for a texture view. */
    vimg **tex_img;
    uint64_t *tex_guest;
    /** @brief For each slot, the nvn_vk_flush_epoch when a draw last bound it; and when a program last read handles from memory. */
    uint64_t *tex_epoch, bindless_epoch;
    /**
     * @brief Each texture slot's sampled-image bindings that hold a live descriptor, bit kind * DIMS + dim: every other
     * binding of the slot holds the null descriptor, so null_rest writes only these (RELIFT_NVN_NULL_ALL=1 writes all).
     */
    uint32_t *tex_live;
    /** @brief Slots bound since the last nvn_texset_uses_recorded (their epoch reads as busy until then), and whether a program that reads handles from memory ran since. */
    uint32_t *bound, nbound;
    bool *stores;
    bool bindless_busy;
    /** @brief The slot rebinds that waited for the device, and those that did not because no unfinished work used the slot. */
    uint64_t rebind_flushed, rebind_free;
    /** @brief Why a slot was rewritten (a different texture, the same texture with another view, the same texture in another host image), and the distinct slots rewritten since the last nvn_texset_rewrite_report. */
    uint64_t why_texture, why_view, why_image;
    uint8_t *rewritten;
    uint64_t distinct;
    /**
     * @brief The slot ring for handles a program reads from a bank (their slot is host-chosen: the bank copy holds it, not
     * the id): slots ring_lo to ring_lo + ring_n, each free once the batch that last used it has finished (slot_seq: the
     * serial of that batch, UINT64_MAX while a draw bound to it is not yet in a batch). dyn_of maps an id below the pinned
     * ones to its ring slot plus one, ring_owner a ring slot to its id plus one.
     */
    uint32_t ring_lo, ring_n, ring_cur;
    uint64_t *slot_seq;
    uint32_t *dyn_of, *ring_owner;
    /** @brief Each slot's write serial: moves with every write of what the slot holds (slot_touch). */
    uint32_t *slot_ser;
    /** @brief Whether bind_texture_slot's last bind took its texture as its id's registration snapshot described it. */
    bool last_by_snap;
    bool last_null;
    uint32_t *null_ser;
    uint64_t ring_taken, ring_exhausted;
    /** @brief The most ring slots held by unfinished batches at once, sampled at every 8th take, since the last nvn_texset_ring_stats. */
    uint32_t ring_high;
    /** @brief The bind now being made reads its handle from a bank (nvn_texset_bind, nvn_texset_separate_texture): it may take a ring slot. */
    bool dynamic;
    /** @brief nvn_texset_sync_registered is binding: its binds are not uses of the slots. */
    bool syncing;
    /** @brief Storage views replaced while unfinished batches may still read them: destroyed when the recording slot's batch has run. */
    VkImageView dead_views[NVN_SLOTS][DEAD_VIEWS];
    uint32_t ndead_views[NVN_SLOTS];
    uint32_t cur_slot;
    /** @brief The epoch of the last use of the slot bind_texture_slot bound last, as it was before this bind (0: a fresh slot). */
    uint64_t last_was;
    /** @brief The kind of each texture id's bound view (its format's sampled type). */
    uint32_t *tex_kind;
    uint8_t (*tex_view)[NVN_VIEW_KEPT];
    VkImageView (*tex_views)[DIMS];
    /** @brief The storage views written for each image id, by binding (32 onwards). */
    VkImageView (*img_views)[IMAGE_KINDS * 8u];
    /** @brief The level each texture id's view starts at. */
    uint32_t *tex_level;
    /** @brief The target and layers (first, count: 0 for the rest) of each slot's view, which storage images follow. */
    uint32_t *tex_target, *tex_layer, *tex_layers;
    /**
     * @brief Storage images are indexed by the same slot as the sampled arrays: a program reads one handle word
     * both ways, so a texture registered as an image takes a slot below nimg.
     * img_done[slot]: the storage descriptors of the slot are written for what the sampled ones hold.
     */
    bool *img_done;
    /**
     * @brief How formatted surface accesses reach each slot's storage image: NVN_SURFACE_DIRECT through the view of
     * its own numeric kind, NVN_SURFACE_RGB9E5 (every E5B9G9R9 image) through its 32-bit raw view, which moves the
     * texels unchanged as the console's formatted accesses to the format do (it has no shared-exponent surface
     * encoder, so programs pack the format themselves), NVN_SURFACE_NONE when neither is possible.
     */
    uint8_t *img_surface;
    /** @brief The sampler each sampler id's element holds and the builder bytes it was made from. */
    VkSampler *samplers;
    /**
     * @brief The sampler an id with no registered sampler reads: nearest, repeating, base level only (inferred: the
     * all-zero descriptor a pool entry that was never written holds; a handle without a sampler, such as a texel
     * fetch handle, names sampler id 0).
     */
    VkSampler fallback;
    uint64_t (*sampler_bytes)[16];
    /** @brief The create info of each sampler id's host sampler (its pNext dropped, the reduction mode kept beside). */
    nvn_sampler_info *sampler_info;
} t;

/** @brief Test override of narrow_on (-1: the setting). */
static int narrow_forced = -1;

void nvn_texset_narrow_force(int on) { narrow_forced = on; }

/**
 * @brief RELIFT_NVN_SWEEP_NARROW (default on, 0 off; the measuring switch, in-run A/B with RELIFT_NVN_AB=<NAME>:30):
 * the registered sweep visits only the textures that can have changed. It turns on together the texture set generation
 * that ignores ring slot writes (RELIFT_NVN_TEXSET_PINNED_GEN), the quiet refresh skip (RELIFT_NVN_SWEEP_QUIET), the
 * visit by watch write log (RELIFT_NVN_SWEEP_LOG) and the valid key that only real changes move (RELIFT_NVN_GEN_CUTS);
 * each of those stays on by default and 0 turns it off singly.
 */
bool nvn_texset_narrow_on(void)
{
    static int on = -1;
    static int8_t is_ab = -1;
    if (narrow_forced >= 0)
        return narrow_forced;
    return nvn_flag_on("RELIFT_NVN_SWEEP_NARROW", &on, &is_ab) != 0;
}

/** @brief RELIFT_NVN_TEXSET_PINNED_GEN; -1 until read. */
static int pinned_gen_on = -1;
static int8_t pinned_gen_ab = -1;

void nvn_texset_pinned_gen_force(int on) { pinned_gen_on = on; }

/**
 * @brief Notes a write of slot sl for the texture set generation (nvn_texset_gen, which RELIFT_NVN_SWEEP_QUIET reads).
 * With RELIFT_NVN_TEXSET_PINNED_GEN=1 (lanes/replay/design-texsync.md, piece 1) a write of a dynamic ring slot does not
 * move it: the sweep reads only the pinned slots (an id's own slot), which a ring write never changes, so a game that
 * binds per draw (every draw takes a ring slot) no longer keeps every sweep from being quiet.
 */
/**
 * @brief Per-id dirtying of the registered sweep. An id is visited only when
 * something that decides its slot may have changed since its last visit: its registration (the pending list), a write
 * of its own slot, its texture object replaced (nvn_texset_note_replaced), anything that can change every id (sampler
 * registrations, objects freed, host images freed, pool spans: all marked), or its bytes (the image's write watch,
 * nvn_vk_refresh_quiet). Every other id keeps its last result. Check mode visits the skipped ids too and logs each one
 * whose visit changed its slot, image or uploads.
 */
static struct {
    uint8_t *dirty;
    uint64_t all_gen;
    uint64_t seen_all, seen_pool;
    pthread_mutex_t mu;
    uint64_t replaced[256];
    uint32_t nreplaced;
    bool overflow;
    uint64_t visited, skipped, diffs;
    /** @brief Sweeps that marked every id, replaced objects marked, and visits of ids clean but for their refresh. */
    uint64_t all_marks, rep_marks, not_quiet;
    /** @brief Ids newly marked, by cause: a write of their slot, a registration, a replaced object. */
    uint64_t by_slot, by_reg, by_rep;
    /** @brief Check mode: ids a guest thread registered after a sync took the pending ids, until a sync takes them,
     * and how many binds read one of them before that (a real miss) or were overflowed. */
    uint32_t late[256], nlate;
    uint64_t late_seen, late_binds, late_over;
} sd = { .mu = PTHREAD_MUTEX_INITIALIZER };

/** @brief Check mode: a bind of id outside the registered sync while id is late is a miss of the dirty marks. */
static void sweep_late_bind(uint32_t id)
{
    for (uint32_t i = 0; i < sd.nlate; i++)
        if (sd.late[i] == id) {
            sd.late_binds++;
            sd.diffs++;
            rl_log(RL_LOG_WARN, "nvn",
                   "sweep check: id %u was bound by a draw after its late registration and before a sync took it",
                   id);
            return;
        }
}

/** @brief Check mode: a sync took id from the pending list: it is no longer late. */
static void sweep_late_taken(uint32_t id)
{
    for (uint32_t i = 0; i < sd.nlate; i++)
        if (sd.late[i] == id) {
            sd.late[i] = sd.late[--sd.nlate];
            return;
        }
}

static int sweep_dirty_cache = -1;

static int sweep_dirty(void) { return sweep_dirty_cache < 0 ? 1 : sweep_dirty_cache; }

void nvn_texset_sweep_dirty_force(int on) { sweep_dirty_cache = on; }

void nvn_texset_note_replaced(uint64_t addr)
{
    if (nvn_tex_snapshot_on())
        return;
    pthread_mutex_lock(&sd.mu);
    if (sd.nreplaced < 256)
        sd.replaced[sd.nreplaced++] = addr;
    else
        sd.overflow = true;
    pthread_mutex_unlock(&sd.mu);
}

void nvn_texset_sweep_counts(uint64_t *visited, uint64_t *skipped, uint64_t *diffs)
{
    *visited = sd.visited;
    *skipped = sd.skipped;
    *diffs = sd.diffs;
}

/**
 * @brief What the registered sweeps did, for RELIFT_NVN_DRAW_PHASES (nvn_texset_phase_report): sweeps by path (full with
 * every id weighed, quiet = the generation unmoved, by the write log), the ids those sweeps held, and per rule the ids
 * passed over without a visit (quiet refresh clean, dirty marks clean) and those refreshed.
 */
static struct {
    uint64_t sweeps, full, quiet, by_log, log_lost, ids, quiet_skip, dirty_skip, refreshed, rebuilds, log_visits;
} sw;

/** @brief Sweeps by the write log and the ids they visited, since boot (never reset). */
static uint64_t log_sweeps_total, log_visits_total;

/** @brief The sweeps taken by the write log since boot, and the ids they visited by it, for tests. */
void nvn_texset_log_counts(uint64_t *sweeps, uint64_t *visits)
{
    *sweeps = log_sweeps_total;
    *visits = log_visits_total;
}

static void ml_mark(uint32_t id);

/** @brief Marks the ids the events since the last sweep may have changed (see sd). */
static void sweep_mark(void)
{
    uint64_t all = __atomic_load_n(&sd.all_gen, __ATOMIC_ACQUIRE), pg = nvn_pool_generation();
    pthread_mutex_lock(&sd.mu);
    uint64_t rep[256];
    uint32_t n = sd.nreplaced;
    bool over = sd.overflow;
    memcpy(rep, sd.replaced, sizeof rep[0] * n);
    sd.nreplaced = 0;
    sd.overflow = false;
    pthread_mutex_unlock(&sd.mu);
    if (over || all != sd.seen_all || pg != sd.seen_pool) {
        memset(sd.dirty, 1, t.ntex);
        sd.all_marks++;
        sd.seen_all = all;
        sd.seen_pool = pg;
        return;
    }
    sd.rep_marks += n;
    for (uint32_t k = 0; k < n; k++)
        for (uint32_t i = 0; i < t.nsynced; i++)
            if (t.tex_guest[t.synced[i]] == rep[k]) {
                sd.by_rep += !sd.dirty[t.synced[i]];
                if (!sd.dirty[t.synced[i]])
                    ml_mark(t.synced[i]);
                sd.dirty[t.synced[i]] = 1;
            }
}

#define ML_RANGES 1024u

#define ML_UNKNOWN 0xffu

static struct {
    bool tried, ok, valid, sweeping, walking, check, mark_over;
    int forced;

    uint32_t at;
    uint32_t cap, *pos, *ver;
    uint8_t *cls, *lz, *inq, *ina;
    uint64_t (*key)[2];
    uint32_t *markq, nmark, *evq, nev, *alist, nalist;
    struct ml_ent {
        uint64_t lo, hi;
        uint32_t id, ver;
    } *ix, *ixs, *ixn;
    uint32_t nix, nixn, capixn;
    uint64_t longest;
    uint64_t ranges[ML_RANGES][2];
    uint32_t nranges;
    bool range_over;
    uint64_t cursor, map_gen;
    uint32_t *heap, nheap, *hs, sweep_no, *flip, nflip, *lbuf;
    uint64_t sweeps, fell_back, fell_into, weighed, misses, rebuilds;
} ml = { .forced = -1, .at = UINT32_MAX };

void nvn_texset_sweep_list_force(int on) { ml.forced = on; }

void nvn_texset_sweep_list_check_force(bool on) { ml.check = on; }

void nvn_texset_sweep_list_counts(uint64_t out[6])
{
    out[0] = ml.sweeps;
    out[1] = ml.fell_back;
    out[2] = ml.fell_into;
    out[3] = ml.weighed;
    out[4] = ml.misses;
    out[5] = ml.rebuilds;
}

static bool sweep_list_on(void) { return ml.forced < 0 ? true : ml.forced != 0; }

static bool ml_make(void)
{
    if (ml.tried)
        return ml.ok;
    ml.tried = true;
    uint32_t n = t.ntex;
    ml.cap = n;
    ml.pos = calloc(n, sizeof *ml.pos);
    ml.ver = calloc(n, sizeof *ml.ver);
    ml.cls = malloc(n);
    ml.lz = calloc(n, 1);
    ml.inq = calloc(n, 1);
    ml.ina = calloc(n, 1);
    ml.key = calloc(n, sizeof *ml.key);
    ml.markq = malloc(n * sizeof *ml.markq);
    ml.evq = malloc(n * sizeof *ml.evq);
    ml.alist = malloc(n * sizeof *ml.alist);
    ml.ix = malloc(n * sizeof *ml.ix);
    ml.ixs = malloc(n * sizeof *ml.ixs);
    ml.heap = malloc(n * sizeof *ml.heap);
    ml.hs = calloc(n, sizeof *ml.hs);
    ml.flip = malloc(n * sizeof *ml.flip);
    ml.lbuf = malloc(n * sizeof *ml.lbuf);
    ml.ok = ml.pos && ml.ver && ml.cls && ml.lz && ml.inq && ml.ina && ml.key && ml.markq && ml.evq && ml.alist &&
            ml.ix && ml.ixs && ml.heap && ml.hs && ml.flip && ml.lbuf;
    if (!ml.ok)
        return false;
    memset(ml.cls, ML_UNKNOWN, n);
    for (uint32_t i = 0; i < t.nsynced; i++)
        ml.pos[t.synced[i]] = i;
    return true;
}

static bool ml_ahead(uint32_t id) { return ml.sweeping && (ml.at == UINT32_MAX || ml.pos[id] > ml.at); }

static void ml_push(uint32_t id)
{
    if (ml.hs[id] == ml.sweep_no)
        return;
    ml.hs[id] = ml.sweep_no;
    uint32_t p = ml.pos[id], i = ml.nheap++;
    while (i && ml.heap[(i - 1) / 2] > p) {
        ml.heap[i] = ml.heap[(i - 1) / 2];
        i = (i - 1) / 2;
    }
    ml.heap[i] = p;
}

static uint32_t ml_pop(void)
{
    uint32_t top = ml.heap[0], last = ml.heap[--ml.nheap], i = 0;
    for (;;) {
        uint32_t c = 2 * i + 1;
        if (c >= ml.nheap)
            break;
        if (c + 1 < ml.nheap && ml.heap[c + 1] < ml.heap[c])
            c++;
        if (ml.heap[c] >= last)
            break;
        ml.heap[i] = ml.heap[c];
        i = c;
    }
    if (ml.nheap)
        ml.heap[i] = last;
    return top;
}

static void ml_mark(uint32_t id)
{
    if (!ml.ok || id >= t.slots.pinned)
        return;
    if (ml.sweeping && t.is_synced[id] && (ml.at == UINT32_MAX || ml.pos[id] >= ml.at)) {
        if (!ml.walking && ml.pos[id] != ml.at)
            ml_push(id);
        return;
    }
    if (ml.nmark == ml.cap) {
        ml.mark_over = true;
        return;
    }
    ml.markq[ml.nmark++] = id;
}

static void ml_event(uint32_t id)
{
    if (ml_ahead(id)) {
        if (!ml.walking)
            ml_push(id);
        return;
    }
    if (ml.inq[id])
        return;
    ml.inq[id] = 1;
    ml.evq[ml.nev++] = id;
}

void nvn_texset_image_event(const vimg *v)
{
    if (!ml.ok || !v)
        return;
    pthread_mutex_lock(&sd.mu);
    if (ml.nranges < ML_RANGES) {
        ml.ranges[ml.nranges][0] = v->storage;
        ml.ranges[ml.nranges][1] = v->storage + (v->d.size ? v->d.size : 1);
        ml.nranges++;
    } else {
        ml.range_over = true;
    }
    pthread_mutex_unlock(&sd.mu);
}

static bool ml_live(const struct ml_ent *e)
{
    return ml.ver[e->id] == e->ver && (ml.cls[e->id] == NVN_QUIET_WRITTEN || ml.cls[e->id] == NVN_QUIET_WATCHED);
}

static void ml_range(uint64_t lo, uint64_t hi)
{
    uint32_t a = 0, b = ml.nix;
    while (a < b) {
        uint32_t m = a + (b - a) / 2;
        if (ml.ix[m].lo < hi)
            a = m + 1;
        else
            b = m;
    }
    for (uint32_t j = a; j-- > 0 && ml.ix[j].lo + ml.longest > lo;)
        if (ml.ix[j].hi > lo && ml_live(&ml.ix[j]))
            ml_event(ml.ix[j].id);
    for (uint32_t j = 0; j < ml.nixn; j++)
        if (ml.ixn[j].lo < hi && ml.ixn[j].hi > lo && ml_live(&ml.ixn[j]))
            ml_event(ml.ixn[j].id);
}

static bool ml_poll(void)
{
    enum { MAX_LOG = 2048 };
    static uint64_t buf[MAX_LOG][2], evs[ML_RANGES][2];
    uint32_t n = nvn_watch_log_read(&ml.cursor, &ml.map_gen, buf, MAX_LOG);
    if (n == UINT32_MAX)
        return false;
    for (uint32_t k = 0; k < n; k++)
        ml_range(buf[k][0], buf[k][1]);
    pthread_mutex_lock(&sd.mu);
    bool over = ml.range_over;
    uint32_t m = ml.nranges;
    memcpy(evs, ml.ranges, m * sizeof evs[0]);
    ml.nranges = 0;
    ml.range_over = false;
    pthread_mutex_unlock(&sd.mu);
    if (over)
        return false;
    for (uint32_t k = 0; k < m; k++)
        ml_range(evs[k][0], evs[k][1]);
    return true;
}

static bool ml_loose_bit(const vimg *v) { return v && !v->watch.on && v->d.target != NVN_TARGET_BUFFER; }

static void ml_classify(uint32_t id)
{
    vimg *v = t.tex_img[id];
    bool lz = ml_loose_bit(v);
    if (lz != ml.lz[id]) {
        ml.lz[id] = lz;
        if (!ml.walking)
            ml.flip[ml.nflip++] = id;
    }
    int why = v && t.tex_guest[id] ? nvn_vk_quiet_reason(v) : NVN_QUIET_NOT;
    if (why != NVN_QUIET_WRITTEN && why != NVN_QUIET_WATCHED) {
        ml.cls[id] = NVN_QUIET_NOT;
        if (!ml.ina[id]) {
            ml.ina[id] = 1;
            ml.alist[ml.nalist++] = id;
        }
        return;
    }
    uint64_t lo = v->storage, hi = v->storage + (v->d.size ? v->d.size : 1);
    if (why == NVN_QUIET_WATCHED) {
        lo = v->watch.addr < lo ? v->watch.addr : lo;
        hi = v->watch.addr + v->watch.size > hi ? v->watch.addr + v->watch.size : hi;
    }
    if (ml.cls[id] == why && ml.key[id][0] == lo && ml.key[id][1] == hi)
        return;
    if (ml.nixn == ml.capixn) {
        uint32_t cap = ml.capixn ? 2 * ml.capixn : 1024;
        void *p = realloc(ml.ixn, cap * sizeof *ml.ixn);
        if (!p) {
            ml.cls[id] = NVN_QUIET_NOT;
            if (!ml.ina[id]) {
                ml.ina[id] = 1;
                ml.alist[ml.nalist++] = id;
            }
            return;
        }
        ml.ixn = p;
        ml.capixn = cap;
    }
    ml.cls[id] = (uint8_t)why;
    ml.key[id][0] = lo;
    ml.key[id][1] = hi;
    ml.ixn[ml.nixn++] = (struct ml_ent){ lo, hi, id, ++ml.ver[id] };
}

static int ml_ent_cmp(const void *a, const void *b)
{
    const struct ml_ent *x = a, *y = b;
    return x->lo < y->lo ? -1 : x->lo > y->lo;
}

static void ml_merge(bool all)
{
    if (!all && ml.nixn < 1024 && (uint64_t)ml.nixn * 8 < ml.nix)
        return;
    if (ml.nixn > 1)
        qsort(ml.ixn, ml.nixn, sizeof *ml.ixn, ml_ent_cmp);
    uint32_t i = 0, j = 0, n = 0;
    ml.longest = 0;
    while (i < ml.nix || j < ml.nixn) {
        bool from_new = i == ml.nix || (j < ml.nixn && ml.ixn[j].lo < ml.ix[i].lo);
        struct ml_ent e = from_new ? ml.ixn[j++] : ml.ix[i++];
        if (!ml_live(&e))
            continue;
        ml.ixs[n++] = e;
        if (e.hi - e.lo > ml.longest)
            ml.longest = e.hi - e.lo;
    }
    struct ml_ent *s = ml.ix;
    ml.ix = ml.ixs;
    ml.ixs = s;
    ml.nix = n;
    ml.nixn = 0;
}

static void ml_walk_begin(void)
{
    ml.valid = false;
    ml.sweeping = ml.walking = true;
    ml.at = UINT32_MAX;
    ml.nmark = 0;
    ml.mark_over = false;
    for (uint32_t i = 0; i < ml.nev; i++)
        ml.inq[ml.evq[i]] = 0;
    ml.nev = 0;
    for (uint32_t i = 0; i < ml.nalist; i++)
        ml.ina[ml.alist[i]] = 0;
    ml.nalist = 0;
    ml.nix = ml.nixn = 0;
    memset(ml.cls, ML_UNKNOWN, ml.cap);
    pthread_mutex_lock(&sd.mu);
    ml.nranges = 0;
    ml.range_over = false;
    pthread_mutex_unlock(&sd.mu);
    (void)nvn_watch_log_read(&ml.cursor, &ml.map_gen, NULL, 0);
}

static void ml_walk_end(void)
{
    ml_merge(true);
    ml.sweeping = ml.walking = false;
    ml.valid = true;
    ml.rebuilds++;
}

static bool ml_begin(void)
{
    ml.sweep_no++;
    if (!ml.sweep_no) {
        memset(ml.hs, 0, ml.cap * sizeof *ml.hs);
        ml.sweep_no = 1;
    }
    ml.nheap = ml.nflip = 0;
    ml.at = UINT32_MAX;
    ml.sweeping = true;
    ml.walking = false;
    for (uint32_t i = 0; i < ml.nmark; i++) {
        uint32_t id = ml.markq[i];
        if (t.is_synced[id] && sd.dirty[id])
            ml_push(id);
    }
    ml.nmark = 0;
    for (uint32_t i = 0; i < ml.nev; i++) {
        ml.inq[ml.evq[i]] = 0;
        ml_push(ml.evq[i]);
    }
    ml.nev = 0;
    uint32_t keep = 0;
    for (uint32_t i = 0; i < ml.nalist; i++) {
        uint32_t id = ml.alist[i];
        if (ml.cls[id] != NVN_QUIET_NOT) {
            ml.ina[id] = 0;
            continue;
        }
        ml.alist[keep++] = id;
        ml_push(id);
    }
    ml.nalist = keep;
    if (!ml_poll()) {
        ml.sweeping = false;
        return false;
    }
    return true;
}

static bool ml_loose(uint32_t end)
{
    if (!ml.nflip && end == UINT32_MAX)
        return true;
    uint32_t non = 0;
    for (uint32_t i = 0; i < ml.nflip; i++)
        if (ml.lz[ml.flip[i]])
            ml.flip[non++] = ml.flip[i];
    for (uint32_t i = 1; i < non; i++) {
        uint32_t id = ml.flip[i], j = i;
        if (ml.pos[ml.flip[j - 1]] <= ml.pos[id])
            continue;
        uint32_t lo = 0, hi = i;
        while (lo < hi) {
            uint32_t m = lo + (hi - lo) / 2;
            if (ml.pos[ml.flip[m]] < ml.pos[id])
                lo = m + 1;
            else
                hi = m;
        }
        memmove(&ml.flip[lo + 1], &ml.flip[lo], (i - lo) * sizeof *ml.flip);
        ml.flip[lo] = id;
    }
    uint32_t i = 0, j = 0, n = 0;
    while (i < t.nloose || j < non) {
        bool from_on = i == t.nloose || (j < non && ml.pos[ml.flip[j]] < ml.pos[t.loose[i]]);
        uint32_t id = from_on ? ml.flip[j++] : t.loose[i++];
        if (ml.pos[id] >= end)
            break;
        if (ml.lz[id])
            ml.lbuf[n++] = id;
    }
    if (n > t.caploose) {
        uint32_t *p = realloc(t.loose, n * sizeof *p);
        if (!p)
            return false;
        t.loose = p;
        t.caploose = n;
    }
    memcpy(t.loose, ml.lbuf, n * sizeof *t.loose);
    t.nloose = n;
    ml.nflip = 0;
    return true;
}

static void ml_check_skip(uint32_t id)
{
    vimg *v = t.tex_img[id];
    bool clean = !sd.dirty[id] && v && t.tex_guest[id] && nvn_vk_refresh_quiet(v);
    if (clean && ml_loose_bit(v) == (ml.lz[id] != 0))
        return;
    ml.misses++;
    if (ml.misses <= 20)
        rl_log(RL_LOG_WARN, "nvn", "sweep list check: id %u passed over, but it is %s", id,
               !clean ? "not clean" : "of another loose bit");
}

static void ml_check_loose(void)
{
    uint32_t k = 0;
    bool ok = true;
    for (uint32_t i = 0; i < t.nsynced && ok; i++)
        if (ml.lz[t.synced[i]])
            ok = k < t.nloose && t.loose[k++] == t.synced[i];
    if (ok && k == t.nloose)
        return;
    ml.misses++;
    rl_log(RL_LOG_WARN, "nvn", "sweep list check: the loose list is not the ids with their loose bit");
}

static int refresh_synced(replay *r, uint32_t id);

static int sweep_list(replay *r)
{
    ml.sweeps++;
    bool every = false;
    uint32_t n = t.nsynced, refreshed = 0;
    for (;;) {
        uint32_t at;
        if (every || ml.check) {
            at = ml.at == UINT32_MAX ? 0 : ml.at + 1;
            if (at >= n)
                break;
            bool listed = ml.nheap && ml.heap[0] == at;
            if (listed)
                (void)ml_pop();
            else if (!every) {
                ml.at = at;
                ml_check_skip(t.synced[at]);
                continue;
            }
        } else {
            if (!ml.nheap)
                break;
            at = ml_pop();
        }
        ml.at = at;
        uint32_t id = t.synced[at];
        ml.weighed++;
        bool marked = sd.dirty[id] != 0;
        bool clean = !marked && t.tex_img[id] && t.tex_guest[id] && nvn_vk_refresh_quiet(t.tex_img[id]);
        sd.not_quiet += !marked && !clean;
        if (!clean) {
            refreshed++;
            sd.dirty[id] = 0;
            int rc = refresh_synced(r, id);
            if (rc != RL_OK) {
                ml.valid = false;
                ml.sweeping = false;
                if (!ml_loose(at))
                    return nvn_vk_stop(r, "out of memory");
                return rc;
            }
            sd.dirty[id] = 0;
            sd.visited++;
        }
        ml_classify(id);
        if (!clean && !every && !ml_poll()) {
            every = true;
            ml.fell_into++;
        }
    }
    sw.refreshed += refreshed;
    sw.dirty_skip += n - refreshed;
    sd.skipped += n - refreshed;
    ml.sweeping = false;
    ml.valid = !every && !ml.mark_over;
    if (!ml_loose(UINT32_MAX))
        return nvn_vk_stop(r, "out of memory");
    if (ml.check)
        ml_check_loose();
    ml_merge(false);
    return RL_OK;
}

static void slot_touch(uint32_t sl)
{
    if (t.slot_ser && sl < t.ntex)
        __atomic_add_fetch(&t.slot_ser[sl], 1, __ATOMIC_RELEASE);
    if (sd.dirty && sl < t.ntex) {
        sd.by_slot += !sd.dirty[sl];
        if (!sd.dirty[sl])
            ml_mark(sl);
        sd.dirty[sl] = 1;
    }
    if (t.ring_n && sl >= t.ring_lo && sl < t.ring_lo + t.ring_n &&
        nvn_texset_narrow_on() &&
        nvn_flag_on("RELIFT_NVN_TEXSET_PINNED_GEN", &pinned_gen_on, &pinned_gen_ab))
        return;
    nvn_texset_touch();
}

/**
 * @brief Gives every sampler id the sampler of a pool entry that was never written: nearest, repeating, base level
 * only (inferred: the all-zero descriptor), and every element of every sampled image and storage image array a null
 * descriptor (VK_EXT_robustness2: reads give zeros, stores are dropped). A host driver dereferences a descriptor
 * nothing was written to, and a program may pick any id out of a handle, so no element is left empty; a handle
 * whose texture was never bound reads zeros, as a never written pool entry does (inferred).
 */
static bool fill_samplers(void)
{
    VkSamplerCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
                               .addressModeU = VK_SAMPLER_ADDRESS_MODE_REPEAT,
                               .addressModeV = VK_SAMPLER_ADDRESS_MODE_REPEAT,
                               .addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT,
                               .maxLod = 0.25f };
    if (!t.fallback && VK(vkCreateSampler)(g.dev, &ci, NULL, &t.fallback) != VK_SUCCESS)
        return false;
    VkDescriptorImageInfo *ii = malloc(SAMPLER_DESCRIPTORS * sizeof *ii);
    if (!ii)
        return false;
    for (uint32_t i = 0; i < SAMPLER_DESCRIPTORS; i++)
        ii[i] = (VkDescriptorImageInfo){ t.fallback, NULL, VK_IMAGE_LAYOUT_UNDEFINED };
    VkWriteDescriptorSet w = { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                               .dstSet = t.set,
                               .dstBinding = 0,
                               .descriptorCount = SAMPLER_DESCRIPTORS,
                               .descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER,
                               .pImageInfo = ii };
    VK(vkUpdateDescriptorSets)(g.dev, 1, &w, 0, NULL);
    free(ii);
    if (!g.null_descriptor)
        return true;
    uint32_t most = t.ntex > t.nimg ? t.ntex : t.nimg;
    VkDescriptorImageInfo *nul = calloc(most, sizeof *nul);
    if (!nul)
        return false;
    for (uint32_t i = 0; i < most; i++)
        nul[i].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
    for (uint32_t k = 0; k < KINDS; k++)
        for (uint32_t dd = 0; dd < DIMS; dd++) {
            w = (VkWriteDescriptorSet){ .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                        .dstSet = t.set,
                                        .dstBinding = 1 + 10 * k + dd,
                                        .descriptorCount = t.ntex,
                                        .descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
                                        .pImageInfo = nul };
            VK(vkUpdateDescriptorSets)(g.dev, 1, &w, 0, NULL);
        }
    for (uint32_t k = 0; k < IMAGE_KINDS; k++)
        for (uint32_t dd = 0; dd < IMAGE_DIMS; dd++) {
            if (!(t.img_used >> (k * IMAGE_DIMS + dd) & 1))
                continue;
            w = (VkWriteDescriptorSet){ .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                        .dstSet = t.set,
                                        .dstBinding = IMAGE_BINDING(k, dd),
                                        .descriptorCount = t.nimg,
                                        .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
                                        .pImageInfo = nul };
            VK(vkUpdateDescriptorSets)(g.dev, 1, &w, 0, NULL);
        }
    free(nul);
    return true;
}

/** @brief Make only the set layout (nvn_texset_layout_only). */
static bool g_layout_only;

void nvn_texset_slot(uint32_t slot) { t.cur_slot = slot; }

void nvn_texset_release(uint32_t slot)
{
    for (uint32_t i = 0; i < t.ndead_views[slot]; i++)
        VK(vkDestroyImageView)(g.dev, t.dead_views[slot][i], NULL);
    t.ndead_views[slot] = 0;
}
/** @brief RELIFT_NVN_DIMS_SHADOW=1: draws read texture slot words from a host-cached copy, not the mapped buffer. */
static bool dims_shadow_on(void)
{
    static int on = -1;
    static int8_t is_ab = -1;
    return nvn_flag("RELIFT_NVN_DIMS_SHADOW", &on, &is_ab);
}


void nvn_texset_layout_only(void) { g_layout_only = true; }

/**
 * @brief The most sampled image descriptors, and the most storage image descriptors, the texture set holds. The
 * NVIDIA driver's own limit (1048572) is what the set was sized for; a driver that reports far more (Mesa's Intel
 * driver, 33554432 a stage) gives a pool its device memory cannot hold (the Arc A380 fails the pool with
 * VK_ERROR_OUT_OF_DEVICE_MEMORY), and a console texture pool has far fewer ids than either.
 */
#define TEXSET_DESCRIPTORS 1048572u

static bool make(void)
{
    if (t.tried)
        return t.ok;
    /* made once, by the replay thread: a thread preparing a range never makes it */
    if (nvn_vk_range_worker())
        return nvn_vk_range_fail("the texture set is not made yet") == RL_OK;
    t.tried = true;
    VkPhysicalDeviceVulkan12Properties p12 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_PROPERTIES };
    VkPhysicalDeviceProperties2 p2 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &p12 };
    VK(vkGetPhysicalDeviceProperties2)(g.phys, &p2);
    uint32_t budget = p12.maxDescriptorSetUpdateAfterBindSampledImages;
    if (p12.maxPerStageDescriptorUpdateAfterBindSampledImages < budget)
        budget = p12.maxPerStageDescriptorUpdateAfterBindSampledImages;
    if (budget > TEXSET_DESCRIPTORS)
        budget = TEXSET_DESCRIPTORS;
    t.ntex = budget / (KINDS * DIMS);
    if (t.ntex > 1u << 20)
        t.ntex = 1u << 20;
    uint32_t images = p12.maxDescriptorSetUpdateAfterBindStorageImages;
    if (p12.maxPerStageDescriptorUpdateAfterBindStorageImages < images)
        images = p12.maxPerStageDescriptorUpdateAfterBindStorageImages;
    if (images > TEXSET_DESCRIPTORS)
        images = TEXSET_DESCRIPTORS;
    if (!nvn_shader_image_arrays(&t.img_used))
        t.img_used = (1ull << (IMAGE_KINDS * IMAGE_DIMS)) - 1;
    uint32_t arrays = (uint32_t)__builtin_popcountll(t.img_used);
    t.nimg = arrays ? images / arrays : t.ntex;
    if (t.nimg > t.ntex)
        t.nimg = t.ntex;
    rl_log(RL_LOG_INFO, "nvn", "texture set: %u texture ids, %u of them images in %u arrays", t.ntex, t.nimg, arrays);
    VkDescriptorSetLayoutBinding b[2 + KINDS * DIMS + IMAGE_KINDS * IMAGE_DIMS];
    VkDescriptorBindingFlags f[2 + KINDS * DIMS + IMAGE_KINDS * IMAGE_DIMS];
    uint32_t n = 0;
    const VkDescriptorBindingFlags pending =
        g.unused_while_pending ? VK_DESCRIPTOR_BINDING_UPDATE_UNUSED_WHILE_PENDING_BIT : 0;
    const VkDescriptorBindingFlags partial =
        VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT | VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT | pending;
    b[n] = (VkDescriptorSetLayoutBinding){ 0, VK_DESCRIPTOR_TYPE_SAMPLER, SAMPLER_DESCRIPTORS, VK_SHADER_STAGE_ALL, NULL };
    f[n++] = partial;
    for (uint32_t k = 0; k < KINDS; k++)
        for (uint32_t d = 0; d < DIMS; d++) {
            b[n] = (VkDescriptorSetLayoutBinding){ 1 + 10 * k + d, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, t.ntex,
                                                   VK_SHADER_STAGE_ALL, NULL };
            f[n++] = partial;
        }
    b[n] = (VkDescriptorSetLayoutBinding){ DIMS_BINDING, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_ALL,
                                           NULL };
    f[n++] = VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT | pending;
    for (uint32_t k = 0; k < IMAGE_KINDS; k++)
        for (uint32_t d = 0; d < IMAGE_DIMS; d++) {
            if (!(t.img_used >> (k * IMAGE_DIMS + d) & 1))
                continue;
            b[n] = (VkDescriptorSetLayoutBinding){ IMAGE_BINDING(k, d), VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, t.nimg,
                                                   VK_SHADER_STAGE_ALL, NULL };
            f[n++] = partial;
        }
    VkDescriptorSetLayoutBindingFlagsCreateInfo fi = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO, .bindingCount = n, .pBindingFlags = f
    };
    VkDescriptorSetLayoutCreateInfo li = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                                           .pNext = &fi,
                                           .flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT,
                                           .bindingCount = n,
                                           .pBindings = b };
    if (VK(vkCreateDescriptorSetLayout)(g.dev, &li, NULL, &t.layout) != VK_SUCCESS)
        return false;
    if (g_layout_only) {
        t.ok = true;
        return true;
    }
    VkDescriptorPoolSize ps[4] = { { VK_DESCRIPTOR_TYPE_SAMPLER, SAMPLER_DESCRIPTORS },
                                   { VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, t.ntex * KINDS * DIMS },
                                   { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1 },
                                   { VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, t.nimg * IMAGE_KINDS * IMAGE_DIMS } };
    VkDescriptorPoolCreateInfo pci = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
                                       .flags = VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT,
                                       .maxSets = 1,
                                       .poolSizeCount = 4,
                                       .pPoolSizes = ps };
    VkResult pool_rc = VK(vkCreateDescriptorPool)(g.dev, &pci, NULL, &t.pool);
    if (pool_rc != VK_SUCCESS) {
        rl_log(RL_LOG_WARN, "nvn", "texture set: the descriptor pool failed (%d)", (int)pool_rc);
        return false;
    }
    VkDescriptorSetAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                                       .descriptorPool = t.pool,
                                       .descriptorSetCount = 1,
                                       .pSetLayouts = &t.layout };
    VkResult set_rc = VK(vkAllocateDescriptorSets)(g.dev, &ai, &t.set);
    if (set_rc != VK_SUCCESS) {
        rl_log(RL_LOG_WARN, "nvn", "texture set: the descriptor set failed (%d)", (int)set_rc);
        return false;
    }
    if (!nvn_vk_staging_new(&t.dims, 4ull * t.ntex))
        return false;
    memset(t.dims.map, 0, 4ull * t.ntex);
    free(t.dims_host);
    t.dims_host = dims_shadow_on() ? calloc(t.ntex ? t.ntex : 1, 4) : NULL;
    /* Exactly ntex words, so OpArrayLength of the table is the length of every sampled image array the shaders clamp
     * texture ids to (the layout's descriptorCount is ntex too). */
    VkDescriptorBufferInfo bi = { t.dims.buf, 0, 4ull * t.ntex };
    VkWriteDescriptorSet w = { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                               .dstSet = t.set,
                               .dstBinding = DIMS_BINDING,
                               .descriptorCount = 1,
                               .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                               .pBufferInfo = &bi };
    VK(vkUpdateDescriptorSets)(g.dev, 1, &w, 0, NULL);
    t.tex_img = calloc(t.ntex, sizeof *t.tex_img);
    t.tex_guest = calloc(t.ntex, sizeof *t.tex_guest);
    t.tex_epoch = calloc(t.ntex, sizeof *t.tex_epoch);
    t.tex_live = calloc(t.ntex, sizeof *t.tex_live);
    t.rewritten = calloc(t.ntex, 1);
    t.bound = calloc(t.ntex, sizeof *t.bound);
    t.stores = calloc(t.ntex, sizeof *t.stores);
    t.tex_kind = calloc(t.ntex, sizeof *t.tex_kind);
    t.tex_view = calloc(t.ntex, sizeof *t.tex_view);
    t.tex_views = calloc(t.ntex, sizeof *t.tex_views);
    t.img_views = calloc(t.nimg, sizeof *t.img_views);
    t.tex_level = calloc(t.ntex, sizeof *t.tex_level);
    t.tex_target = calloc(t.ntex, sizeof *t.tex_target);
    t.tex_layer = calloc(t.ntex, sizeof *t.tex_layer);
    t.tex_layers = calloc(t.ntex, sizeof *t.tex_layers);
    /* The last slot is never handed out: it stays null (fill_samplers), and a handle read from memory whose id is past
     * the arrays reads it (the translator clamps ids to the dims table's length, which is ntex words). */
    uint32_t usable = t.ntex - 1;
    uint32_t pinned = usable - usable / 16, dyn = usable - pinned;
    t.ring_n = dyn / 2;
    t.ring_lo = usable - t.ring_n;
    t.slot_seq = calloc(t.ntex, sizeof *t.slot_seq);
    t.slot_ser = calloc(t.ntex, sizeof *t.slot_ser);
    t.null_ser = calloc(t.ntex, sizeof *t.null_ser);
    t.dyn_of = calloc(pinned ? pinned : 1, sizeof *t.dyn_of);
    t.ring_owner = calloc(t.ntex, sizeof *t.ring_owner);
    bool slots_ok = nvn_slots_init(&t.slots, usable - t.ring_n, 1u << 20, pinned) && t.slot_seq && t.slot_ser && t.null_ser && t.dyn_of &&
                    t.ring_owner;
    t.is_synced = calloc(t.ntex, sizeof *t.is_synced);
    sd.dirty = calloc(t.ntex, 1);
    t.img_done = calloc(t.ntex, sizeof *t.img_done);
    t.img_surface = calloc(t.ntex, sizeof *t.img_surface);
    t.samplers = calloc(SAMPLER_DESCRIPTORS, sizeof *t.samplers);
    t.sampler_bytes = calloc(SAMPLERS, sizeof *t.sampler_bytes);
    t.sampler_info = calloc(SAMPLERS, sizeof *t.sampler_info);
    bool filled = fill_samplers();
    if (!filled)
        rl_log(RL_LOG_WARN, "nvn", "texture set: the descriptors could not be filled");
    t.ok = filled && t.tex_img && t.tex_guest && t.tex_epoch && t.bound && t.stores && t.tex_kind && t.tex_view && t.tex_views && t.img_views && t.tex_level && t.tex_target && t.tex_layer && t.tex_layers && t.img_done && t.img_surface && t.is_synced && slots_ok && t.samplers && t.sampler_bytes;
    return t.ok;
}

/** @brief The whole texture set (its set and per-id tables), which a layout-only process never has. */
static bool make_whole(void) { return make() && !g_layout_only; }

VkDescriptorSetLayout nvn_texset_layout(void) { return make() ? t.layout : NULL; }

VkDescriptorSet nvn_texset(void) { return t.set; }

/** @brief The numeric kind of a host format: 1 signed integer, 2 unsigned integer, else 0. */
uint32_t nvn_vk_format_kind(VkFormat f)
{
    switch (f) {
    case VK_FORMAT_R8_SINT: case VK_FORMAT_R16_SINT: case VK_FORMAT_R32_SINT: case VK_FORMAT_R8G8_SINT:
    case VK_FORMAT_R16G16_SINT: case VK_FORMAT_R32G32_SINT: case VK_FORMAT_R8G8B8A8_SINT:
    case VK_FORMAT_R16G16B16A16_SINT: case VK_FORMAT_R32G32B32A32_SINT:
        return 1;
    case VK_FORMAT_R8_UINT: case VK_FORMAT_R16_UINT: case VK_FORMAT_R32_UINT: case VK_FORMAT_R8G8_UINT:
    case VK_FORMAT_R16G16_UINT: case VK_FORMAT_R32G32_UINT: case VK_FORMAT_R8G8B8A8_UINT:
    case VK_FORMAT_R16G16B16A16_UINT: case VK_FORMAT_R32G32B32A32_UINT: case VK_FORMAT_A2B10G10R10_UINT_PACK32:
        return 2;
    default:
        return 0;
    }
}

/** @brief The translator's Dim of an NVNtextureTarget, and the view type of each Dim. */
static uint32_t dim_of(uint32_t target)
{
    static const uint8_t map[] = { DIM_1D,          DIM_2D, DIM_3D,   DIM_1D_ARRAY,   DIM_2D_ARRAY, DIM_2D_MS,
                                   DIM_2D_MS_ARRAY, DIM_2D, DIM_CUBE, DIM_CUBE_ARRAY, DIM_1D };
    return target < sizeof map ? map[target] : DIM_2D;
}

static const VkImageViewType view_types[DIMS] = { VK_IMAGE_VIEW_TYPE_1D,       VK_IMAGE_VIEW_TYPE_2D,
                                                 VK_IMAGE_VIEW_TYPE_3D,       VK_IMAGE_VIEW_TYPE_CUBE,
                                                 VK_IMAGE_VIEW_TYPE_1D_ARRAY, VK_IMAGE_VIEW_TYPE_2D_ARRAY,
                                                 VK_IMAGE_VIEW_TYPE_CUBE_ARRAY, VK_IMAGE_VIEW_TYPE_2D,
                                                 VK_IMAGE_VIEW_TYPE_2D_ARRAY };

/** @brief The dimensions a texture of Dim d is also sampled as (a 2D texture as a one-layer 2D array). */
static uint32_t dims_fitting(uint32_t d)
{
    switch (d) {
    case DIM_2D: case DIM_2D_ARRAY: return 1u << DIM_2D | 1u << DIM_2D_ARRAY;
    case DIM_1D: case DIM_1D_ARRAY: return 1u << DIM_1D | 1u << DIM_1D_ARRAY;
    case DIM_CUBE: return 1u << DIM_CUBE | 1u << DIM_2D_ARRAY | 1u << DIM_CUBE_ARRAY;
    default: return 1u << d;
    }
}

uint32_t nvn_texset_view_layers(const vimg *v, const nvn_view *nv)
{
    uint32_t all = nvn_vk_image_range(v).layerCount;
    if (!nv || !nv->has_layers)
        return all;
    if (nv->num_layers)
        return (uint32_t)nv->num_layers;
    return (uint32_t)nv->min_layer < all ? all - (uint32_t)nv->min_layer : 0;
}

uint32_t nvn_texset_fit(uint32_t dim, uint32_t width, uint32_t height, uint32_t layers)
{
    uint32_t fit = dims_fitting(dim);
    if (dim == DIM_2D_ARRAY && width == height && layers >= 6) {
        fit |= 1u << DIM_CUBE;
        if (layers % 6 == 0)
            fit |= 1u << DIM_CUBE_ARRAY;
    }
    return fit;
}

/** @brief NVNwrapMode (CLAMP 0, REPEAT 1, MIRROR_CLAMP 2, MIRROR_CLAMP_TO_EDGE 3, MIRROR_CLAMP_TO_BORDER 4, CLAMP_TO_BORDER 5, MIRRORED_REPEAT 6, CLAMP_TO_EDGE 7). */
static VkSamplerAddressMode wrap(uint32_t m)
{
    static const VkSamplerAddressMode map[] = {
        VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,        VK_SAMPLER_ADDRESS_MODE_REPEAT,
        VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE,
        VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER,
        VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT,      VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
    };
    return m < 8 ? map[m] : VK_SAMPLER_ADDRESS_MODE_REPEAT;
}

/** @brief The create info of the last sampler make_sampler made, for nvn_texset_sampler_info. */
static nvn_sampler_info made_info;

/**
 * @brief The texture LOD bias a temporal upscaler adds to samplers the game biases below 0 (rl_upscale_lod_bias,
 * relift/scene_upscale.h), read once per guest frame, and the bias each sampler was made with.
 */
static float g_lod_extra;
static uint64_t g_lod_frame;
static float sampler_extra[SAMPLERS];

/** @brief A host sampler for the NVNsamplerBuilder bytes b, read through the SDK driver's getters. */
static int make_sampler(replay *r, const uint64_t b[16], VkSampler *out, VkSampler *integer)
{
    uint32_t w[4] = { 0 }, mm[4] = { 0 }, lod[4] = { 0 }, cmp[4] = { 0 }, border[4] = { 0 };
    uint64_t ret = 0, red = 0;
    int rc = nvn_vk_getter(r, "nvnSamplerBuilderGetWrapMode", b, 128, NULL, 0, 3, w, &ret);
    if (rc == RL_OK)
        rc = nvn_vk_getter(r, "nvnSamplerBuilderGetMinMagFilter", b, 128, NULL, 0, 2, mm, &ret);
    if (rc == RL_OK)
        rc = nvn_vk_getter(r, "nvnSamplerBuilderGetLodClamp", b, 128, NULL, 0, 2, lod, &ret);
    if (rc == RL_OK)
        rc = nvn_vk_getter(r, "nvnSamplerBuilderGetCompare", b, 128, NULL, 0, 2, cmp, &ret);
    if (rc == RL_OK)
        rc = nvn_vk_getter(r, "nvnSamplerBuilderGetBorderColor", b, 128, NULL, 0, 1, border, &ret);
    if (rc == RL_OK)
        rc = nvn_vk_getter(r, "nvnSamplerBuilderGetReductionFilter", b, 128, NULL, 0, 0, NULL, &red);
    float bias = 0, aniso = 1;
    if (rc == RL_OK)
        rc = nvn_vk_getter(r, "nvnSamplerBuilderGetLodBias", b, 128, NULL, 0, 0, NULL, &ret);
    bias = r->fret;
    if (bias < 0.0f)
        bias += g_lod_extra;
    if (rc == RL_OK)
        rc = nvn_vk_getter(r, "nvnSamplerBuilderGetMaxAnisotropy", b, 128, NULL, 0, 0, NULL, &ret);
    aniso = r->fret;
    if (rc != RL_OK)
        return rc;
    /* The resolution-share bias applies only when the scene upscale's bias (g_lod_extra) adds none, never both. */
    static rl_setting_cache lod_bias_on, upscaler;
    if (bias < 0.0f && g_lod_extra == 0.0f &&
        rl_setting_cached("picture.upscale_lod_bias", RL_SETTING_BOOL, &lod_bias_on)) {
        rl_render_size sizes[16];
        size_t ns = rl_render_sizes(sizes, 16);
        uint32_t now = rl_render_resolution_lines(), full = ns ? sizes[0].lines : 0;
        if (now && full && now != full)
            bias += rl_upscale_lod_bias_share((uint32_t)rl_setting_cached("picture.upscaler", RL_SETTING_ENUM, &upscaler),
                                              (float)now / (float)full);
    }
    uint32_t min = mm[0], mag = mm[1];
    if (min > 5 || mag > 1 || (uint32_t)red > 2 || cmp[0] > 1 || (cmp[0] && (cmp[1] < 1 || cmp[1] > 8)))
        return nvn_vk_stop(r, "sampler state min %u mag %u reduction %u compare %u/%u", min, mag, (uint32_t)red,
                           cmp[0], cmp[1]);
    float lmin, lmax, bc[4];
    memcpy(&lmin, &lod[0], 4);
    memcpy(&lmax, &lod[1], 4);
    memcpy(bc, border, 16);
    /* A player floor applies only to linearly filtered mip chains with weighted reduction. The alternate sampler
     * bank keeps integer images on nearest filtering even when they share this sampler ID. */
    static rl_setting_cache anisotropy;
    uint32_t choice = (uint32_t)rl_setting_cached("video.anisotropy", RL_SETTING_ENUM, &anisotropy);
    float limit = fmaxf(1.0f, g.max_anisotropy);
    aniso = fminf(limit, fmaxf(1.0f, aniso));
    bool raised = false;
    if (choice && choice <= 4 && g.integer_sampler_bank && (min == 3 || min == 5) && mag && lmax > lmin &&
        !cmp[0] && !red) {
        float floor = fminf((float)(1u << choice), limit);
        raised = floor > aniso;
        if (raised)
            aniso = floor;
    }
    VkSamplerReductionModeCreateInfo rm = { .sType = VK_STRUCTURE_TYPE_SAMPLER_REDUCTION_MODE_CREATE_INFO,
                                            .reductionMode = red == 1   ? VK_SAMPLER_REDUCTION_MODE_MIN
                                                             : red == 2 ? VK_SAMPLER_REDUCTION_MODE_MAX
                                                                        : VK_SAMPLER_REDUCTION_MODE_WEIGHTED_AVERAGE };
    bool transparent = !bc[0] && !bc[1] && !bc[2] && !bc[3], opaque_black = !bc[0] && !bc[1] && !bc[2] && bc[3] == 1;
    bool opaque_white = bc[0] == 1 && bc[1] == 1 && bc[2] == 1 && bc[3] == 1;
    bool bordered = wrap(w[0]) == VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER ||
                  wrap(w[1]) == VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER ||
                  wrap(w[2]) == VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
    /* VkSamplerCustomBorderColorCreateInfoEXT. The format class, not the image's bit width,
     * selects a descriptor. The same id can be paired with different images in one dispatch. */
    struct {
        VkStructureType sType;
        const void *pNext;
        VkClearColorValue color;
        VkFormat format;
    } custom = { .sType = (VkStructureType)1000287000, .pNext = red ? &rm : NULL, .format = VK_FORMAT_UNDEFINED };
    bool use_custom = bordered && !transparent && !opaque_black && !opaque_white;
    if (use_custom && !g.custom_border)
        return nvn_vk_stop(r, "custom sampler borders require customBorderColorWithoutFormat");
    memcpy(custom.color.uint32, border, sizeof border);
    VkSamplerCreateInfo ci = {
        .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
        .pNext = red ? &rm : NULL,
        .magFilter = mag ? VK_FILTER_LINEAR : VK_FILTER_NEAREST,
        .minFilter = (min & 1) ? VK_FILTER_LINEAR : VK_FILTER_NEAREST,
        .mipmapMode = min >= 4 ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST,
        .addressModeU = wrap(w[0]),
        .addressModeV = wrap(w[1]),
        .addressModeW = wrap(w[2]),
        .mipLodBias = bias,
        .anisotropyEnable = aniso > 1,
        .maxAnisotropy = aniso,
        .compareEnable = cmp[0] != 0,
        .compareOp = cmp[0] ? (VkCompareOp)(cmp[1] - 1) : VK_COMPARE_OP_NEVER,
        .minLod = min < 2 ? 0 : lmin,
        .maxLod = min < 2 ? 0.25f : lmax,
        .borderColor = opaque_white   ? VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE
                       : opaque_black ? VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK
                                      : VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK,
    };
    if (use_custom) {
        ci.pNext = &custom;
        ci.borderColor = (VkBorderColor)1000287003; /* FLOAT_CUSTOM_EXT */
    }
    if (VK(vkCreateSampler)(g.dev, &ci, NULL, out) != VK_SUCCESS)
        return nvn_vk_stop(r, "vkCreateSampler failed");
    made_info.ci = ci;
    made_info.ci.pNext = NULL;
    made_info.reduction = (uint32_t)rm.reductionMode;
    *integer = *out;
    if (raised || (g.integer_sampler_bank && bordered && !ci.compareEnable && !(min & 1) && !mag)) {
        ci.minFilter = ci.magFilter = VK_FILTER_NEAREST;
        ci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
        ci.anisotropyEnable = VK_FALSE;
        ci.maxAnisotropy = 1.0f;
        /* The builder holds raw words; do not convert their float interpretation to integers. */
        bool black = !border[0] && !border[1] && !border[2];
        bool white = border[0] == 1 && border[1] == 1 && border[2] == 1 && border[3] == 1;
        ci.pNext = custom.pNext;
        if (!bordered || (black && !border[3]))
            ci.borderColor = VK_BORDER_COLOR_INT_TRANSPARENT_BLACK;
        else if (black && border[3] == 1)
            ci.borderColor = VK_BORDER_COLOR_INT_OPAQUE_BLACK;
        else if (white)
            ci.borderColor = VK_BORDER_COLOR_INT_OPAQUE_WHITE;
        else {
            ci.pNext = &custom;
            ci.borderColor = (VkBorderColor)1000287004; /* INT_CUSTOM_EXT */
        }
        if (VK(vkCreateSampler)(g.dev, &ci, NULL, integer) != VK_SUCCESS) {
            VK(vkDestroySampler)(g.dev, *out, NULL);
            return nvn_vk_stop(r, "cannot create the integer border sampler");
        }
    }
    return RL_OK;
}

bool nvn_texset_sampler_info(uint32_t id, nvn_sampler_info *out)
{
    if (id >= SAMPLERS || !t.sampler_info || !t.samplers || !t.samplers[id])
        return false;
    *out = t.sampler_info[id];
    return true;
}

/**
 * @brief RELIFT_NVN_SAMPLER_VALID=1: a sampler id whose host sampler was checked against its registration at the
 * current valid generation (nvn_valid_gen and the pools': it moves on every registration and object change) is bound
 * again without the registration lock, the object lookup and the 128-byte compare.
 */
static uint64_t sampler_gen[SAMPLERS];

static bool sampler_valid_on(void)
{
    static int on = -1;
    static int8_t is_ab = -1;
    return nvn_flag("RELIFT_NVN_SAMPLER_VALID", &on, &is_ab);
}

static int bind_sampler_checked(replay *r, uint32_t id);

static int bind_sampler(replay *r, uint32_t id)
{
    if (id >= SAMPLERS)
        return nvn_vk_stop(r, "sampler id %u is past the layer's %u", id, SAMPLERS);
    uint64_t frame = rl_frame_count();
    if (frame != g_lod_frame) {
        g_lod_frame = frame;
        float extra = roundf(rl_upscale_lod_bias() * 64.0f) / 64.0f;
        if (extra != g_lod_extra) {
            rl_log(RL_LOG_INFO, "nvn", "samplers the game biases get %+.2f more texture LOD bias for the upscaler",
                   (double)extra);
            g_lod_extra = extra;
            memset(sampler_gen, 0, sizeof sampler_gen);
        }
    }
    if (!sampler_valid_on())
        return bind_sampler_checked(r, id);
    uint64_t vg = nvn_valid_key();
    if (t.samplers[id] && sampler_gen[id] == vg)
        return RL_OK;
    int rc = bind_sampler_checked(r, id);
    sampler_gen[id] = rc == RL_OK && t.samplers[id] ? vg : 0;
    return rc;
}

static int bind_sampler_checked(replay *r, uint32_t id)
{
    uint8_t found[128];
    static const uint8_t zero[128];
    bool none = !nvn_sampler_registered(id, found);
    const uint8_t *bytes = none ? zero : found;
    if (t.samplers[id] && !memcmp(t.sampler_bytes[id], bytes, 128) && (!none || t.samplers[id] == t.fallback) &&
        sampler_extra[id] == g_lod_extra)
        return RL_OK;
    nvn_texset_touch();
    nvn_texset_touch_rare();
    VkSampler s, integer;
    int rc = RL_OK;
    if (none) {
        if (!t.fallback) {
            VkSamplerCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
                                       .addressModeU = VK_SAMPLER_ADDRESS_MODE_REPEAT,
                                       .addressModeV = VK_SAMPLER_ADDRESS_MODE_REPEAT,
                                       .addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT,
                                       .maxLod = 0.25f };
            if (VK(vkCreateSampler)(g.dev, &ci, NULL, &t.fallback) != VK_SUCCESS)
                return nvn_vk_stop(r, "cannot make the sampler for unregistered sampler ids");
        }
        integer = s = t.fallback;
    } else {
        rc = make_sampler(r, (const uint64_t *)bytes, &s, &integer);
        if (rc == RL_OK && nvn_label_on())
            nvn_label_apply(nvn_sampler_address(id), NVN_SAMPLER, VK_OBJECT_TYPE_SAMPLER, (uint64_t)s);
    }
    if (rc != RL_OK)
        return rc;
    if (t.samplers[id]) {
        if (!nvn_vk_flush(r))
            return nvn_vk_stop(r, "the host device failed a submit");
        if (g.integer_sampler_bank && t.samplers[id + SAMPLERS] != t.samplers[id])
            VK(vkDestroySampler)(g.dev, t.samplers[id + SAMPLERS], NULL);
        if (t.samplers[id] != t.fallback)
            VK(vkDestroySampler)(g.dev, t.samplers[id], NULL);
    }
    t.samplers[id] = s;
    memcpy(t.sampler_bytes[id], bytes, 128);
    sampler_extra[id] = g_lod_extra;
    if (t.sampler_info) {
        t.sampler_info[id] = made_info;
        if (none)
            t.sampler_info[id] = (nvn_sampler_info){ .ci = { .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
                                                             .addressModeU = VK_SAMPLER_ADDRESS_MODE_REPEAT,
                                                             .addressModeV = VK_SAMPLER_ADDRESS_MODE_REPEAT,
                                                             .addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT,
                                                             .maxLod = 0.25f } };
    }
    VkDescriptorImageInfo ii = { s, NULL, VK_IMAGE_LAYOUT_UNDEFINED };
    VkWriteDescriptorSet w = { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                               .dstSet = t.set,
                               .dstBinding = 0,
                               .dstArrayElement = id,
                               .descriptorCount = 1,
                               .descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER,
                               .pImageInfo = &ii };
    VK(vkUpdateDescriptorSets)(g.dev, 1, &w, 0, NULL);
    if (g.integer_sampler_bank) {
        t.samplers[id + SAMPLERS] = integer;
        ii.sampler = integer;
        w.dstArrayElement += SAMPLERS;
        VK(vkUpdateDescriptorSets)(g.dev, 1, &w, 0, NULL);
    }
    return RL_OK;
}

/** @brief The view format of storage image kind ik over an image of format f (texel bytes bpb), or UNDEFINED. */
static VkFormat image_format(uint32_t ik, VkFormat f, uint32_t bpb)
{
    switch (ik) {
    case IK_FLOAT: case IK_SINT: case IK_UINT:
        if (f == VK_FORMAT_R8G8B8A8_SRGB)
            f = VK_FORMAT_R8G8B8A8_UNORM;
        return nvn_vk_format_kind(f) == ik - IK_FLOAT ? f : VK_FORMAT_UNDEFINED;
    case IK_RAW8: return bpb == 1 ? VK_FORMAT_R8_UINT : VK_FORMAT_UNDEFINED;
    case IK_RAW16: return bpb == 2 ? VK_FORMAT_R16_UINT : VK_FORMAT_UNDEFINED;
    case IK_RAW32: case IK_ATOMIC32: return bpb == 4 ? VK_FORMAT_R32_UINT : VK_FORMAT_UNDEFINED;
    case IK_RAW64: return bpb == 8 ? VK_FORMAT_R32G32_UINT : VK_FORMAT_UNDEFINED;
    case IK_RAW128: return bpb == 16 ? VK_FORMAT_R32G32B32A32_UINT : VK_FORMAT_UNDEFINED;
    default: return VK_FORMAT_UNDEFINED;
    }
}

/**
 * @brief The second half of one rule: an element of a sampled or storage image array holds its texture's view or
 * a null descriptor (fill_samplers writes the null to every element at creation). When slot is rebound, the
 * elements of the arrays its new texture has no view for (the sampled kind kind with the dimensions in fit, or the
 * storage image entries in fit, bit kind * IMAGE_DIMS + dim) go back to a null descriptor, so a program that reads
 * the slot through a dimension or kind the texture has no view of reads zeros (VK_EXT_robustness2 nullDescriptor)
 * and never a stale element of the texture the slot held before (inferred: the hardware reads such a handle
 * through the texture header's own type and faults on nothing).
 */
/** @brief Writes the programs' word for texture slot sl: its Dim in bits 0..8 and its numeric kind from bit 8. */
static void set_word(uint32_t sl, uint32_t dim, uint32_t kind)
{
    uint32_t w = dim | kind << 8;
    memcpy(t.dims.map + 4ull * sl, &w, 4);
    if (t.dims_host)
        t.dims_host[sl] = w;
}

static void null_rest(uint32_t slot, bool image, uint32_t kind, uint64_t fit)
{
    if (!g.null_descriptor)
        return;
    uint32_t count = image ? IMAGE_KINDS * IMAGE_DIMS : KINDS * DIMS;
    /* The sampled bindings left live (kind's bits of fit) are the ones bind_texture just wrote; of the rest, only those
     * that still hold a live descriptor need the null one (the set starts all null, fill_samplers). */
    uint32_t live = 0, keep = image ? 0 : (fit & ((1u << DIMS) - 1)) << (kind * DIMS);
    static int all = -1;
    if (all < 0)
        all = getenv("RELIFT_NVN_NULL_ALL") != NULL;
    if (!image && t.tex_live) {
        live = all ? ~0u : t.tex_live[slot];
        t.tex_live[slot] = keep;
    }
    VkDescriptorImageInfo ii = { NULL, NULL, VK_IMAGE_LAYOUT_GENERAL };
    VkWriteDescriptorSet w[IMAGE_KINDS * IMAGE_DIMS];
    uint32_t n = 0;
    for (uint32_t i = 0; i < count; i++) {
        uint32_t k = image ? i / IMAGE_DIMS : i / DIMS, d = image ? i % IMAGE_DIMS : i % DIMS;
        if ((image ? fit >> i & 1u : k == kind && fit >> d & 1u) != 0)
            continue;
        if (image && !(t.img_used >> i & 1))
            continue;
        if (!image && t.tex_live && !(live >> i & 1))
            continue;
        w[n++] = (VkWriteDescriptorSet){ .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                         .dstSet = t.set,
                                         .dstBinding = image ? IMAGE_BINDING(k, d) : 1 + 10 * k + d,
                                         .dstArrayElement = slot,
                                         .descriptorCount = 1,
                                         .descriptorType = image ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE
                                                                 : VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
                                         .pImageInfo = &ii };
    }
    if (n)
        VK(vkUpdateDescriptorSets)(g.dev, n, w, 0, NULL);
}

/** @brief Writes image v (level level) as storage image id into every kind and dimension array it can take. */
static int bind_image(replay *r, uint32_t id, uint32_t slot, vimg *v, uint32_t level, uint32_t target, uint32_t layer,
                      uint32_t layers)
{
    uint32_t bpb, bw, bh;
    bool depth_twin = v->d.format == NVN_FORMAT_DEPTH32F && v->aspect == VK_IMAGE_ASPECT_COLOR_BIT;
    if (!nvn_tex_format(v->d.format, &bpb, &bw, &bh) || bw != 1 || bh != 1 || v->aspect != VK_IMAGE_ASPECT_COLOR_BIT)
        return nvn_vk_stop(r, "image id %u has format %u, which is not a storage format", id, v->d.format);
    uint32_t dims;
    switch (target) {
    case 0: case 3: dims = 1u << ID_1D | 1u << ID_1D_ARRAY; break;
    case 1: case 4: case 7: dims = 1u << ID_2D | 1u << ID_2D_ARRAY; break;
    case 2: dims = 1u << ID_3D; break;
    case NVN_TARGET_CUBEMAP: case NVN_TARGET_CUBEMAP_ARRAY: dims = 1u << ID_2D_ARRAY; break;
    default: return nvn_vk_stop(r, "image id %u has target %u", id, target);
    }
    static const VkImageViewType types[IMAGE_DIMS] = { VK_IMAGE_VIEW_TYPE_1D,       VK_IMAGE_VIEW_TYPE_1D,
                                                       VK_IMAGE_VIEW_TYPE_1D_ARRAY, VK_IMAGE_VIEW_TYPE_2D,
                                                       VK_IMAGE_VIEW_TYPE_2D_ARRAY, VK_IMAGE_VIEW_TYPE_3D };
    VkDescriptorImageInfo ii[IMAGE_KINDS * IMAGE_DIMS];
    VkWriteDescriptorSet w[IMAGE_KINDS * IMAGE_DIMS];
    uint32_t n = 0;
    uint64_t wrote = 0;
    bool fits = false, formatted = false;
    for (uint32_t k = 0; k < IMAGE_KINDS; k++) {
        VkFormat f = image_format(k, v->format, bpb);
        if (depth_twin && k == IK_FLOAT)
            f = VK_FORMAT_R32_SFLOAT;
        if (f == VK_FORMAT_UNDEFINED)
            continue;
        VkFormatProperties fp;
        VK(vkGetPhysicalDeviceFormatProperties)(g.phys, f, &fp);
        VkFormatFeatureFlags need = VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT |
                                    (k == IK_ATOMIC32 ? VK_FORMAT_FEATURE_STORAGE_IMAGE_ATOMIC_BIT : 0);
        if ((fp.optimalTilingFeatures & need) != need)
            continue;
        for (uint32_t d = 0; d < IMAGE_DIMS; d++) {
            if (!(dims & (1u << d)))
                continue;
            fits = true;
            formatted |= k <= IK_UINT;
            if (!(t.img_used >> (k * IMAGE_DIMS + d) & 1))
                continue;
            uint32_t at = 8u * k + d;
            if (t.img_views[slot][at]) {
                /* The old view may be read by unfinished batches: it goes on the recording batch's list, destroyed when that batch
                 * has run (earlier batches finish before it); only a full list waits for the device. */
                if (t.ndead_views[t.cur_slot] == DEAD_VIEWS) {
                    if (!nvn_vk_flush(r))
                        return nvn_vk_stop(r, "the host device failed a submit");
                    VK(vkDestroyImageView)(g.dev, t.img_views[slot][at], NULL);
                } else {
                    t.dead_views[t.cur_slot][t.ndead_views[t.cur_slot]++] = t.img_views[slot][at];
                }
                t.img_views[slot][at] = NULL;
            }
            bool own;
            VkImageView iv = nvn_vk_storage_view_kept(v, types[d], f, level, layer, layers, &own);
            if (!iv)
                return nvn_vk_stop(r, "cannot make a storage view of image id %u", id);
            if (own)
                t.img_views[slot][at] = iv;
            ii[n] = (VkDescriptorImageInfo){ NULL, iv, VK_IMAGE_LAYOUT_GENERAL };
            w[n] = (VkWriteDescriptorSet){ .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                           .dstSet = t.set,
                                           .dstBinding = IMAGE_BINDING(k, d),
                                           .dstArrayElement = slot,
                                           .descriptorCount = 1,
                                           .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
                                           .pImageInfo = &ii[n] };
            wrote |= 1ull << (k * IMAGE_DIMS + d);
            n++;
        }
    }
    if (!fits)
        return nvn_vk_stop(r, "image id %u (format %u) has no storage view the host device supports", id,
                           v->d.format);
    t.img_surface[slot] = v->format == VK_FORMAT_E5B9G9R9_UFLOAT_PACK32 ? NVN_SURFACE_RGB9E5
                          : formatted                                    ? NVN_SURFACE_DIRECT
                                                                         : NVN_SURFACE_NONE;
    if (n)
        VK(vkUpdateDescriptorSets)(g.dev, n, w, 0, NULL);
    null_rest(slot, true, 0, wrote);
    if (nvn_trace_active && !nvn_trace_ring_on)
        rl_log(RL_LOG_INFO, "nvn", "trace: storage image id %u slot %u (format %u, host format %d, usage 0x%x) has views of kinds/dims mask 0x%llx", id,
               slot, v->d.format, (int)v->format, (unsigned)v->usage, (unsigned long long)wrote);
    return RL_OK;
}

/**
 * @brief The slot of texture id: its own number below the pinned ids, else the one it holds, or a free one, or the
 * next in turn after the work that may use it has run. A texture registered as an image needs one below nimg.
 */
/** @brief Whether a ring slot may be rewritten while earlier batches run: the set's descriptors take updates while pending. */
static bool g_ring_ok(void) { return g.unused_while_pending; }

/**
 * @brief Waits for the device when work not yet known to be finished may read slot sl's descriptors (a draw that bound it, or
 * a program that reads handles from memory, since the last full flush); false when the device failed. A slot no unfinished
 * work used is rewritten at once.
 */
static bool slot_settle_since(replay *r, uint64_t last_use)
{
    uint64_t epoch = nvn_vk_flush_epoch();
    static int always = -1;
    if (always < 0)
        always = getenv("RELIFT_NVN_SLOT_WAIT") != NULL;
    if (!always && last_use < epoch && !t.bindless_busy && t.bindless_epoch < epoch) {
        t.rebind_free++;
        return true;
    }
    t.rebind_flushed++;
    /* RELIFT_NVN_BOUND: the slot is rewritten under the batches that may still read it (the picture may break). */
    if (nvn_vk_bound_on() && !nvn_vk_bound_keeps("nvn_texset.c: texture slot rebind")) {
        nvn_vk_bound_skip("nvn_texset.c: texture slot rebind");
        return true;
    }
    return nvn_vk_flush(r);
}

/** @brief slot_settle_since with its caller's site named in the device-wait counts (nvn_wait_site). */
static bool slot_settle_since_at(replay *r, uint64_t last_use, const char *why)
{
    uint64_t epoch = nvn_vk_flush_epoch();
    static int always = -1;
    if (always < 0)
        always = getenv("RELIFT_NVN_SLOT_WAIT") != NULL;
    if (last_use < epoch && !t.bindless_busy && t.bindless_epoch < epoch && !always)
        return slot_settle_since(r, last_use);
    t.rebind_flushed++;
    if (nvn_vk_bound_on() && !nvn_vk_bound_keeps(why)) {
        nvn_vk_bound_skip(why);
        return true;
    }
    nvn_wait_site = why;
    return (nvn_vk_flush)(r);
}

static bool slot_settle_at(replay *r, uint32_t sl, const char *why) { return slot_settle_since_at(r, t.tex_epoch[sl], why); }

/** @brief A slot a draw is about to read counts as busy until nvn_texset_uses_recorded says the draw is in its batch. */
#define SLOT_BUSY UINT64_MAX

static void slot_busy_owner(uint32_t sl)
{
    if (t.syncing)
        return;
    if (t.tex_epoch[sl] != SLOT_BUSY)
        t.bound[t.nbound++] = sl;
    t.tex_epoch[sl] = SLOT_BUSY;
    t.slot_seq[sl] = UINT64_MAX;
}

static void slot_busy(uint32_t sl)
{
    if (!NVN_OWNER("a shared texture busy mark"))
        slot_busy_owner(sl);
}

uint32_t nvn_texset_test_bound(uint32_t *out, uint32_t max, uint64_t *calls, uint64_t *hits)
{
    uint32_t n = t.nbound < max ? t.nbound : max;
    memcpy(out, t.bound, n * sizeof *out);
    *calls = nvn_texset_bind_set_calls;
    *hits = nvn_texset_bind_set_hits;
    return t.nbound;
}

bool nvn_texset_draw_reads(const vimg *v, bool only)
{
    if (t.bindless_busy)
        return !only;
    bool found = false;
    for (uint32_t i = 0; i < t.nbound; i++) {
        bool match = t.tex_img[t.bound[i]] == v;
        if (match != only)
            return !only;
        found |= match;
    }
    return found;
}

void nvn_texset_uses_recorded(void)
{
    if (nvn_spec_guard((nvn_effect){ .kind = NVN_TEXTURES_RECORDED }) || !t.ok)
        return;
    for (uint32_t i = 0; i < t.nbound; i++) {
        uint32_t sl = t.bound[i];
        if (t.tex_epoch[sl] == SLOT_BUSY && t.stores[sl]) {
            if (t.tex_img[sl] && t.tex_img[sl]->aspect == VK_IMAGE_ASPECT_COLOR_BIT)
                nvn_vk_written(t.tex_img[sl]);
            t.stores[sl] = false;
        }
    }
    nvn_texset_publish_uses();
}

void nvn_texset_publish_uses(void)
{
    if (!t.ok)
        return;
    uint64_t epoch = nvn_vk_flush_epoch();
    uint64_t batch = nvn_vk_submitted() + 1;
    for (uint32_t i = 0; i < t.nbound; i++)
        if (t.tex_epoch[t.bound[i]] == SLOT_BUSY) {
            uint32_t sl = t.bound[i];
            t.tex_epoch[sl] = epoch;
            t.slot_seq[sl] = batch;
        }
    t.nbound = 0;
    if (t.bindless_busy) {
        t.bindless_epoch = epoch;
        t.bindless_busy = false;
    }
}

void nvn_texset_rewrite_report(uint64_t *texture, uint64_t *view, uint64_t *image, uint64_t *distinct)
{
    *texture = t.why_texture;
    *view = t.why_view;
    *image = t.why_image;
    *distinct = t.distinct;
    if (t.ok && t.rewritten)
        memset(t.rewritten, 0, t.ntex);
    t.distinct = 0;
}

void nvn_texset_rebinds(uint64_t *flushed, uint64_t *free_of_wait)
{
    *flushed = t.rebind_flushed;
    *free_of_wait = t.rebind_free;
}

/**
 * @brief A ring slot no unfinished batch uses; its old owner loses it. When every slot is in use by work not yet finished the
 * device is waited for (counted as exhausted). UINT32_MAX when the device failed.
 */
static uint32_t ring_take(replay *r)
{
    nvn_vk_range_hazard(NVN_HZ_SLOT);
    if (nvn_vk_range_worker()) {
        nvn_vk_range_fail("a texture slot taken from the ring");
        return UINT32_MAX;
    }
    for (int pass = 0; pass < 2; pass++) {
        uint64_t finished = nvn_vk_finished();
        for (uint32_t i = 0; i < t.ring_n; i++) {
            uint32_t sl = t.ring_lo + t.ring_cur;
            t.ring_cur = (t.ring_cur + 1) % t.ring_n;
            if (t.slot_seq[sl] > finished)
                continue;
            if (t.ring_owner[sl])
                t.dyn_of[t.ring_owner[sl] - 1] = 0;
            t.ring_owner[sl] = 0;
            if ((t.ring_taken++ & 7u) == 0) {
                uint32_t held = 0;
                for (uint32_t k = 0; k < t.ring_n; k++)
                    held += t.slot_seq[t.ring_lo + k] > finished;
                if (held > t.ring_high)
                    t.ring_high = held;
            }
            return sl;
        }
        if (pass == 0) {
            t.ring_exhausted++;
            if (!nvn_vk_flush(r))
                return UINT32_MAX;
        }
    }
    return UINT32_MAX;
}

vimg *nvn_texset_slot_image(uint32_t slot) { return t.ok && slot < t.ntex ? t.tex_img[slot] : NULL; }

void nvn_texset_ring_stats(uint64_t *taken, uint64_t *exhausted, uint32_t *high_water, uint32_t *size)
{
    *taken = t.ring_taken;
    *exhausted = t.ring_exhausted;
    *high_water = t.ring_high;
    *size = t.ring_n;
    t.ring_high = 0;
}

static int slot_for(replay *r, uint32_t id, bool image, uint32_t *slot)
{
    if (t.dynamic && !image && id < t.slots.pinned && t.ring_n && g_ring_ok()) {
        *slot = t.dyn_of[id] ? t.dyn_of[id] - 1 : UINT32_MAX;
        return RL_OK;
    }
    uint32_t evicted;
    *slot = nvn_slots_take(&t.slots, id, &evicted);
    if (*slot == UINT32_MAX)
        return nvn_vk_stop(r, "texture id %u is past the 2^20 a handle names", id);
    if (image && *slot >= t.nimg)
        return nvn_vk_stop(r, "texture id %u is registered as an image but the host holds %u images", id, t.nimg);
    if (!evicted)
        return RL_OK;
    if (!slot_settle_at(r, *slot, "nvn_texset.c: slot evicted"))
        return nvn_vk_stop(r, "the host device failed a submit");
    t.tex_img[*slot] = NULL;
    t.tex_guest[*slot] = 0;
    slot_touch(*slot);
    t.img_done[*slot] = false;
    return RL_OK;
}

void nvn_texset_image_gone(const vimg *v)
{
    if (!t.ok || !v)
        return;
    for (uint32_t sl = 0; sl < t.ntex; sl++) {
        if (t.tex_img[sl] != v)
            continue;
        for (uint32_t d = 0; d < DIMS; d++)
            if (t.tex_views[sl][d]) {
                VK(vkDestroyImageView)(g.dev, t.tex_views[sl][d], NULL);
                t.tex_views[sl][d] = NULL;
            }
        null_rest(sl, false, 0, 0);
        if (sl < t.nimg) {
            for (uint32_t at = 0; at < IMAGE_KINDS * 8u; at++)
                if (t.img_views[sl][at]) {
                    VK(vkDestroyImageView)(g.dev, t.img_views[sl][at], NULL);
                    t.img_views[sl][at] = NULL;
                }
            null_rest(sl, true, 0, 0);
        }
        t.tex_img[sl] = NULL;
        t.tex_guest[sl] = 0;
        slot_touch(sl);
        t.img_done[sl] = false;
    }
}

void nvn_texset_texture_gone(uint64_t tex)
{
    /* with registration snapshots a slot holds what its id was registered as, which a finalize does not change */
    if (!t.ok || nvn_tex_snapshot_on())
        return;
    nvn_lock();
    for (uint32_t ts = 0; ts < t.ntex; ts++)
        if (t.tex_guest[ts] == tex) {
            t.tex_guest[ts] = 0;
            slot_touch(ts);
            t.img_done[ts] = false;
            if (t.ring_owner[ts]) {
                t.dyn_of[t.ring_owner[ts] - 1] = 0;
                t.ring_owner[ts] = 0;
            }
            nvn_slots_free(&t.slots, ts);
        }
    nvn_unlock();
}

/** @brief Makes slot sl hold null descriptors only, so every read of it gives zeros; *kind and *dim get what it now says. */
static int null_slot(replay *r, uint32_t sl, uint32_t *kind, uint32_t *dim)
{
    if (t.tex_img[sl] && !nvn_vk_flush(r))
        return nvn_vk_stop(r, "the host device failed a submit");
    for (uint32_t d = 0; d < DIMS; d++)
        if (t.tex_views[sl][d]) {
            VK(vkDestroyImageView)(g.dev, t.tex_views[sl][d], NULL);
            t.tex_views[sl][d] = NULL;
        }
    *kind = 0;
    *dim = DIM_2D;
    null_rest(sl, false, 0, 0);
    t.tex_img[sl] = NULL;
    t.tex_guest[sl] = 0;
    slot_touch(sl);
    t.img_done[sl] = false;
    t.tex_kind[sl] = 0;
    memset(t.tex_view[sl], 0, sizeof t.tex_view[sl]);
    set_word(sl, *dim, *kind);
    t.null_ser[sl] = __atomic_load_n(&t.slot_ser[sl], __ATOMIC_ACQUIRE) + 1;
    return RL_OK;
}

/**
 * @brief A sampled handle whose texture id was never registered names a pool entry nothing was written to: it takes
 * a slot of its own whose every array element is a null descriptor, so it reads zeros (inferred, as for a separate
 * texture handle), and a texture registered under the id later is bound afresh.
 */
static int bind_unwritten(replay *r, uint32_t id, uint32_t sid, uint32_t *kind, uint32_t *dim, uint32_t *slot,
                          bool with_sampler)
{
    if (rl_report_unknown(0x4e564e5445584944ull ^ id, "nvn",
                          "a sampled handle names texture id %u, which no texture was registered under: it reads zeros",
                          id))
        return nvn_vk_stop(r, "texture id %u is not registered", id);
    t.dynamic = false;
    int src = slot_for(r, id, false, slot);
    if (src != RL_OK)
        return src;
    uint32_t serial = __atomic_load_n(&t.slot_ser[*slot], __ATOMIC_ACQUIRE);
    if (t.null_ser[*slot] && t.null_ser[*slot] == serial + 1) {
        *kind = 0;
        *dim = DIM_2D;
    } else if ((src = null_slot(r, *slot, kind, dim)) != RL_OK) {
        return src;
    }
    t.last_null = true;
    return with_sampler ? bind_sampler(r, sid) : RL_OK;
}

/**
 * @brief What a texture id's checks found (its registration, that its storage is live, and for
 * a handle source that it can be resident), kept with the generations they were made at: nvn_valid_gen (registrations,
 * objects made or freed, host images freed) and the pools' generation. While both stand, a bind takes them without
 * the registration lock, the object and pool lookups and the view read.
 */
typedef struct id_ok {
    uint64_t gen, tex;
    uint8_t view[NVN_VIEW_KEPT];
    bool image, resident;
} id_ok;

static id_ok *ids_ok;
static uint32_t nids_ok;

static bool id_valid_on(void) { return true; }

/** @brief The generations an id's checks are valid for, read before the checks: 0 when the cache is off. */
static uint64_t id_gens(void)
{
    if (!id_valid_on())
        return 0;
    return nvn_valid_key();
}

static bool id_cached(uint32_t id, uint64_t vg, uint64_t *tex, uint8_t view[NVN_VIEW_KEPT], bool *has_view, bool *image,
                      bool need_resident)
{
    if (!vg || id >= nids_ok)
        return false;
    const id_ok *e = &ids_ok[id];
    if (e->gen != vg || !e->tex || (need_resident && !e->resident))
        return false;
    *tex = e->tex;
    memcpy(view, e->view, NVN_VIEW_BYTES);
    view[NVN_VIEW_BYTES] = e->view[NVN_VIEW_BYTES];
    *has_view = e->view[NVN_VIEW_BYTES] != 0;
    *image = e->image;
    return true;
}

static void id_note(uint32_t id, uint64_t vg, uint64_t tex, const uint8_t view[NVN_VIEW_KEPT], bool has_view, bool image,
                    bool resident)
{
    if (!vg)
        return;
    if (id >= nids_ok) {
        uint32_t n = t.ntex > id ? t.ntex : id + 1;
        id_ok *p = realloc(ids_ok, n * sizeof *p);
        if (!p)
            return;
        memset(p + nids_ok, 0, (n - nids_ok) * sizeof *p);
        ids_ok = p;
        nids_ok = n;
    }
    id_ok *e = &ids_ok[id];
    bool same = e->gen == vg && e->tex == tex;
    e->gen = vg;
    e->tex = tex;
    memcpy(e->view, view, NVN_VIEW_BYTES);
    e->view[NVN_VIEW_BYTES] = has_view;
    e->image = image;
    e->resident = resident || (same && e->resident);
}

/**
 * @brief nvn_texset_bind; with_sampler false leaves the handle's sampler id alone (a separate texture handle names none),
 * and as_image takes the texture for an image whether it was registered as one or not (a game may bind the descriptor
 * it registered as a texture to an image slot: both are the same texture pool entry).
 */
/**
 * @brief Whether the texture at tex still has storage, as the console sees it: a texture keeps the address it was
 * initialized at, not its pool object, so one whose pool object was finalized still reads its bytes while a live pool or
 * the kept import of the finalized one covers them (a game finalizes a pool and keeps sampling the textures it made
 * in it, or makes the pool again over the same bytes). Without one, the console's GPU would read unmapped memory.
 * pool_live answers for the registered textures the set keeps in their slots (one without storage is reported and reads
 * zeros); storage_live for one a program binds.
 */
/** @brief Check mode of the registered snapshot (a test's choice 2): binds whose snapshot differs from the live texture object. */
static uint64_t snap_binds, snap_differ, snap_differ_draw;

/**
 * @brief The description texture id samples: as registered (when known then), else the
 * live object at tex.
 */
static bool id_desc(uint32_t id, uint64_t tex, nvn_tex_desc *d)
{
    if (nvn_tex_snapshot_on() && nvn_tex_registered_desc(id, d))
        return true;
    return nvn_texture_desc(tex, d);
}

static bool pool_live(uint32_t id, uint64_t tex)
{
    nvn_lookups[4]++;
    nvn_tex_desc d;
    if (!id_desc(id, tex, &d))
        return false;
    if (nvn_tex_storage(&d))
        return true;
    (void)rl_report_unknown(0x4e564e504f4f4c47ull ^ id, "nvn",
                            "texture id %u (texture 0x%llx) lies in memory pool 0x%llx, which no longer exists, and no "
                            "pool covers its storage at 0x%llx: it is not made resident and reads zeros",
                            id, (unsigned long long)tex, (unsigned long long)d.pool, (unsigned long long)d.storage);
    return false;
}

/**
 * @brief pool_live for a texture a program binds: RL_OK with *live set when it has storage. One whose storage address
 * was recorded but that no pool covers any longer is a stop; one with none recorded (its pool was unknown when it was
 * recorded) reads zeros, as before.
 */
static int storage_live(replay *r, uint32_t id, uint64_t tex, bool *live)
{
    nvn_tex_desc d;
    *live = id_desc(id, tex, &d) && nvn_tex_storage(&d);
    if (*live || !d.storage)
        return RL_OK;
    return nvn_vk_stop(r,
                       "texture id %u (texture 0x%llx) lies in memory pool 0x%llx, which no longer exists, and no pool "
                       "covers its storage at 0x%llx: the console's GPU would read unmapped memory",
                       id, (unsigned long long)tex, (unsigned long long)d.pool, (unsigned long long)d.storage);
}

static uint32_t write_sampled(uint32_t sl, vimg *v, uint32_t kind, uint32_t dim, const nvn_view *nv)
{
    for (uint32_t d = 0; d < DIMS; d++)
        if (t.tex_views[sl][d]) {
            uint32_t slot = t.cur_slot;
            if (t.ndead_views[slot] < DEAD_VIEWS)
                t.dead_views[slot][t.ndead_views[slot]++] = t.tex_views[sl][d];
            else
                VK(vkDestroyImageView)(g.dev, t.tex_views[sl][d], NULL);
            t.tex_views[sl][d] = NULL;
        }
    VkDescriptorImageInfo ii[DIMS];
    VkWriteDescriptorSet w[DIMS];
    uint32_t layers = nvn_texset_view_layers(v, nv);
    uint32_t n = 0, fit = nvn_texset_fit(dim, v->d.width, v->d.height, layers);
    for (uint32_t d = 0; d < DIMS; d++) {
        if (!(fit & (1u << d)))
            continue;
        /* a view made for nv is kept by v and destroyed with it, as the image's own views are */
        bool own;
        VkImageView iv = nvn_vk_view_kept(v, view_types[d], nv, &own);
        if (!iv)
            return d;
        if (own)
            t.tex_views[sl][d] = iv;
        ii[n] = (VkDescriptorImageInfo){ NULL, iv, VK_IMAGE_LAYOUT_GENERAL };
        w[n] = (VkWriteDescriptorSet){ .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                       .dstSet = t.set,
                                       .dstBinding = 1 + 10 * kind + d,
                                       .dstArrayElement = sl,
                                       .descriptorCount = 1,
                                       .descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
                                       .pImageInfo = &ii[n] };
        n++;
    }
    VK(vkUpdateDescriptorSets)(g.dev, n, w, 0, NULL);
    null_rest(sl, false, kind, fit);
    return UINT32_MAX;
}

bool nvn_texset_syncing(void) { return t.syncing; }

bool nvn_texset_image_moved(replay *r, vimg *v)
{
    if (!t.ok)
        return true;
    for (uint32_t sl = 0; sl < t.ntex; sl++) {
        if (t.tex_img[sl] != v)
            continue;
        if (!slot_settle_at(r, sl, "nvn_texset.c: image moved to device memory"))
            return false;
        nvn_view nv;
        bool has_view = t.tex_view[sl][NVN_VIEW_BYTES] != 0;
        if (has_view && nvn_view_read(r->c, r->mem, t.tex_view[sl], &nv) != RL_OK)
            return false;
        uint32_t dim = dim_of(has_view && nv.has_target ? nv.target : v->d.target);
        if (write_sampled(sl, v, t.tex_kind[sl], dim, has_view ? &nv : NULL) != UINT32_MAX) {
            nvn_vk_fatal(r->c, "texture slot %u: no view of its image after the image moved to device memory", sl);
            return false;
        }
        if (sl < t.nimg) {
            for (uint32_t at = 0; at < IMAGE_KINDS * 8u; at++)
                if (t.img_views[sl][at]) {
                    if (t.ndead_views[t.cur_slot] == DEAD_VIEWS) {
                        if (!nvn_vk_flush(r))
                            return false;
                        VK(vkDestroyImageView)(g.dev, t.img_views[sl][at], NULL);
                    } else {
                        t.dead_views[t.cur_slot][t.ndead_views[t.cur_slot]++] = t.img_views[sl][at];
                    }
                    t.img_views[sl][at] = NULL;
                }
            null_rest(sl, true, 0, 0);
            t.img_done[sl] = false;
        }
        slot_touch(sl);
    }
    return true;
}

static int bind_texture_slot(replay *r, uint32_t handle, uint32_t *kind, uint32_t *dim, uint32_t *slot, bool with_sampler,
                             bool as_image)
{
    if (!make_whole())
        return nvn_vk_stop(r, "cannot make the texture set");
    uint32_t id = handle & 0xfffffu, sid = handle >> 20;
    t.last_by_snap = false;
    t.last_null = false;
    if (__builtin_expect(sd.nlate != 0, 0) && !t.syncing)
        sweep_late_bind(id);
    uint8_t view[NVN_VIEW_KEPT] = { 0 };
    bool has_view = false, image = false;
    uint64_t vg = id_gens();
    uint64_t tex = 0;
    if (!id_cached(id, vg, &tex, view, &has_view, &image, false)) {
        tex = nvn_tex_registered(id, view, &has_view, &image);
        if (tex) {
            bool live = false;
            int rc = storage_live(r, id, tex, &live);
            if (rc != RL_OK)
                return rc;
            if (!live) {
                (void)pool_live(id, tex);
                tex = 0;
            } else {
                id_note(id, vg, tex, view, has_view, image, false);
            }
        }
    }
    if (!tex && !as_image)
        return bind_unwritten(r, id, sid, kind, dim, slot, with_sampler);
    if (!tex)
        return nvn_vk_stop(r, "texture id %u (handle 0x%x) is not registered", id, handle);
    image |= as_image;
    int src = slot_for(r, id, image, slot);
    if (src != RL_OK)
        return src;
    uint32_t sl = *slot;
    bool ring = sl == UINT32_MAX || (sl >= t.ring_lo && t.ring_n && sl < t.ring_lo + t.ring_n && t.ring_owner[sl] == id + 1);
    uint64_t was_used = sl == UINT32_MAX ? 0 : t.tex_epoch[sl];
    t.last_was = was_used;
    view[NVN_VIEW_BYTES] = has_view;
    nvn_tex_desc snap;
    int snap_mode = nvn_tex_snapshot_on();
    bool by_snap = snap_mode && nvn_tex_registered_desc(id, &snap);
    t.last_by_snap = by_snap;
    if (by_snap && snap_mode == 2) {
        nvn_tex_desc live;
        snap_binds++;
        if (!nvn_texture_desc(tex, &live) || memcmp(&live, &snap, sizeof snap)) {
            snap_differ_draw += !t.syncing;
            snap_differ++;
            static uint32_t logged_sync, logged_draw;
            if (t.syncing ? logged_sync++ < 10 : logged_draw++ < 40)
                rl_log(RL_LOG_INFO, "nvn",
                       "registration snapshot: present %llu, id %u (texture 0x%llx) is bound (by %s) while the object no longer describes "
                       "what was registered (storage 0x%llx format %u %ux%u, now 0x%llx format %u %ux%u)",
                       (unsigned long long)g.presents, id, (unsigned long long)tex,
                       t.syncing ? "the registered sync" : "a draw",
                       (unsigned long long)snap.storage, snap.format, snap.width,
                       snap.height, (unsigned long long)live.storage, live.format, live.width, live.height);
        }
    }
    vimg *v = by_snap ? nvn_vk_image_desc(r, &snap, tex) : nvn_vk_image(r, tex);
    if (!v)
        return NVN_PENDING();
    nvn_vk_reading(v);
    if (!nvn_vk_refresh(r, v))
        return nvn_vk_stop(r, "cannot refill texture id %u from its storage", id);
    if (sl != UINT32_MAX && t.tex_img[sl] == v && t.tex_guest[sl] == tex && !memcmp(t.tex_view[sl], view, sizeof view)) {
        slot_busy(sl);
        nvn_vk_dispatch_image(v, t.tex_level[sl], image, t.tex_layer[sl], t.tex_layers[sl], image);
        *kind = t.tex_kind[sl];
        if (t.dims_host)
            *dim = t.dims_host[sl];
        else if (!nvn_vk_read_bytes(dim, t.dims.map + 4ull * sl, 4))
            return nvn_vk_stop(r, "texture dimensions unavailable");
        *dim &= 0xffu;
        return !with_sampler || (image && !nvn_sampler_registered(sid, (uint8_t[128]){ 0 })) ? RL_OK : bind_sampler(r, sid);
    }
    nvn_view nv;
    VkFormat vf = v->format;
    if (has_view) {
        int rc = nvn_view_read(r->c, r->mem, view, &nv);
        if (rc != RL_OK)
            return rc;
        VkImageAspectFlags a;
        if (nv.has_format && nv.format != v->d.format &&
            (vf = nvn_vk_view_format(v, nv.format, &a)) == VK_FORMAT_UNDEFINED)
            return nvn_vk_stop(r, "texture id %u is registered with a view of format %u over format %u", id, nv.format,
                               v->d.format);
        if ((nv.has_levels && (nv.base_level < 0 || nv.num_levels < 0)) ||
            (nv.has_layers && (nv.min_layer < 0 || nv.num_layers < 0)))
            return nvn_vk_stop(r, "texture id %u is registered with a view of levels %d+%d, layers %d+%d", id,
                               nv.base_level, nv.num_levels, nv.min_layer, nv.num_layers);
    }
    *kind = nvn_vk_format_kind(vf);
    *dim = dim_of(has_view && nv.has_target ? nv.target : v->d.target);
    if ((*dim == DIM_2D_MS || *dim == DIM_2D_MS_ARRAY) != (nvn_vk_sample_bits(&v->d) != VK_SAMPLE_COUNT_1_BIT))
        return nvn_vk_stop(r, "texture id %u of %u samples is registered as a view of target %u", id, v->d.samples,
                           has_view && nv.has_target ? nv.target : v->d.target);
    if (ring) {
        /* the id's new descriptor goes into a slot nothing unfinished reads; the old slot keeps what the batches in flight use */
        sl = ring_take(r);
        if (sl == UINT32_MAX)
            return nvn_vk_stop(r, "the host device failed a submit");
        *slot = sl;
        t.dyn_of[id] = sl + 1;
        t.ring_owner[sl] = id + 1;
        t.tex_img[sl] = NULL;
        t.tex_guest[sl] = 0;
        slot_touch(sl);
        t.img_done[sl] = false;
        was_used = 0;
    }
    t.tex_epoch[sl] = was_used;
    if (!ring && t.tex_img[sl]) {
        if (t.tex_guest[sl] != tex)
            t.why_texture++;
        else if (t.tex_img[sl] != v)
            t.why_image++;
        else
            t.why_view++;
        if (t.rewritten && !t.rewritten[sl]) {
            t.rewritten[sl] = 1;
            t.distinct++;
        }
    }
    if (!ring && t.tex_img[sl] && !slot_settle_at(r, sl, "nvn_texset.c: id's slot rebound"))
        return nvn_vk_stop(r, "the host device failed a submit");
    slot_busy(sl);
    uint32_t bad = write_sampled(sl, v, *kind, *dim, has_view ? &nv : NULL);
    if (bad != UINT32_MAX)
        return nvn_vk_stop(r, "cannot make a view of texture id %u as dimension %u", id, bad);
    t.tex_level[sl] = has_view && nv.has_levels ? (uint32_t)nv.base_level : 0;
    t.img_done[sl] = false;
    t.tex_target[sl] = has_view && nv.has_target ? nv.target : v->d.target;
    t.tex_layer[sl] = has_view && nv.has_layers ? (uint32_t)nv.min_layer : 0;
    t.tex_layers[sl] = has_view && nv.has_layers ? (uint32_t)nv.num_layers : 0;
    t.tex_img[sl] = v;
    slot_touch(sl);
    t.tex_kind[sl] = *kind;
    t.tex_guest[sl] = tex;
    memcpy(t.tex_view[sl], view, sizeof view);
    set_word(sl, *dim, *kind);
    nvn_vk_dispatch_image(v, t.tex_level[sl], image, t.tex_layer[sl], t.tex_layers[sl], image);
    return !with_sampler || (image && !nvn_sampler_registered(sid, (uint8_t[128]){ 0 })) ? RL_OK : bind_sampler(r, sid);
}

static int bind_texture(replay *r, uint32_t handle, uint32_t *kind, uint32_t *dim, uint32_t *slot, bool with_sampler,
                        bool as_image)
{
    int rc = bind_texture_slot(r, handle, kind, dim, slot, with_sampler, as_image);
    if (rc == RL_OK && nvn_diff_on()) {
        uint8_t view[NVN_VIEW_KEPT] = { 0 };
        bool has_view = false, image = false;
        nvn_tex_registered(handle & 0xfffffu, view, &has_view, &image);
        view[NVN_VIEW_BYTES] = has_view;
        nvn_diff_texture(t.tex_img[*slot], handle & 0xfffffu, *slot, *kind, *dim, image || as_image,
                         t.tex_level[*slot], t.tex_layer[*slot], view, with_sampler ? handle >> 20 : UINT32_MAX);
    }
    if (rc == RL_OK && nvn_scene_capturing) {
        uint8_t view[NVN_VIEW_KEPT] = { 0 };
        bool has_view = false, image = false;
        nvn_tex_registered(handle & 0xfffffu, view, &has_view, &image);
        nvn_scene_note_texture(t.tex_img[*slot], image || as_image);
    }
    if (rc == RL_OK && nvn_trace_active) {
        uint8_t view[NVN_VIEW_KEPT] = { 0 };
        bool has_view = false, image = false;
        nvn_tex_registered(handle & 0xfffffu, view, &has_view, &image);
        view[NVN_VIEW_BYTES] = has_view;
        image |= as_image;
        nvn_trace_texture(r, t.tex_img[*slot], handle & 0xfffffu, *slot, *kind, *dim, image, view,
                          with_sampler ? handle >> 20 : UINT32_MAX);
    }
    return rc;
}

static _Thread_local nvn_texset_log *t_log;
static int group_on;

void nvn_texset_group_begin(void) { __atomic_store_n(&group_on, 1, __ATOMIC_RELEASE); }

void nvn_texset_group_end(void) { __atomic_store_n(&group_on, 0, __ATOMIC_RELEASE); }

bool nvn_texset_group_on(void) { return __atomic_load_n(&group_on, __ATOMIC_ACQUIRE) != 0; }

/** @brief On a thread preparing a range: the range needs the replay thread for why; RL_PENDING ends its draw. */
static int log_fail(replay *r, const char *why);


int nvn_texset_bind(replay *r, uint32_t handle, uint32_t *kind, uint32_t *dim, uint32_t *slot)
{
    if (__builtin_expect(t_log != NULL, 0))
        return log_fail(r, "a texture bind a range's log cannot take");
    if (__builtin_expect(group_on, 0))
        return nvn_vk_stop(r, "the replay thread bound a texture while a group of ranges was being prepared");
    t.dynamic = true;
    int rc = bind_texture(r, handle, kind, dim, slot, true, false);
    t.dynamic = false;
    return rc;
}

#define BIND_SET_MAX 32u

uint64_t nvn_texset_bind_set_hits, nvn_texset_bind_set_calls;

/**
 * @brief A handle set nvn_texset_bind_set bound, and what its binds read: the rare key (nvn_texset_rare_key), the
 * texture object generation when a handle took its live texture object rather than its registration snapshot (else 0),
 * and per handle its id's registration serial and its slot's write serial after the binds.
 */
#define FINE_SLOTS 4096u
typedef struct fine_set {
    const void *owner;
    /** @brief The memo's call count when the set was last bound through this entry: a miss replaces the older of two. */
    uint64_t used;
    uint32_t bank, n;
    uint64_t rare, texobj;
    uint32_t handle[BIND_SET_MAX], kind[BIND_SET_MAX], dim[BIND_SET_MAX], slot[BIND_SET_MAX];
    uint32_t reg[BIND_SET_MAX], ser[BIND_SET_MAX];
    vimg *img[BIND_SET_MAX];
} fine_set;

/** @brief The handle set memo's calls and why each that was not a hit missed: no set kept for the handles, the rare key or
 * the texture object generation moved, a handle's registration changed, a slot was written. */
static struct {
    uint64_t calls, hits, empty, rare, reg, slot, kept;
    /** @brief Of the sets with none kept, those whose entry another set held (an eviction); and the sets bound the
     * long way that were not kept, by why: a handle left without an image (unregistered, or its storage gone), a
     * slot or registration that moved during the binds, the rare key or texture object generation that moved. */
    uint64_t evicted, nk_null, nk_moved, nk_rare;
    /** @brief calls before the last report (fine_n is cleared at each), so an entry's use stamps keep growing. */
    uint64_t total;
} fine_n;

void nvn_texset_bind_set_report(double frames)
{
    if (frames <= 0)
        return;
    if (fine_n.calls)
        rl_log(RL_LOG_INFO, "nvn",
               "texture handle sets per present: %.1f bound, %.1f taken from the memo; misses: %.1f none kept, "
               "%.1f rare key, %.1f registration, %.1f slot written; %.1f kept; of none kept %.1f evicted by another set; "
               "not kept: %.1f a handle without an image, %.1f a slot or registration moved, %.1f the rare key moved",
               fine_n.calls / frames, fine_n.hits / frames, fine_n.empty / frames, fine_n.rare / frames,
               fine_n.reg / frames, fine_n.slot / frames, fine_n.kept / frames, fine_n.evicted / frames,
               fine_n.nk_null / frames, fine_n.nk_moved / frames, fine_n.nk_rare / frames);
    uint64_t total = fine_n.total + fine_n.calls;
    memset(&fine_n, 0, sizeof fine_n);
    fine_n.total = total;
}

/** @brief The replay thread's handle set memo, which threads preparing ranges read during a group. */
static fine_set *main_memo;

static bool memo_matches(const fine_set *entry, const void *owner, uint32_t bank, uint32_t n,
                         const uint32_t *handles)
{
    return entry->owner == owner && entry->bank == bank && entry->n == n &&
           !memcmp(entry->handle, handles, n * sizeof *handles);
}

static fine_set *memo_lookup(fine_set *memo, const void *owner, uint32_t bank, uint32_t n,
                             const uint32_t *handles, fine_set **replace)
{
    uint64_t h = ((uintptr_t)owner >> 4) * 0x9E3779B97F4A7C15ull ^ bank * 0xC2B2AE3D27D4EB4Full;
    for (uint32_t i = 0; i < n; i++)
        h = (h ^ handles[i]) * 0x100000001b3ull;
    h *= 0x9E3779B97F4A7C15ull;
    unsigned ways = 4;
    fine_set *set = memo + ((h >> 52) & ~UINT64_C(3));
    fine_set *victim = set;
    for (unsigned i = 0; i < ways; i++) {
        fine_set *way = &set[i];
        if (memo_matches(way, owner, bank, n, handles))
            return way;
        if (replace && victim->owner && (!way->owner || way->used < victim->used))
            victim = way;
    }
    if (replace)
        *replace = victim;
    return NULL;
}

/** @brief A range's log of what its handle set binds did to shared state (nvn_texset_log_join applies it). */
struct nvn_texset_log {
    struct {
        fine_set *b;
        uint32_t n;
        uint32_t slot[BIND_SET_MAX];
        vimg *img[BIND_SET_MAX];
    } *hit;
    uint32_t nhit, cap;
    const char *failed;
};

nvn_texset_log *nvn_texset_log_new(void) { return calloc(1, sizeof(nvn_texset_log)); }

void nvn_texset_log_free(nvn_texset_log *l)
{
    if (l)
        free(l->hit);
    free(l);
}

void nvn_texset_log_use(nvn_texset_log *l)
{
    if (l) {
        l->nhit = 0;
        l->failed = NULL;
    }
    t_log = l;
}

bool nvn_texset_log_failed(const nvn_texset_log *l, const char **why)
{
    if (why)
        *why = l->failed;
    return l->failed != NULL;
}

/** @brief On a thread preparing a range: the range needs the replay thread for why; RL_PENDING ends its draw. */
static int log_fail(replay *r, const char *why)
{
    (void)r;
    if (!t_log->failed)
        t_log->failed = why;
    return nvn_vk_range_fail(why);
}

/**
 * @brief bind_set_fine on a thread preparing a range: the replay thread's memo, read only; a hit whose images all need
 * nothing is logged, anything else fails the range.
 */
static int bind_set_logged(replay *r, const void *owner, uint32_t bank, uint32_t n, const uint32_t *handles,
                           uint32_t *kind, uint32_t *dim, uint32_t *slot)
{
    fine_set *memo = __atomic_load_n(&main_memo, __ATOMIC_ACQUIRE);
    if (!memo || !nvn_texset_group_on())
        return log_fail(r, "a texture bind outside a group of ranges");
    fine_set *b = memo_lookup(memo, owner, bank, n, handles, NULL);
    if (!b)
        return log_fail(r, "a texture set the memo does not hold");
    uint64_t rare = nvn_texset_rare_key(), texobj = __atomic_load_n(&nvn_texset_texobj_gen, __ATOMIC_ACQUIRE);
    if (b->rare != rare || (b->texobj && b->texobj != texobj))
        return log_fail(r, "a texture set whose key moved");
    for (uint32_t i = 0; i < n; i++) {
        uint32_t sl = b->slot[i], id = handles[i] & 0xfffffu;
        if (b->reg[i] != nvn_tex_reg_serial(id) || __atomic_load_n(&t.slot_ser[sl], __ATOMIC_ACQUIRE) != b->ser[i] ||
            t.tex_img[sl] != b->img[i] ||
            !(sl < t.ring_lo || sl >= t.ring_lo + t.ring_n || (t.ring_owner[sl] == id + 1 && t.dyn_of[id] == sl + 1)))
            return log_fail(r, "a texture set whose slots moved");
        if (!b->img[i])
            return log_fail(r, "a texture set with an unregistered handle");
        if (!nvn_vk_image_idle(b->img[i]))
            return log_fail(r, "a texture set with an image to sync or refresh");
    }
    nvn_texset_log *l = t_log;
    if (l->nhit == l->cap) {
        uint32_t cap = l->cap ? l->cap * 2 : 64;
        void *p = realloc(l->hit, cap * sizeof *l->hit);
        if (!p)
            return log_fail(r, "no memory for the range's texture log");
        l->hit = p;
        l->cap = cap;
    }
    __typeof__(l->hit[0]) *e = &l->hit[l->nhit++];
    e->b = b;
    e->n = n;
    for (uint32_t i = 0; i < n; i++) {
        vimg *v = b->img[i];
        uint32_t sl = b->slot[i];
        nvn_vk_reading(v);
        nvn_vk_dispatch_image(v, t.tex_level[sl], false, t.tex_layer[sl], t.tex_layers[sl], false);
        e->slot[i] = sl;
        e->img[i] = v;
        kind[i] = b->kind[i];
        dim[i] = b->dim[i];
        slot[i] = sl;
    }
    return RL_OK;
}

bool nvn_texset_log_prepare(const nvn_texset_log *l)
{
    if (NVN_OWNER("texture log adoption"))
        return false;
    if (l->failed)
        return false;
    for (uint32_t i = 0; i < t.nbound; i++)
        if (t.stores[t.bound[i]])
            return false;
    /* the ranges before this one changed nothing its binds took: every image still needs nothing */
    for (uint32_t k = 0; k < l->nhit; k++)
        for (uint32_t i = 0; i < l->hit[k].n; i++)
            if (t.stores[l->hit[k].slot[i]] || !nvn_vk_image_idle(l->hit[k].img[i]) ||
                t.tex_img[l->hit[k].slot[i]] != l->hit[k].img[i])
                return false;
    return true;
}

void nvn_texset_log_publish(nvn_texset_log *l, bool trim)
{
    /* then what each hit did on the replay thread, in order: the memo's use stamp, the image stamps, the busy marks */
    for (uint32_t k = 0; k < l->nhit; k++) {
        fine_n.calls++;
        nvn_texset_bind_set_calls++;
        l->hit[k].b->used = fine_n.calls + fine_n.total;
        for (uint32_t i = 0; i < l->hit[k].n; i++) {
            nvn_vk_publish_idle_image(l->hit[k].img[i], trim, t.syncing);
            slot_busy_owner(l->hit[k].slot[i]);
        }
        fine_n.hits++;
        nvn_texset_bind_set_hits++;
    }
}

bool nvn_texset_log_join(replay *r, nvn_texset_log *l)
{
    (void)r;
    if (!nvn_texset_log_prepare(l))
        return false;
    nvn_texset_log_publish(l, nvn_trim_mode() != 0);
    return true;
}

static int bind_set_fine(replay *r, const void *owner, uint32_t bank, uint32_t n, const uint32_t *handles, uint32_t *kind,
                         uint32_t *dim, uint32_t *slot)
{
    if (__builtin_expect(t_log != NULL, 0))
        return bind_set_logged(r, owner, bank, n, handles, kind, dim, slot);
    static _Thread_local fine_set *memo;
    if (!memo && !(memo = calloc(FINE_SLOTS, sizeof *memo)))
        return -1;
    if (!nvn_vk_range_worker() && !main_memo)
        __atomic_store_n(&main_memo, memo, __ATOMIC_RELEASE);
    fine_n.calls++;
    nvn_texset_bind_set_calls++;
    fine_set *victim = NULL;
    fine_set *b = memo_lookup(memo, owner, bank, n, handles, &victim);
    bool match = b != NULL;
    if (!b)
        b = victim;
    b->used = fine_n.calls + fine_n.total;
    uint64_t rare = nvn_texset_rare_key(), texobj = __atomic_load_n(&nvn_texset_texobj_gen, __ATOMIC_ACQUIRE);
    uint32_t reg[BIND_SET_MAX];
    for (uint32_t i = 0; i < n; i++)
        reg[i] = nvn_tex_reg_serial(handles[i] & 0xfffffu);
    if (match) {
        bool ok = b->rare == rare && (!b->texobj || b->texobj == texobj);
        if (!ok)
            fine_n.rare++;
        for (uint32_t i = 0; i < n && ok; i++)
            if (b->reg[i] != reg[i]) {
                ok = false;
                fine_n.reg++;
            }
        for (uint32_t i = 0; i < n && ok; i++) {
            uint32_t sl = b->slot[i], id = handles[i] & 0xfffffu;
            ok = __atomic_load_n(&t.slot_ser[sl], __ATOMIC_ACQUIRE) == b->ser[i] && t.tex_img[sl] == b->img[i] &&
                 (sl < t.ring_lo || sl >= t.ring_lo + t.ring_n ||
                  (t.ring_owner[sl] == id + 1 && t.dyn_of[id] == sl + 1));
            if (!ok)
                fine_n.slot++;
        }
        if (ok) {
            for (uint32_t i = 0; i < n; i++) {
                vimg *v = b->img[i];
                uint32_t sl = b->slot[i];
                if (v) {
                    if (!nvn_vk_image_sync(r, v))
                        return NVN_PENDING();
                    nvn_vk_reading(v);
                    if (!nvn_vk_refresh(r, v))
                        return nvn_vk_stop(r, "cannot refill a texture from its storage");
                }
                slot_busy(sl);
                if (v)
                    nvn_vk_dispatch_image(v, t.tex_level[sl], false, t.tex_layer[sl], t.tex_layers[sl], false);
                kind[i] = b->kind[i];
                dim[i] = b->dim[i];
                slot[i] = sl;
            }
            if (nvn_texset_rare_key() != rare)
                b->owner = NULL;
            fine_n.hits++;
            nvn_texset_bind_set_hits++;
            return RL_OK;
        }
    } else {
        fine_n.empty++;
        fine_n.evicted += b->owner != NULL;
    }
    b->owner = NULL;
    bool keep = true, live = false, null = false;
    for (uint32_t i = 0; i < n; i++) {
        int rc = nvn_texset_bind(r, handles[i], &kind[i], &dim[i], &slot[i]);
        if (rc != RL_OK)
            return rc;
        uint32_t sl = slot[i];
        if (sl >= t.ntex || (!t.tex_img[sl] && !t.last_null)) {
            keep = false;
            null = true;
            continue;
        }
        live |= t.tex_img[sl] && !t.last_by_snap;
        b->img[i] = t.tex_img[sl];
        b->ser[i] = __atomic_load_n(&t.slot_ser[sl], __ATOMIC_ACQUIRE);
    }
    for (uint32_t i = 0; i < n && keep; i++)
        keep = __atomic_load_n(&t.slot_ser[slot[i]], __ATOMIC_ACQUIRE) == b->ser[i] &&
               t.tex_img[slot[i]] == b->img[i] && nvn_tex_reg_serial(handles[i] & 0xfffffu) == reg[i];
    bool same_rare = nvn_texset_rare_key() == rare && __atomic_load_n(&nvn_texset_texobj_gen, __ATOMIC_ACQUIRE) == texobj;
    if (null)
        fine_n.nk_null++;
    else if (!keep)
        fine_n.nk_moved++;
    else if (!same_rare)
        fine_n.nk_rare++;
    if (keep && same_rare) {
        b->owner = owner;
        b->bank = bank;
        b->n = n;
        b->rare = rare;
        b->texobj = live ? texobj : 0;
        memcpy(b->handle, handles, 4u * n);
        memcpy(b->kind, kind, 4u * n);
        memcpy(b->dim, dim, 4u * n);
        memcpy(b->slot, slot, 4u * n);
        memcpy(b->reg, reg, 4u * n);
        fine_n.kept++;
    }
    return RL_OK;
}

/**
 * @brief nvn_texset_bind for each of n handles (as a program of owner reads them from bank), in order, giving each its
 * kind, dim and slot. A set bound before by the same owner and bank with exactly these handles, whose ids'
 * registrations, slots and the rare key (nvn_texset_rare_key) have not changed since, still names the same image in
 * the same slot for each handle (fine_set), so a hit does only what a bind owes per draw: the image's alias sync (what
 * the GPU drew over its bytes since), the read mark, the refresh from guest storage, the slot's use by this batch and
 * registered sync runs, a late registration is pending or a trace or differential capture is on, are bound the long
 * way.
 */
int nvn_texset_bind_set(replay *r, const void *owner, uint32_t bank, uint32_t n, const uint32_t *handles, uint32_t *kind,
                        uint32_t *dim, uint32_t *slot)
{
    if (__builtin_expect(t_log != NULL, 0)) {
        if (t.syncing || !n || n > BIND_SET_MAX || sd.nlate || nvn_diff_on() || nvn_trace_active)
            return log_fail(r, "a texture set the memo cannot take");
        return bind_set_logged(r, owner, bank, n, handles, kind, dim, slot);
    }
    if (__builtin_expect(group_on, 0))
        return nvn_vk_stop(r, "the replay thread bound a texture while a group of ranges was being prepared");
    if (!t.syncing && n && n <= BIND_SET_MAX && sd.nlate == 0 && !nvn_diff_on() && !nvn_trace_active) {
        int rc = bind_set_fine(r, owner, bank, n, handles, kind, dim, slot);
        if (rc != -1)
            return rc;
    }
    for (uint32_t i = 0; i < n; i++) {
        int rc = nvn_texset_bind(r, handles[i], &kind[i], &dim[i], &slot[i]);
        if (rc != RL_OK)
            return rc;
    }
    return RL_OK;
}

int nvn_texset_separate_texture(replay *r, uint32_t handle, uint32_t *slot)
{
    if (__builtin_expect(t_log != NULL, 0))
        return log_fail(r, "a texture bind a range's log cannot take");
    if (__builtin_expect(group_on, 0))
        return nvn_vk_stop(r, "the replay thread bound a texture while a group of ranges was being prepared");
    uint8_t view[NVN_VIEW_KEPT];
    bool has_view = false, image = false;
    if (!nvn_tex_registered(handle & 0xfffffu, view, &has_view, &image)) {
        *slot = UINT32_MAX;
        return RL_OK;
    }
    uint32_t kind, dim;
    t.dynamic = true;
    int rc = bind_texture(r, handle, &kind, &dim, slot, false, false);
    t.dynamic = false;
    return rc;
}

bool nvn_texset_view_fits(const vimg *v, const nvn_view *nv)
{
    VkImageAspectFlags a;
    return !nv->has_format || nv->format == v->d.format || nvn_vk_view_format(v, nv->format, &a) != VK_FORMAT_UNDEFINED;
}

/**
 * @brief Whether the texture registered under id can be made resident: the layer can make a host image of it, and see
 * it through the view it was registered with. A registration the layer cannot (a format or target it does not handle,
 * or a view format of blocks of another footprint, as a descriptor left from an earlier use of the pool entry may) is
 * not made resident: it is reported once, and a program that does sample it stops as the bind of a handle in a
 * constant bank does.
 */
static int resident_ok(replay *r, uint32_t id, uint64_t tex, const uint8_t *view, bool has_view, bool *ok)
{
    *ok = true;
    nvn_tex_desc d;
    if (id_desc(id, tex, &d) && !nvn_vk_can_image(&d)) {
        *ok = false;
        (void)rl_report_unknown(0x4e564e4e4f494d47ull ^ id, "nvn",
                                "texture id %u is registered with format %u, target %u, %u samples, which the layer "
                                "cannot make a host image of: it is not made resident",
                                id, d.format, d.target, d.samples);
        return RL_OK;
    }
    if (!has_view)
        return RL_OK;
    vimg *v = nvn_vk_image(r, tex);
    if (!v)
        return NVN_PENDING();
    nvn_view nv;
    int rc = nvn_view_read(r->c, r->mem, view, &nv);
    if (rc != RL_OK)
        return rc;
    if (!nvn_texset_view_fits(v, &nv)) {
        *ok = false;
        (void)rl_report_unknown(0x4e564e5645574944ull ^ id, "nvn",
                                "texture id %u is registered with a view of format %u over format %u, which the host cannot "
                                "give it: it is not made resident",
                                id, nv.format, v->d.format);
    }
    return RL_OK;
}

/**
 * @brief A registered id whose texture's memory pool is gone reads zeros, as its handle bound from a constant bank does:
 * the slot of its own (ids below the pinned ones) drops the image it may still hold from before the pool went.
 */
static int stale_slot(replay *r, uint32_t id)
{
    if (id >= t.slots.pinned || !t.tex_img[id])
        return RL_OK;
    uint32_t kind, dim;
    return null_slot(r, id, &kind, &dim);
}

/**
 * @brief Brings the texture registered under synced id up to date in its slot: a slot that still holds the image of the
 * same registration only has its bytes checked (nvn_vk_refresh, by its write watch where it has one); a changed
 * registration is bound again, and one whose pool is gone reads zeros.
 */
static int refresh_synced(replay *r, uint32_t id)
{
    uint8_t view[NVN_VIEW_KEPT];
    bool has_view, image;
    uint64_t vg = id_gens(), tex = 0;
    if (!id_cached(id, vg, &tex, view, &has_view, &image, false)) {
        tex = nvn_tex_registered(id, view, &has_view, &image);
        if (!tex)
            return RL_OK;
        if (!pool_live(id, tex))
            return stale_slot(r, id);
    }
    if (t.tex_img[id] && t.tex_guest[id] == tex) {
        if (!nvn_vk_refresh(r, t.tex_img[id]))
            return nvn_vk_stop(r, "cannot refill texture id %u from its storage", id);
        return RL_OK;
    }
    bool ok;
    int rc = resident_ok(r, id, tex, view, has_view, &ok);
    if (rc != RL_OK || !ok)
        return rc;
    uint32_t kind, dim, slot;
    rc = bind_texture(r, id, &kind, &dim, &slot, false, false);
    if (rc == RL_OK && t.tex_img[slot])
        t.tex_img[slot]->synced = true;
    return rc;
}

/** @brief nvn_texset_sync_registered's work, see there. */
/** @brief RELIFT_NVN_SWEEP_QUIET=1: see sync_registered_body. */
static bool sweep_quiet_on(void)
{
    static int on = -1;
    static int8_t is_ab = -1;
    return nvn_texset_narrow_on() && nvn_flag_on("RELIFT_NVN_SWEEP_QUIET", &on, &is_ab);
}

/** @brief RELIFT_NVN_SWEEP_LOG=1 (with SWEEP_QUIET): the sweep visits only the textures the watch write log names. */
static bool sweep_log_on(void)
{
    static int on = -1;
    static int8_t is_ab = -1;
    return nvn_texset_narrow_on() && nvn_flag_on("RELIFT_NVN_SWEEP_LOG", &on, &is_ab);
}

static int sweep_ent_cmp(const void *a, const void *b)
{
    const struct sweep_ent *x = a, *y = b;
    return x->lo < y->lo ? -1 : x->lo > y->lo;
}

/**
 * @brief Sorts the synced textures whose whole storage a watch covers by storage address; the others (no covering
 * watch, buffers, GPU-written images whose refresh syncs aliases) go to the always-visited list. False on no memory.
 */
static bool sweep_index(void)
{
    uint64_t gen = __atomic_load_n(&nvn_texset_gen, __ATOMIC_RELAXED);
    if (t.index_gen == gen + 1 && t.index_count == t.nsynced)
        return true;
    if (t.capby < t.nsynced) {
        void *p = realloc(t.by_storage, t.nsynced * sizeof *t.by_storage);
        void *q = p ? realloc(t.always, t.nsynced * sizeof *t.always) : NULL;
        if (p)
            t.by_storage = p;
        if (q)
            t.always = q;
        if (!p || !q)
            return false;
        t.capby = t.nsynced;
    }
    t.nby = t.nalways = 0;
    sw.rebuilds++;
    for (uint32_t i = 0; i < t.nsynced; i++) {
        uint32_t id = t.synced[i];
        vimg *v = t.tex_img[id];
        if (v && t.tex_guest[id] && !v->written && nvn_vk_refresh_quiet(v) && v->watch.on)
            t.by_storage[t.nby++] = (struct sweep_ent){ v->watch.addr, v->watch.addr + v->watch.size, id };
        else
            t.always[t.nalways++] = id;
    }
    qsort(t.by_storage, t.nby, sizeof *t.by_storage, sweep_ent_cmp);
    t.index_gen = gen + 1;
    t.index_count = t.nsynced;
    return true;
}

/**
 * @brief The sweep by the write log: the always-visited textures and those whose watched range a logged write
 * touched. 1 when the log lost writes (the caller sweeps everything); else what refresh_synced returned.
 */
static int sweep_by_log(replay *r, uint64_t *cursor, uint64_t *map_gen)
{
    enum { MAX_LOG = 2048 };
    static uint64_t ranges[MAX_LOG][2];
    uint32_t n = nvn_watch_log_read(cursor, map_gen, ranges, MAX_LOG);
    if (n == UINT32_MAX || !sweep_index()) {
        sw.log_lost++;
        return 1;
    }
    sw.by_log++, log_sweeps_total++;
    for (uint32_t i = 0; i < t.nalways; i++) {
        sw.log_visits++, log_visits_total++;
        int rc = refresh_synced(r, t.always[i]);
        if (rc != RL_OK)
            return rc;
    }
    uint64_t longest = 0;
    for (uint32_t i = 0; i < t.nby; i++)
        if (t.by_storage[i].hi - t.by_storage[i].lo > longest)
            longest = t.by_storage[i].hi - t.by_storage[i].lo;
    for (uint32_t k = 0; k < n; k++) {
        uint64_t lo = ranges[k][0], hi = ranges[k][1];
        /* entries starting below hi; those starting at or after lo - longest can reach lo */
        uint32_t a = 0, b = t.nby;
        while (a < b) {
            uint32_t m = a + (b - a) / 2;
            if (t.by_storage[m].lo < hi)
                a = m + 1;
            else
                b = m;
        }
        for (uint32_t j = a; j-- > 0 && t.by_storage[j].lo + longest > lo;)
            if (t.by_storage[j].hi > lo) {
                sw.log_visits++, log_visits_total++;
                int rc = refresh_synced(r, t.by_storage[j].id);
                if (rc != RL_OK)
                    return rc;
            }
    }
    return RL_OK;
}

/** @brief RELIFT_NVN_DRAW_PHASES: instructions in the registered sync's parts (pending, sweep, alias syncs) and sweeps. */
static struct {
    int on;
    uint64_t ins[3], sweeps, ids, t;
} rsp = { .on = -1 };

static void rsp_mark(uint32_t p)
{
    if (rsp.on <= 0)
        return;
    uint64_t now = nvn_vk_thread_insns();
    rsp.ins[p] += now - rsp.t;
    rsp.t = now;
}

void nvn_texset_phase_report(double draws)
{
    if (rsp.on <= 0 || draws <= 0)
        return;
    static uint64_t v0, s0, a0, m0, r0, bs0, br0, bp0;
    double ns = rsp.sweeps ? (double)rsp.sweeps : 1.0;
    rl_log(RL_LOG_INFO, "nvn",
           "registered sync parts per draw: pending %.0f, sweep %.0f, alias syncs %.0f instructions; %.1f sweeps of %.0f "
           "ids each; per sweep: %.0f visited, %.0f skipped as clean, %.2f marked all, %.0f replaced objects, %.0f with no "
           "quiet refresh; ids newly marked by a slot write %.0f, a registration %.0f, a replaced object %.0f",
           (double)rsp.ins[0] / draws, (double)rsp.ins[1] / draws, (double)rsp.ins[2] / draws, (double)rsp.sweeps,
           rsp.sweeps ? (double)rsp.ids / (double)rsp.sweeps : 0.0, (double)(sd.visited - v0) / ns,
           (double)(sd.skipped - s0) / ns, (double)(sd.all_marks - a0) / ns, (double)(sd.rep_marks - m0) / ns,
           (double)(sd.not_quiet - r0) / ns, (double)(sd.by_slot - bs0) / ns, (double)(sd.by_reg - br0) / ns,
           (double)(sd.by_rep - bp0) / ns);
    if (sw.sweeps)
        rl_log(RL_LOG_INFO, "nvn",
               "registered sweeps since the last report: %llu, of which %llu full, %llu with the generation unmoved, %llu "
               "by the write log (%llu lost it, %llu index rebuilds); %.0f ids held per sweep, of which per sweep %.0f "
               "passed as quiet, %.0f as clean by the dirty marks, %.0f refreshed, %.0f visited by the log",
               (unsigned long long)sw.sweeps, (unsigned long long)sw.full, (unsigned long long)sw.quiet,
               (unsigned long long)sw.by_log, (unsigned long long)sw.log_lost, (unsigned long long)sw.rebuilds,
               (double)sw.ids / (double)sw.sweeps, (double)sw.quiet_skip / (double)sw.sweeps,
               (double)sw.dirty_skip / (double)sw.sweeps, (double)sw.refreshed / (double)sw.sweeps,
               (double)sw.log_visits / (double)sw.sweeps);
    static uint64_t ls0, lb0, li0, lw0, lr0;
    if (ml.sweeps != ls0 || ml.rebuilds != lr0)
        rl_log(RL_LOG_INFO, "nvn",
               "registered sweeps by the marked list: %llu (%.0f ids weighed each), %llu full walks instead, %llu "
               "falling into one partway, %llu rebuilding the list",
               (unsigned long long)(ml.sweeps - ls0),
               ml.sweeps != ls0 ? (double)(ml.weighed - lw0) / (double)(ml.sweeps - ls0) : 0.0,
               (unsigned long long)(ml.fell_back - lb0), (unsigned long long)(ml.fell_into - li0),
               (unsigned long long)(ml.rebuilds - lr0));
    ls0 = ml.sweeps;
    lb0 = ml.fell_back;
    li0 = ml.fell_into;
    lw0 = ml.weighed;
    lr0 = ml.rebuilds;
    memset(&sw, 0, sizeof sw);
    bs0 = sd.by_slot;
    br0 = sd.by_reg;
    bp0 = sd.by_rep;
    if (nvn_tex_snapshot_on() == 2)
        rl_log(RL_LOG_INFO, "nvn", "registration snapshot check: %llu binds by snapshot, %llu of them differ from the live object (%llu "
               "of those by a draw, not the registered sync)",
               (unsigned long long)snap_binds, (unsigned long long)snap_differ, (unsigned long long)snap_differ_draw);
    v0 = sd.visited;
    s0 = sd.skipped;
    a0 = sd.all_marks;
    m0 = sd.rep_marks;
    r0 = sd.not_quiet;
    memset(rsp.ins, 0, sizeof rsp.ins);
    rsp.sweeps = rsp.ids = 0;
}

/** @brief Notes id as one a sweep with nothing changed still visits: its image v has no write watch. False without memory. */
static bool loose_note(const vimg *v, uint32_t id)
{
    if (!v || v->watch.on || v->d.target == NVN_TARGET_BUFFER)
        return true;
    if (t.nloose == t.caploose) {
        uint32_t cap = t.caploose ? 2 * t.caploose : 256;
        uint32_t *p = realloc(t.loose, cap * sizeof *p);
        if (!p)
            return false;
        t.loose = p;
        t.caploose = cap;
    }
    t.loose[t.nloose++] = id;
    return true;
}

/** @brief Registered textures the exact path (nvn_texset_sync_named) refreshed, since the start. */
static uint64_t named_refreshes;

/**
 * @brief nvn_texset_sync_named's refresh: each synced id in named is brought up to date unless it was already this
 * present with no guest write (watch stamp) and no GPU write (write stamp) since. Images aliasing GPU-written ones are
 * synced once per present (first) as the full sweep does.
 */
static int sync_named(replay *r, const uint32_t *named, uint32_t nnamed, bool first)
{
    uint64_t stamp = nvn_watch_stamp(), ws = g.write_stamp, frame = g.presents + 1;
    for (uint32_t i = 0; i < nnamed; i++) {
        uint32_t id = named[i];
        if (id >= t.ntex || !t.is_synced[id])
            continue;
        if (!t.named_at) {
            t.named_at = calloc(t.ntex, sizeof *t.named_at);
            if (!t.named_at)
                return nvn_vk_stop(r, "out of memory");
        }
        struct named_stamp *a = &t.named_at[id];
        if (a->frame == frame && a->watch == stamp && a->written == ws)
            continue;
        int rc = refresh_synced(r, id);
        if (rc != RL_OK)
            return rc;
        named_refreshes++;
        *a = (struct named_stamp){ frame, nvn_watch_stamp(), g.write_stamp };
    }
    if (first) {
        if (!nvn_vk_sync_aliases(r, t.seen_written))
            return NVN_PENDING();
        t.seen_written = g.write_stamp;
    }
    return RL_OK;
}

static int sync_registered_body(replay *r, const uint32_t *named, uint32_t nnamed)
{
    if (__builtin_expect(rsp.on < 0, 0)) {
        const char *v = getenv("RELIFT_NVN_DRAW_PHASES");
        rsp.on = v && *v && strcmp(v, "0") != 0;
    }
    if (rsp.on > 0)
        rsp.t = nvn_vk_thread_insns();
    if (!make_whole())
        return nvn_vk_stop(r, "cannot make the texture set");
    uint32_t ids[256], n;
    while ((n = nvn_tex_pending(true, ids, 256)) != 0)
        for (uint32_t i = 0; i < n; i++)
            if (ids[i] < SAMPLERS) {
                int rc = bind_sampler(r, ids[i]);
                if (rc != RL_OK)
                    return rc;
            }
    bool refresh = t.sync_frame != g.presents + 1;
    t.sync_frame = g.presents + 1;
    while ((n = nvn_tex_pending(false, ids, 256)) != 0)
        for (uint32_t i = 0; i < n; i++) {
            if (sd.dirty && ids[i] < t.ntex) {
                sd.by_reg += !sd.dirty[ids[i]];
                if (!sd.dirty[ids[i]])
                    ml_mark(ids[i]);
                sd.dirty[ids[i]] = 1;
            }
            if (sd.nlate)
                sweep_late_taken(ids[i]);
            uint8_t view[NVN_VIEW_KEPT];
            bool has_view, image;
            uint64_t tex = nvn_tex_registered(ids[i], view, &has_view, &image);
            if (!tex || !pool_live(ids[i], tex)) {
                int rc = stale_slot(r, ids[i]);
                if (rc != RL_OK)
                    return rc;
                continue;
            }
            if (ids[i] >= t.slots.pinned)
                return nvn_vk_stop(r,
                                   "texture id %u is registered, but a program reads texture handles out of memory and the "
                                   "host keeps only the ids below %u in a slot of their own",
                                   ids[i], t.slots.pinned);
            if (t.nsynced == t.capsynced) {
                uint32_t cap = t.capsynced ? 2 * t.capsynced : 1024;
                uint32_t *p = realloc(t.synced, cap * sizeof *p);
                if (!p)
                    return nvn_vk_stop(r, "out of memory");
                t.synced = p;
                t.capsynced = cap;
            }
            bool ok;
            int rc = resident_ok(r, ids[i], tex, view, has_view, &ok);
            if (rc != RL_OK)
                return rc;
            if (!ok)
                continue;
            if (!t.is_synced[ids[i]]) {
                t.is_synced[ids[i]] = true;
                if (ml.ok) {
                    ml.pos[ids[i]] = t.nsynced;
                    ml_event(ids[i]);
                }
                t.synced[t.nsynced++] = ids[i];
                if (t.nsynced >= 1024 && !(t.nsynced & (t.nsynced - 1)))
                    rl_log(RL_LOG_INFO, "nvn", "texture set: %u registered textures kept in their slots", t.nsynced);
            }
            uint32_t kind, dim, slot;
            rc = bind_texture(r, ids[i], &kind, &dim, &slot, false, false);
            if (rc != RL_OK)
                return rc;
            if (t.tex_img[slot])
                t.tex_img[slot]->synced = true;
        }
    rsp_mark(0);
    if (named)
        return sync_named(r, named, nnamed, refresh);
    if (!refresh && t.swept_frame == g.presents + 1)
        return RL_OK;
    uint64_t cursor = t.log_cursor, map_gen = t.log_map_gen;
    rsp.sweeps++;
    sw.sweeps++;
    sw.ids += t.nsynced;
    uint64_t stamp = nvn_watch_stamp();
    bool full = stamp != t.seen_stamp || t.nsynced != t.seen_count;
    uint32_t kept_loose = t.nloose;
    if (full)
        t.nloose = 0;
    uint32_t n_ids = full ? t.nsynced : t.nloose;
    /* RELIFT_NVN_SWEEP_QUIET=1: with no registration, object, image or slot change since the last sweep (the texture
     * set generation), a texture still in its slot whose refresh would do nothing is passed over without the
     * registration, pool and descriptor lookups. */
    uint64_t gen = __atomic_load_n(&nvn_texset_gen, __ATOMIC_RELAXED);
    bool quiet_ok = sweep_quiet_on() && gen == t.sweep_gen;
    sw.full += full;
    sw.quiet += quiet_ok;
    if (full && quiet_ok)
        ml.valid = false;
    if (full && quiet_ok && sweep_log_on()) {
        int lrc = sweep_by_log(r, &cursor, &map_gen);
        if (lrc != 1) {
            if (lrc != RL_OK)
                return lrc;
            goto finish_sweep;
        }
    } else if (full && sweep_log_on()) {
        (void)nvn_watch_log_read(&cursor, &map_gen, NULL, 0);
    }
    /* The dirty marks refine a full sweep; a sweep with nothing changed since the last visits only the unwatched ids.
     * Check mode makes every sweep a full one, to visit what it would have skipped. */
    int dmode = sd.dirty ? sweep_dirty() : 0;
    if (dmode == 2 && !full) {
        full = true;
        t.nloose = 0;
        n_ids = t.nsynced;
    }
    if (!full)
        dmode = 0;
    uint64_t all0 = sd.all_marks;
    if (dmode)
        sweep_mark();
    bool by_list = false, walk_list = false;
    if (full) {
        if (dmode != 1 || quiet_ok || !sweep_list_on() || !ml_make()) {
            ml.valid = false;
        } else if (ml.valid && sd.all_marks == all0 && !ml.mark_over && ml_begin()) {
            by_list = true;
        } else {
            ml.fell_back += ml.valid;
            ml_walk_begin();
            walk_list = true;
        }
    }
    uint64_t diffs0 = sd.diffs;
    if (by_list) {
        t.nloose = kept_loose;
        int rc = sweep_list(r);
        if (rc != RL_OK)
            return rc;
    }
    for (uint32_t i = 0; !by_list && i < n_ids; i++) {
        uint32_t id = full ? t.synced[i] : t.loose[i];
        if (walk_list)
            ml.at = i;
        if (quiet_ok && t.tex_img[id] && t.tex_guest[id] && nvn_vk_refresh_quiet(t.tex_img[id])) {
            sw.quiet_skip++;
            continue;
        }
        if (dmode) {
            bool marked = sd.dirty[id] != 0;
            bool clean = !marked && t.tex_img[id] && t.tex_guest[id] && nvn_vk_refresh_quiet(t.tex_img[id]);
            sd.not_quiet += !marked && !clean;
            if (clean && dmode == 1) {
                sd.skipped++;
                sw.dirty_skip++;
                if (!loose_note(t.tex_img[id], id))
                    return nvn_vk_stop(r, "out of memory");
                if (walk_list)
                    ml_classify(id);
                continue;
            }
            sw.refreshed++;
            vimg *img0 = t.tex_img[id];
            uint64_t g0 = t.tex_guest[id], up0 = nvn_vk_uploads();
            sd.dirty[id] = 0;
            int rc = refresh_synced(r, id);
            if (rc != RL_OK)
                return rc;
            sd.dirty[id] = 0;
            sd.visited++;
            if (!loose_note(t.tex_img[id], id))
                return nvn_vk_stop(r, "out of memory");
            if (walk_list)
                ml_classify(id);
            if (clean) {
                sd.skipped++;
                /* a registration made by a guest thread after this sync took the pending ids is taken by the next
                 * sync, before any later draw: not a miss of the dirty marks */
                bool late = t.tex_guest[id] != g0 && nvn_tex_is_pending(id);
                if (late) {
                    sd.late_seen++;
                    if (sd.nlate < 256)
                        sd.late[sd.nlate++] = id;
                    else
                        sd.late_over++;
                }
                if (!late && (t.tex_img[id] != img0 || t.tex_guest[id] != g0 || nvn_vk_uploads() != up0)) {
                    sd.diffs++;
                    if (sd.diffs <= 50)
                        rl_log(RL_LOG_WARN, "nvn",
                               "sweep check: id %u skipped as clean, but its visit changed it (texture 0x%llx -> 0x%llx, "
                               "image %s, %llu uploads) at present %llu",
                               id, (unsigned long long)g0, (unsigned long long)t.tex_guest[id],
                               t.tex_img[id] != img0 ? "changed" : "same",
                               (unsigned long long)(nvn_vk_uploads() - up0), (unsigned long long)g.presents);
                }
            }
            continue;
        }
        sw.refreshed++;
        int rc = refresh_synced(r, id);
        if (rc != RL_OK)
            return rc;
        if (full && !loose_note(t.tex_img[id], id))
            return nvn_vk_stop(r, "out of memory");
    }
    if (walk_list)
        ml_walk_end();
    rsp.ids += n_ids;
    rsp_mark(1);
    if (dmode == 2 && sd.late_seen && !(g.presents % 300))
        rl_log(RL_LOG_INFO, "nvn",
               "sweep check: %llu late registrations seen so far, %llu bound by a draw before a sync took them, %llu "
               "not followed (list full)",
               (unsigned long long)sd.late_seen, (unsigned long long)sd.late_binds, (unsigned long long)sd.late_over);
    if (dmode == 2 && sd.diffs != diffs0)
        rl_log(RL_LOG_WARN, "nvn", "sweep check: %llu skipped ids differed at present %llu",
               (unsigned long long)(sd.diffs - diffs0), (unsigned long long)g.presents);
finish_sweep:
    if (!nvn_vk_sync_aliases(r, t.seen_written))
        return NVN_PENDING();
    t.log_cursor = cursor;
    t.log_map_gen = map_gen;
    t.seen_stamp = stamp;
    t.seen_count = t.nsynced;
    t.sweep_gen = gen;
    t.swept_frame = g.presents + 1;
    t.seen_written = g.write_stamp;
    rsp_mark(2);
    return RL_OK;
}

int nvn_texset_sync_registered(replay *r)
{
    if (__builtin_expect(t_log != NULL, 0))
        return log_fail(r, "a texture bind a range's log cannot take");
    if (__builtin_expect(group_on, 0))
        return nvn_vk_stop(r, "the replay thread bound a texture while a group of ranges was being prepared");
    /* The slots this rewrites are read only by work recorded before it: the binds are not uses (the programs that read
     * handles from memory are, once they are recorded: bindless_busy until the next draw is in its batch). */
    t.syncing = true;
    int rc = sync_registered_body(r, NULL, 0);
    t.syncing = false;
    ml.sweeping = ml.walking = false;
    if (rc != RL_OK)
        ml.valid = false;
    if (rc == RL_OK)
        t.bindless_busy = true;
    return rc;
}

int nvn_texset_sync_named(replay *r, const uint32_t *ids, uint32_t n)
{
    if (__builtin_expect(t_log != NULL, 0))
        return log_fail(r, "a texture bind a range's log cannot take");
    if (__builtin_expect(group_on, 0))
        return nvn_vk_stop(r, "the replay thread bound a texture while a group of ranges was being prepared");
    t.syncing = true;
    int rc = sync_registered_body(r, ids, n);
    t.syncing = false;
    ml.sweeping = ml.walking = false;
    if (rc != RL_OK)
        ml.valid = false;
    if (rc == RL_OK)
        t.bindless_busy = true;
    return rc;
}

uint64_t nvn_texset_named_refreshes(void)
{
    return named_refreshes;
}

/** @brief Handle-source counts for RELIFT_NVN_KIND_STATS (nvn_texset_words_stats). */
static uint64_t words_calls, words_indexed, words_read, words_bound;

void nvn_texset_words_stats(uint64_t out[4])
{
    out[0] = words_calls;
    out[1] = words_indexed;
    out[2] = words_read;
    out[3] = words_bound;
    words_calls = words_indexed = words_read = words_bound = 0;
}

uint64_t nvn_texset_gen = 1;

void nvn_texset_touch(void) { __atomic_add_fetch(&nvn_texset_gen, 1, __ATOMIC_RELAXED); }

uint64_t nvn_valid_gen = 1;
uint64_t nvn_valid_causes[8];

static int gen_cuts = -1, gen_cuts_forced = -1;

bool nvn_gen_cuts_on(void)
{
    static int8_t is_ab = -1;
    if (gen_cuts_forced >= 0)
        return gen_cuts_forced;
    return nvn_texset_narrow_on() && nvn_flag_on("RELIFT_NVN_GEN_CUTS", &gen_cuts, &is_ab);
}

void nvn_gen_cuts_set(int on) { gen_cuts_forced = on; }

uint64_t nvn_valid_key(void)
{
    uint64_t v = __atomic_load_n(&nvn_valid_gen, __ATOMIC_ACQUIRE) * 0x9E3779B97F4A7C15ull;
    /* the two arms' keys differ, so a check kept under one arm is not taken under the other */
    return nvn_gen_cuts_on() ? v ^ (nvn_pool_cuts() * 0xC2B2AE3D27D4EB4Full + 1) : v ^ nvn_pool_generation();
}

static uint64_t texset_rare_gen = 1;
uint64_t nvn_texset_texobj_gen = 1;

void nvn_texset_touch_rare(void) { __atomic_add_fetch(&texset_rare_gen, 1, __ATOMIC_RELEASE); }

uint64_t nvn_texset_rare_key(void)
{
    uint64_t v = __atomic_load_n(&texset_rare_gen, __ATOMIC_ACQUIRE) * 0x9E3779B97F4A7C15ull;
    return nvn_gen_cuts_on() ? v ^ (nvn_pool_cuts() * 0xC2B2AE3D27D4EB4Full + 1) : v ^ nvn_pool_generation();
}

void nvn_valid_touch_object(bool texture)
{
    if (texture)
        __atomic_add_fetch(&nvn_texset_texobj_gen, 1, __ATOMIC_RELEASE);
    else
        nvn_texset_touch_rare();
    nvn_valid_touch_by(2);
}

void nvn_valid_touch_by(uint32_t cause)
{
    if (cause != 0 && cause != 2)
        nvn_texset_touch_rare();
    /* registrations (0) are marked through the pending list, replaced objects (2) by nvn_texset_note_replaced */
    if (cause != 0 && cause != 2)
        __atomic_add_fetch(&sd.all_gen, 1, __ATOMIC_RELEASE);
    nvn_valid_causes[cause & 7]++;
    nvn_valid_touch();
}

void nvn_valid_touch(void)
{
    __atomic_add_fetch(&nvn_valid_gen, 1, __ATOMIC_RELAXED);
    nvn_texset_touch();
}

/**
 * @brief RELIFT_NVN_WORDS_MEMO=1: what a handle source bound last, by its caller's key. Valid while the words read are
 * the same and nvn_texset_gen is: that counter moves with every texture or sampler registration, every object made or
 * freed (textures, samplers, pools), every host image freed, and every texture set slot or sampler written, which is
 * everything the binds read besides the words. A hit redoes only what each draw owes per texture: the alias sync, the
 * read mark, the refresh from guest storage, the slot's use by this batch, and the image's barrier use.
 */
#define WORDS_MEMO_SLOTS 256u
#define WORDS_MEMO_WORDS 64u
typedef struct words_memo {
    uint64_t key, gen;
    uint32_t offset, size, nwords, nbound;
    bool indexed;
    uint32_t words[WORDS_MEMO_WORDS];
    struct {
        vimg *v;
        uint32_t sl;
    } bound[WORDS_MEMO_WORDS];
} words_memo;

static bool words_memo_on(void)
{
    static int on = -1;
    static int8_t is_ab = -1;
    return nvn_flag("RELIFT_NVN_WORDS_MEMO", &on, &is_ab);
}

static int bind_words(replay *r, const uint8_t *bytes, uint32_t size, uint32_t offset, bool indexed, words_memo *wm);

int nvn_texset_bind_words_keyed(replay *r, uint64_t key, const uint8_t *bytes, uint32_t size, uint32_t offset,
                                bool indexed)
{
    if (__builtin_expect(t_log != NULL, 0))
        return log_fail(r, "a texture bind a range's log cannot take");
    if (__builtin_expect(group_on, 0))
        return nvn_vk_stop(r, "the replay thread bound a texture while a group of ranges was being prepared");
    static _Thread_local words_memo *memo;
    if (!words_memo_on() || t.syncing || !(memo || (memo = calloc(WORDS_MEMO_SLOTS, sizeof *memo))))
        return bind_words(r, bytes, size, offset, indexed, NULL);
    uint32_t nw = offset <= size ? (size - offset) / 4 : 0;
    if (!indexed && nw)
        nw = 1;
    if (nw > WORDS_MEMO_WORDS)
        return bind_words(r, bytes, size, offset, indexed, NULL);
    words_memo *wm = &memo[(key * 0x9E3779B97F4A7C15ull) >> 56];
    uint64_t gen = __atomic_load_n(&nvn_texset_gen, __ATOMIC_RELAXED);
    if (wm->key == key && wm->gen == gen && wm->offset == offset && wm->size == size && wm->indexed == indexed &&
        wm->nwords == nw && !memcmp(wm->words, bytes + offset, 4u * nw)) {
        words_calls++;
        words_indexed += indexed;
        for (uint32_t i = 0; i < wm->nbound; i++) {
            vimg *v = wm->bound[i].v;
            uint32_t sl = wm->bound[i].sl;
            if (!nvn_vk_image_sync(r, v))
                return NVN_PENDING();
            nvn_vk_reading(v);
            if (!nvn_vk_refresh(r, v))
                return nvn_vk_stop(r, "cannot refill a texture from its storage");
            slot_busy(sl);
            nvn_vk_dispatch_image(v, t.tex_level[sl], false, t.tex_layer[sl], t.tex_layers[sl], false);
        }
        if (__atomic_load_n(&nvn_texset_gen, __ATOMIC_RELAXED) == gen)
            return RL_OK;
        wm->key = 0;
        return RL_OK;
    }
    wm->key = 0;
    wm->nbound = 0;
    int rc = bind_words(r, bytes, size, offset, indexed, wm);
    if (rc == RL_OK && wm->nbound != UINT32_MAX && __atomic_load_n(&nvn_texset_gen, __ATOMIC_RELAXED) == gen) {
        wm->key = key;
        wm->gen = gen;
        wm->offset = offset;
        wm->size = size;
        wm->indexed = indexed;
        wm->nwords = nw;
        memcpy(wm->words, bytes + offset, 4u * nw);
    }
    return rc;
}

int nvn_texset_bind_words(replay *r, const uint8_t *bytes, uint32_t size, uint32_t offset, bool indexed)
{
    return bind_words(r, bytes, size, offset, indexed, NULL);
}

static int bind_words(replay *r, const uint8_t *bytes, uint32_t size, uint32_t offset, bool indexed, words_memo *wm)
{
    if (!make_whole())
        return nvn_vk_stop(r, "cannot make the texture set");
    words_calls++;
    words_indexed += indexed;
    for (uint32_t o = offset; o <= size && size - o >= 4; o += 4) {
        uint32_t handle;
        memcpy(&handle, bytes + o, 4);
        uint32_t id = handle & 0xfffffu;
        uint8_t view[NVN_VIEW_KEPT];
        bool has_view, image;
        uint64_t vg = id_gens(), tex = 0;
        bool cached = id < t.slots.pinned && id_cached(id, vg, &tex, view, &has_view, &image, true);
        if (!cached)
            tex = id < t.slots.pinned ? nvn_tex_registered(id, view, &has_view, &image) : 0;
        words_read++;
        words_bound += tex != 0;
        if (tex) {
            int rc = RL_OK;
            bool ok = true;
            if (!cached) {
                ok = pool_live(id, tex);
                if (!ok)
                    rc = stale_slot(r, id);
                else
                    rc = resident_ok(r, id, tex, view, has_view, &ok);
                if (rc == RL_OK && ok)
                    id_note(id, vg, tex, view, has_view, image, true);
            }
            uint32_t kind, dim, slot;
            if (rc == RL_OK && ok)
                rc = bind_texture(r, handle, &kind, &dim, &slot, true, false);
            if (rc != RL_OK)
                return rc;
            if (wm && wm->nbound != UINT32_MAX) {
                if (ok && !image && slot != UINT32_MAX && wm->nbound < WORDS_MEMO_WORDS && t.tex_img[slot]) {
                    wm->bound[wm->nbound].v = t.tex_img[slot];
                    wm->bound[wm->nbound++].sl = slot;
                } else {
                    wm->nbound = UINT32_MAX;
                }
            }
        }
        if (!indexed)
            break;
    }
    return RL_OK;
}

uint32_t nvn_texset_pinned(void) { return t.ok ? t.slots.pinned : 0; }

bool nvn_texset_declares_image(uint32_t binding)
{
    if (!make() || binding < IMAGE_BINDING(0, 0))
        return true;
    uint32_t k = (binding - IMAGE_BINDING(0, 0)) / 8, d = (binding - IMAGE_BINDING(0, 0)) % 8;
    return k < IMAGE_KINDS && d < IMAGE_DIMS && (t.img_used >> (k * IMAGE_DIMS + d) & 1);
}

uint32_t nvn_texset_images(void) { return make() ? t.nimg : 0; }

int nvn_texset_sampler(replay *r, uint32_t id)
{
    if (__builtin_expect(t_log != NULL, 0))
        return log_fail(r, "a texture bind a range's log cannot take");
    if (__builtin_expect(group_on, 0))
        return nvn_vk_stop(r, "the replay thread bound a texture while a group of ranges was being prepared");
    if (!make_whole())
        return nvn_vk_stop(r, "cannot make the texture set");
    return bind_sampler(r, id);
}

int nvn_texset_image(replay *r, uint32_t handle, uint32_t *slot, uint32_t *kind, uint32_t *dim)
{
    if (__builtin_expect(t_log != NULL, 0))
        return log_fail(r, "a texture bind a range's log cannot take");
    if (__builtin_expect(group_on, 0))
        return nvn_vk_stop(r, "the replay thread bound a texture while a group of ranges was being prepared");
    uint32_t ts;
    int rc = bind_texture(r, handle, kind, dim, &ts, true, true);
    if (rc != RL_OK)
        return rc;
    uint32_t id = handle & 0xfffffu;
    t.stores[ts] = true;
    vimg *v = t.tex_img[ts];
    vimg *storage = v;
    if (v->aspect == VK_IMAGE_ASPECT_DEPTH_BIT) {
        storage = nvn_untile_depth_storage(r, v);
        if (!storage)
            return nvn_vk_stop(r, "image id %u has format %u, which has no storage twin on this host", id, v->d.format);
    }
    if (!t.img_done[ts]) {
        if (t.last_was >= nvn_vk_flush_epoch() &&
            !slot_settle_since_at(r, t.last_was, "nvn_texset.c: storage image slot rewritten"))
            return nvn_vk_stop(r, "the host device failed a submit");
        rc = bind_image(r, id, ts, storage, t.tex_level[ts], t.tex_target[ts], t.tex_layer[ts], t.tex_layers[ts]);
        if (rc != RL_OK)
            return rc;
        t.img_done[ts] = true;
    }
    if (v != storage && !nvn_untile_depth_prepare(r, v))
        return nvn_vk_stop(r, "cannot stage the depth storage binding for image id %u", id);
    *slot = ts;
    return RL_OK;
}

uint32_t nvn_texset_format(uint32_t slot)
{
    return make_whole() && slot < t.ntex && t.tex_img[slot] ? t.tex_img[slot]->d.format : 0;
}

uint32_t nvn_texset_surface_kind(uint32_t slot, uint32_t kind)
{
    if (!make_whole() || slot >= t.ntex || t.img_surface[slot] == NVN_SURFACE_DIRECT)
        return kind;
    return t.img_surface[slot] == NVN_SURFACE_RGB9E5 ? NVN_SURFACE_KIND_RGB9E5 : UINT32_MAX;
}

#ifdef NVN_SPEC_CHECK
uint64_t nvn_spec_texsets(void)
{
    uint64_t h = 0;
    SNAP(t);
    SNAP(fine_n);
    SNAP(nvn_texset_bind_set_calls);
    SNAP(nvn_texset_bind_set_hits);
    SNAP(nvn_texset_texobj_gen);
    SNAP_ARRAY(t.tex_img, t.ntex);
    SNAP_ARRAY(t.tex_epoch, t.ntex);
    SNAP_ARRAY(t.bound, t.ntex);
    SNAP_ARRAY(t.slot_seq, t.ntex);
    SNAP_ARRAY(t.slot_ser, t.ntex);
    SNAP_ARRAY(main_memo, FINE_SLOTS);
    return h;
}
#endif
