#define NVN_COMMIT_LAND
#include "nvn_memory.h"
#include <relift/finish.h>
/**
 * @file nvn_mirror.c
 * @brief Memory pools as device buffers the layer keeps equal to guest memory, for hosts that cannot import guest
 * pages (no VK_EXT_external_memory_host: MoltenVK, many Android drivers, a capture layer that hides the extension).
 *
 * A mirror is a buffer with a device address over device memory, of its pool's size; its address is the pool's GPU
 * address, as an import's is. The two directions are kept exact against the console's memory model:
 *
 * - Guest to device: the pool's pages are tracked (nvn_watch.h). Before any GPU work that can read them is recorded,
 *   the pages written since the last copy are copied into the device buffer by commands in the batch being recorded,
 *   so the order of the game's writes and its commands is the order the device sees. Only dirty pages move. The
 *   pages are tracked by the write marks lifted code and the runtime set (nvn_track_add_marks), not by write faults,
 *   so no page is write protected and no store faults: the marks are taken at each take (nvn_mirror_take: a queue
 *   submit or a CPU event signal, on the guest's thread, where the console's driver sees the work), which dirties the
 *   pages written since the last one, and the syncs of the replay that follows upload those. A write the guest makes
 *   after the take is not synchronized with the work submitted before it, and reaches the device at the next take, as
 *   either order is one the console can give; a write of the layer's own (nvn_wrote) dirties its pages at once. Pages
 *   within reach of a guest stack, whose stores set no marks, keep fault tracking; RELIFT_NVN_MIRROR_FAULTS=1 tracks
 *   every mirror by faults, for measuring.
 * - Device to guest: a command that can write a pool (a compute dispatch or a draw with storage buffers, an image to
 *   buffer copy) notes the bytes it can reach. The layer completes every batch before its submit returns, so when a
 *   batch completes, those bytes are copied back, and only the pages that differ, before the game can observe them.
 *
 * Shaders reach pools through the storage buffer ranges the game binds, which are noted exactly. A program whose
 * translation stores through addresses it builds from other data (NVN_IFACE_GLOBAL_STORE) can write anywhere. Its
 * translation for this host marks the 4 KiB page of each such store in the written-page bitmap (the translator's
 * PUSH_WRITTEN_PAGES): when its batch completes, the mirror pages whose bit is set are noted as written and copied
 * back by the readback batches that follow, before the game runs on. Until the bitmap is back such a batch may write
 * any mirror page; after it, only the marked pages: a CPU read of the layer's that made the batch complete and touches
 * none of them lets their readback run on as a batch of its own, which a read of those pages, the next upload and the
 * submit's return wait for (nvn_vk_reading_guest, nvn_vk_land_mirrors). A run that may mirror pools says so in
 * device.json (guestMemoryMirrored, nvn_pools_may_mirror), so the tables made for it mark pages. Where the translation
 * still does not mark pages (a table made for a run that mirrors nothing, a host without buffer device addresses),
 * every mirror is noted as written for its batch and the pages that differ are copied back.
 *
 * A readback never copies the device's bytes over a guest CPU write the device did not see. When the readback is
 * recorded, each piece of it (a 4 KiB unit of the mirror, or less) gets a base: the bytes the mirror held before the
 * batch's work, as far as the guest knows them. A piece whose pages the CPU has not written since they were last
 * uploaded (clean in the tracker) has the guest's bytes at the record as its base; one the CPU wrote after its upload
 * (dirty) has the host copy of the mirror unit (the shadow, kept equal to the device by uploads and readbacks once it
 * exists). A unit gets its shadow when it is first written: the tracker's fault hook copies an armed page's bytes
 * (the ones last uploaded) into the shadow before it dirties the page and lets the write land (nvn_track_shadow), and
 * an upload after a CPU write or a readback that lands on a clean unit makes it too. A mirror tracked by marks has no
 * fault before a write, so each of its uploads makes the shadow of every unit it sends, and a fresh upload that passes
 * a zero unit over gives it a shadow of zeros (the device's cleared bytes). The shadow is address space of
 * the mirror's size reserved when the mirror is made, so the hook, which runs in a signal handler, allocates nothing;
 * the kernel backs a host page of it when it is first touched, so host memory goes to just the units the CPU or a
 * readback wrote. When the batch completes, a piece whose guest bytes equal its base takes the device's bytes; one
 * the guest changed since is merged byte by byte: a byte the guest changed keeps the guest's value, every other byte
 * takes the device's (a byte both changed keeps the guest's and is counted).
 *
 * Every dirty unit of a mirror the tracker covers has a shadow, so a piece with no base is only one of a dirty page
 * the tracker dirtied without a fault or a release (a map change under the pool, a write of the layer's own that a
 * guest write raced, or no room for the bases): it keeps the guest's bytes whole and is counted and logged, and the
 * count stays 0 otherwise. A new mirror's pages are dirty with no shadow until its first upload, so every command
 * that writes a mirror on the device is recorded after a sync (nvn_mirror_sync: a draw's or dispatch's stage, a
 * texture write-back, a texture copy into a pool); a copy recorded before it wrote over bytes never uploaded, and the
 * readback dropped it whole. Two cases remain where the merge cannot know the guest's intent: a CPU store of a byte's
 * old value where the device changed it (taken as no write), and a CPU store racing the merge's own store to the same
 * byte. Both are CPU writes unsynchronized with the GPU work that writes the same bytes, whose result depends on the
 * order the two land in on the console too, so either outcome is one the console can give: they are not errors of
 * the mirror.
 *
 * On demand (the default on Linux and Android, RELIFT_NVN_MIRROR_ON_DEMAND=0 turns it off; fixed when the first mirror
 * is made): the readback is
 * recorded the same way, into banks of host-visible staging, but a completed piece does not land. It is registered as
 * pending on its unit (its bank bytes, its base, its kind) and its page is made no access, so the first CPU access to
 * it, by guest code or by the layer, faults; the tracker's fault hook moves the page aside, lands the pieces with the
 * merge above, and moves it back (nvn_watch.h, nvn_track_pend_*). A page the GPU writes and then reads again with no
 * CPU access never lands: the mirror holds the newest bytes. A piece recorded over a unit still pending is chained to
 * it, and if the older one is still pending when the newer batch completes, it is dropped. The tracker's own
 * protection changes (arms, watch starts and releases, the layer's writes) land a pending page first, and so do
 * uploads (a dirty page lands at its collect), staging reuse and a mirror's free. RELIFT_NVN_MEM_CHECK counts the
 * breaks of these rules (nvn_mirror_check).
 *
 * In both modes a change of the guest map or of the host protection (rl_vm_change_hook, through the tracker's
 * nvn_track_change_hook) can come while a readback is recorded and its batch has not completed or landed, from a
 * guest thread beside the replay. Over a host page the change takes away whole (an unmap, a mapping over it) the
 * pieces are dropped, counted with the dropped bytes: the guest can no longer read them. Over any other piece the
 * change waits for the batch and lands the readback first (readback_change), so the bytes the console's GPU wrote
 * there persist through a permission change, an alias's copy or a kernel access, as they do on the console.
 */
#include "nvn_vk.h"
#include "nvn_mirror_index.h"
#include "vkdev.h"

#include "hos.h"
#include "nvn_watch.h"
#include "crash.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(_WIN32)
#include <windows.h>
/* The protection bit rl_vm_host_prot reports on Windows (runtime/core/vm.c's own POSIX-valued names). */
#define PROT_READ 1
#else
#include <sys/mman.h>
#endif
#ifndef MAP_NORESERVE
#define MAP_NORESERVE 0
#endif

/** @brief Largest copy recorded into one staging slice, and the size of a staging chunk. */
#define SLICE (32ull << 20)
/**
 * @brief Staging chunks kept between batches. Each chunk is write-combined host memory whose allocation and release
 * change page attributes in the kernel (milliseconds each), so chunks are reused, not made again for every batch; a
 * batch's uploads are bounded to SLICE before it is submitted, so it rarely needs more than two.
 */
#define KEEP_CHUNKS 4
/** @brief Bytes of the readback buffer. */
#define READBACK (128ull << 20)
#define PAGE 4096u
/** @brief Bits of the written-page bitmap: the translator's WRITTEN_PAGE_BITS. */
#define WRITTEN_PAGE_BITS (1u << 20)
/** @brief On demand (the file comment): bytes of a readback bank, and the most banks made. */
#define BANK (32ull << 20)
#define BANKS 8u

/**
 * @brief On demand: a unit's pending piece, valid while the unit's pending byte (sh.pend) is set: its bank and offset
 * there (GPU bytes in the bank's staging, base in its base at the same offset), where it lies in the unit, and its
 * base kind. chained: a newer readback recorded over it (covering it, on a clean page) wants the unit's bytes after
 * this piece lands as its base, at next_rb of bank next_bank for its range [next_in, next_in + next_len).
 */
typedef struct pinfo {
    uint32_t rb, next_rb;
    uint16_t in, len, next_in, next_len;
    uint8_t bank, kind, next_bank;
    bool chained, refresh_shadow;
} pinfo;

typedef struct pending_unit {
    pinfo last, *earlier;
    uint32_t count, capacity;
} pending_unit;

enum { RESIDENCY_BLOCK = 64 * 1024, RESIDENCY_ARENA = 16 };

typedef struct mirror_transfer {
    staging stage;
    VkCommandPool pool;
    VkFence fence;
} mirror_transfer;

typedef struct mirror_residency {
    rlvk_retired retired;
    mirror_transfer pending;
    VkBuffer buffer;
    VkDeviceSize stride, allocation;
    uint32_t count, type, bound;
    VkDeviceMemory *arenas;
    uint8_t *loaded;
    bool unusable, late;
} mirror_residency;

static uint32_t resident_buffers;

typedef struct mirror {
    uint64_t guest, size, gpu;
    VkBuffer buf;
    VkDeviceMemory mem;
    mirror_residency *residency;
    /** @brief CPU_UNCACHED pool: a successful guest wait makes its pending bytes visible. */
    bool uncached;
    /** @brief Whether the device bytes were set to zero, which pages never written by the guest rely on. */
    bool cleared;
    /** @brief Its pages are tracked by write marks (nvn_mirror_marks), not by faults. */
    bool marks;
    /**
     * @brief The shadow (the file comment): per PAGE unit of the mirror, a host copy of the unit's device bytes once
     * its state is NVN_SHADOW_HELD, in address space of the mirror's size reserved at its make (the tracker's fault
     * hook copies into it, so nothing is allocated there); and per unit the upload number (mi.up_seq) of its last
     * write by an upload. shadowed: the tracker's hook has it.
     */
    nvn_track_shadow sh;
    uint64_t *shadow_ver;
    bool shadowed;
    /** @brief On demand: per unit, its pending piece (sh.pend says which are). */
    pending_unit *pi;
} mirror;

/**
 * @brief What a readback piece's base is: the guest's bytes at the record, the shadow's, none, or none kept for a
 * clean piece. On demand also: chained over an older pending piece (its base is written when that one lands), and
 * whole (the older one was superseded while the page was no access: the device's bytes land as they are). Dropped:
 * a change of the map took its host page away before it landed (readback_change); it lands nowhere.
 */
enum { BASE_GUEST, BASE_SHADOW, BASE_NONE, BASE_CLEAN, BASE_CHAINED, BASE_WHOLE, BASE_DROP };

/**
 * @brief On demand: a readback bank. Its staging gets the readback copies, base the bases at the same offsets
 * (address space reserved, backed on first touch); used is the end of the space handed out since its last reset,
 * live its pieces still pending (the landing, in the fault hook, takes them off).
 */
typedef struct bank {
    staging rb;
    /* Published pages may land in a signal handler long after device loss.
     * Each occupied slice has an immutable CPU twin until its claim clears. */
    uint8_t *landed;
    uint8_t *base;
    uint64_t used, live;
} bank;

typedef struct upload_chunk {
    staging s;
    uint64_t used;
    uint32_t owner;
} upload_chunk;

/** @brief A byte range of a mirror the device may have written; all when noted by nvn_mirror_written_all. */
typedef struct span {
    mirror *m;
    uint64_t off, len;
    bool all;
    /** @brief What noted it (NVN_MW_*). */
    uint8_t cause;
} span;

/** @brief One copy of a readback buffer fill: the span's bytes at rb. */
typedef struct segment {
    mirror *m;
    uint64_t off, len, rb;
} segment;

static struct {
    pthread_mutex_t lock;
    mirror **v;
    uint32_t n, cap;
    /** @brief Rebuilt lazily under lock; any change to v invalidates the saved indices. */
    nvn_mirror_range *ranges;
    uint32_t range_cap;
    bool indexed;
    uint64_t epoch, map_gen;
    upload_chunk *chunks;
    uint32_t nchunks, capchunks;
    span *pending;
    uint32_t npending, cappending;
    uint32_t cursor;
    uint64_t cursor_off;
    staging rb;
    /* A batch can scatter many small feedback counters. Splitting them forces the submitter to
     * wait for each readback instead of handing the whole batch to the landing thread. */
    segment *seg;
    uint32_t nseg, capseg;
    /** @brief Older of two in-flight readbacks: prefixes of seg and kind in the same append-only bank. */
    struct {
        uint64_t gen, stamp, up;
        uint32_t nseg, nkind;
        VkFence fence;
    } older;
    uint64_t stat_up, stat_down, stat_syncs;
    /** @brief A mirror is tracked by write marks: its pages are found written at the takes (nvn_mirror_take). */
    bool marks;
    /** @brief Takes made, and the pages they found written in tracked memory (nvn_track_mark_stats). */
    uint64_t stat_takes;
    /**
     * @brief The written-page bitmap. Programs mark it in device memory (pages_dev, at pages_gpu), all zero between
     * batches; a batch that ran marking programs copies it into the host-visible pages_buf (mapped at pages_map) and
     * clears it. Marking straight into host memory made every marked store a round trip over the bus: Ocarina's
     * opening ran its video compute at up to 50 ms a dispatch.
     */
    VkBuffer pages_buf, pages_dev;
    VkDeviceMemory pages_mem, pages_dev_mem;
    uint32_t *pages_map;
    uint64_t pages_gpu;
    /** @brief pages_dev was made and is not cleared yet: the next sync records its clear. */
    bool pages_fresh;
    /** @brief The batch being recorded runs a program that marks pages, and so the batch that waits to be read. */
    bool marked, marked_sent;
    uint64_t stat_marked_pages, stat_read;
    /** @brief Staging chunks made so far (each a host allocation of write-combined memory). */
    uint64_t stat_chunks;
    /**
     * @brief The fallback for stores through built addresses without page marks (nvn_mirror_written_all): the batch
     * being recorded took it, and the calls, the batches that took it and the bytes their readbacks copied so far.
     */
    bool all_now;
    uint64_t stat_all_calls, stat_all_batches, stat_all_read;
    /**
     * @brief The bases of the recorded readback's pieces (see the file comment): base holds their bytes at the
     * readback buffer's offsets (READBACK bytes, made with it), kind one BASE_* per piece in the order the segments
     * are walked. rec_stamp is the tracker's write stamp and rec_up the upload number when the readback was recorded.
     */
    uint8_t *base;
    uint8_t *kind;
    uint32_t nkind, capkind;
    uint64_t rec_stamp, rec_up, up_seq;
    /**
     * @brief Readback pieces the guest also wrote: merged byte by byte, the bytes both changed (the guest's kept), and
     * pieces kept whole (no base).
     */
    uint64_t stat_merged, stat_both, stat_kept;
    /** @brief Called as a readback lands, before any byte is copied (NULL: none), for tests. */
    void (*apply_hook)(void);
    /** @brief Why the last sync failed, for the stop report. */
    char fail[700];
    /**
     * @brief On demand (RELIFT_NVN_MIRROR_ON_DEMAND, fixed when the first mirror is made): the banks (nbank made), and
     * the bank the recorded readback copies into (rec_bank, -1 for none).
     */
    bool ondemand;
    bank banks[BANKS];
    uint32_t nbank;
    int rec_bank;
    /** @brief The counts of nvn_mirror_check (atomics: the landing adds to them in the fault hook). */
    nvn_mirror_check chk;
    /**
     * @brief On demand: pieces kept whole without a base as they landed in the fault hook, which cannot log, and the
     * guest address of the first; od_counted of them are counted as violations so far (nvn_mirror_check_take).
     */
    uint64_t od_dropped, od_dropped_at, od_counted;
    /** @brief The write stamp when the last sync began collecting (a page dirty since before it was missed). */
    uint64_t sync_stamp;
    /**
     * @brief The recorded readback has segments that have not landed (rec_live), and the fence of the batch that
     * carries it once that batch is submitted (rec_fence, NULL before; nvn_mirror_readback_sent): what a
     * change of the map that comes meanwhile waits for (readback_change).
     */
    uint32_t rec_live;
    VkFence rec_fence;
    /**
     * @brief Readbacks with segments recorded so far (rec_gen), the number of the one recorded last (live_gen) and of
     * the last one landed or dropped (landed_gen): the landing thread (nvn_vk.c, land) names the one it lands by it.
     */
    uint64_t rec_gen, live_gen, landed_gen;
    /**
     * @brief The bitmap chain (nvn_vk.c, land): the readback owe_from landed a page bitmap whose marked pages are
     * queued and not yet landed; owe_seq is the batch that carried the bitmap, owe_gen the readback that recorded
     * the last of them (0 until recorded), owed[] the guest ranges still unrecorded. settled_gen: every readback up
     * to it has landed with the pages its bitmap marked. rec_seq: the batch carrying the recorded readback
     * (rec_seq_next until it is sent).
     */
    uint64_t owe_from, owe_gen, owe_seq, settled_gen, rec_seq, rec_seq_next;
    struct {
        uint64_t lo, hi;
    } *owed;
    uint32_t nowed, capowed;
    /* Unresolved direct-only predictions. These belong to the active landing, not
     * to the replay slot (which can be retired independently). A redirect becomes
     * the first, still-unrecorded bitmap step of the normal readback chain. */
    nvn_store_input inputs[4 * NVN_SLOTS];
    uint32_t ninputs;
    uint64_t input_seq;
    bool owe_bitmap;
    /** @brief The readback numbered live_gen went with a batch (nvn_mirror_readback_sent) and has not landed. */
    bool gen_sent;

    /** @brief Units of the bitmap chain the guest wrote before their bitmap landed, with no shadow (no merge base). */
    uint64_t stat_owe_nobase;
    /** @brief The guest range the recorded readback's segments span, set before rec_live: a lock-free look. */
    uint64_t rec_lo, rec_hi;
    /**
     * @brief RELIFT_NVN_MEM_CHECK: 0 off, 1 on, 2 stop; the first violation's text, and the test forcing
     * (NVN_CHECK_FORCE_*).
     */
    int check;
    char check_first[600];
    uint32_t force;
    /** @brief The split of the stats line by cause (nvn_mirror_why). */
    nvn_mirror_why why;
} mi;

_Static_assert(NVN_MIRROR_CAUSES == NVN_LAND_CAUSES, "a landing cause without its count");

/** @brief RELIFT_NVN_MIRROR_ON_DEMAND as read (-1: not yet). */
static int ondemand_env = -1;

void nvn_mirror_on_demand_force(int on) { ondemand_env = on; }

static pthread_once_t at_invalidate_once = PTHREAD_ONCE_INIT;
static bool at_invalidate;

static void read_at_invalidate(void)
{
    const char *e = getenv("RELIFT_NVN_LAND_AT_INVALIDATE");
    at_invalidate = e && *e == '1';
}

bool nvn_mirror_land_at_invalidate(void)
{
    pthread_once(&at_invalidate_once, read_at_invalidate);
    return at_invalidate;
}

/** @brief Whether the setting is on; off (logged) on hosts that cannot land a page aside (no mremap). */
static bool ondemand_wanted(void)
{
    if (ondemand_env < 0) {
        const char *e = getenv("RELIFT_NVN_MIRROR_ON_DEMAND");
#if defined(__linux__)
        ondemand_env = !e || *e != '0' || nvn_mirror_land_at_invalidate();
#else
        ondemand_env = (e && *e == '1') || nvn_mirror_land_at_invalidate();
#endif
    }
#if !defined(__linux__)
    if (ondemand_env > 0) {
        rl_log(RL_LOG_WARN, "nvn",
               "RELIFT_NVN_MIRROR_ON_DEMAND needs a host that can move a page aside (Linux, Android): mirrors copy "
               "their readbacks at each batch's end");
        ondemand_env = 0;
    }
#endif
    return ondemand_env > 0;
}

/** @brief A test's choice of mirror tracking (nvn_mirror_marks_force), or RELIFT_NVN_MIRROR_FAULTS as read (-1). */
static int marks_env = -1;

void nvn_mirror_marks_force(int on) { marks_env = on; }

/**
 * @brief Whether a new mirror is tracked by write marks: unless RELIFT_NVN_MIRROR_FAULTS=1 (a measuring switch back
 * to fault tracking) or a test chose faults, wherever the tracker keeps marks.
 */
static bool marks_wanted(void)
{
    if (marks_env < 0) {
        const char *e = getenv("RELIFT_NVN_MIRROR_FAULTS");
        marks_env = !(e && *e == '1');
    }
    return marks_env > 0 && nvn_track_marks_on();
}

/** @brief RELIFT_NVN_MEM_CHECK as read (-1: not yet). */
static int check_env = -1;

static int check_mode(void)
{
    if (nvn_vk_range_worker())
        return check_env > 0 ? check_env : 0;
    if (check_env < 0) {
        const char *e = getenv("RELIFT_NVN_MEM_CHECK");
        check_env = !e || !*e || !strcmp(e, "0") ? 0 : !strcmp(e, "stop") ? 2 : 1;
    }
    return check_env;
}

void nvn_mirror_check_force(int mode, uint32_t force)
{
    check_env = mode;
    /* off (or read again): a later run of the check starts with no violation found */
    if (mode <= 0)
        mi.check_first[0] = 0;
    __atomic_store_n(&mi.force, force, __ATOMIC_RELEASE);
    nvn_track_pend_skip_force((force & NVN_CHECK_FORCE_SKIP_LAND) != 0);
}

bool nvn_mirror_check_on(void) { return check_mode() != 0; }

/** @brief Counts one violation of the memory check (the first one's text kept for the report and the stop). */
static void violation(uint64_t *counter, const char *what, uint64_t guest)
{
    __atomic_add_fetch(counter, 1, __ATOMIC_RELAXED);
    if (mi.check_first[0])
        return;
    snprintf(mi.check_first, sizeof mi.check_first, "the memory check found %s at guest 0x%llx", what,
             (unsigned long long)guest);
    rl_log(RL_LOG_ERROR, "nvn", "%s", mi.check_first);
}

static pthread_once_t mi_once = PTHREAD_ONCE_INIT;

/** @brief The lock is recursive: a sync that fills a slice completes the batch, which resets the staging under it. */
static bool mi_ready;

static void mi_init(void)
{
    pthread_mutexattr_t a;
    pthread_mutexattr_init(&a);
    pthread_mutexattr_settype(&a, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init(&mi.lock, &a);
    pthread_mutexattr_destroy(&a);
    __atomic_store_n(&mi_ready, true, __ATOMIC_RELEASE);
}

static bool grow(void **v, uint32_t n, uint32_t *cap, size_t each)
{
    if (n < *cap)
        return true;
    uint32_t c = *cap ? 2 * *cap : 16;
    void *p = realloc(*v, c * each);
    if (!p)
        return false;
    *v = p;
    *cap = c;
    return true;
}

/** @brief Address space of n bytes for a shadow, backed by the host on first touch (NULL when there is none). */
static uint8_t *reserve(uint64_t n)
{
#if defined(_WIN32)
    /* committed but backed by physical pages only when first touched */
    return VirtualAlloc(NULL, (SIZE_T)n, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
#else
    void *p = mmap(NULL, (size_t)n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    return p == MAP_FAILED ? NULL : p;
#endif
}

static void unreserve(uint8_t *p, uint64_t n)
{
    if (!p)
        return;
#if defined(_WIN32)
    (void)n;
    VirtualFree(p, 0, MEM_RELEASE);
#else
    munmap(p, (size_t)n);
#endif
}

/** @brief Whether a bank still holds pending pieces. */
static bool any_live(void)
{
    for (uint32_t b = 0; b < mi.nbank; b++)
        if (__atomic_load_n(&mi.banks[b].live, __ATOMIC_ACQUIRE))
            return true;
    return false;
}

/**
 * @brief Lands n device bytes gpu on guest bytes dst against base (kind BASE_GUEST or BASE_SHADOW): a byte the guest
 * changed from the base keeps the guest's value, every other byte takes the device's (land_piece's merge). Signal
 * safe; the counts are atomics.
 */
static void merge_bytes(const uint8_t *dst, const uint8_t *gpu, const uint8_t *base, uint64_t n)
{
    if (!memcmp(dst, base, n)) {
        nvn_land_bytes(dst, gpu, n);
        return;
    }
    __atomic_add_fetch(&mi.stat_merged, 1, __ATOMIC_RELAXED);
    uint64_t both = 0;
    for (uint64_t i = 0; i < n; i++) {
        if (dst[i] != base[i])
            both += gpu[i] != base[i];
        else
            nvn_land_bytes(dst + i, gpu + i, 1);
    }
    if (both)
        __atomic_add_fetch(&mi.stat_both, both, __ATOMIC_RELAXED);
}

/**
 * @brief The tracker's landing (nvn_track_land_fn) of unit u of the mirror whose shadow is s: its pending piece's
 * device bytes land on the unit at dst by its base kind; a newer readback chained over it gets the unit's bytes after
 * the landing as its base; the piece leaves its bank. With dst NULL the unit's guest page goes away: the piece is
 * dropped (counted), and a chained one takes zeros as its base, as the fresh page it meets reads. Runs in the fault
 * hook under the page's claim: signal safe.
 */
static void land_one(nvn_track_shadow *s, uint64_t u, const uint8_t *dst, int cause, pinfo *p)
{
    mirror *m = (mirror *)((uint8_t *)s - offsetof(mirror, sh));
    bank *b = &mi.banks[p->bank];
    /* A pending piece lands before an upload or a new base reads the shadow. A clean covering replacement
     * needs neither: it inherits the obligation to install the device bytes. Even discarded guest mappings
     * keep the shadow of the device contents. The page claim protects this copy until pend clears. */
    if (p->refresh_shadow) {
        memcpy(s->bytes + u * PAGE + p->in, b->landed + p->rb, p->len);
        __atomic_add_fetch(&mi.chk.pending_shadow_bytes, p->len, __ATOMIC_RELAXED);
    }
    if (!dst) {
        if (p->chained) {
            memset(mi.banks[p->next_bank].base + p->next_rb, 0, p->next_len);
            p->chained = false;
        }
        __atomic_add_fetch(&mi.chk.dropped_bytes, p->len, __ATOMIC_RELAXED);
        return;
    }
    const uint8_t *gpu = b->landed + p->rb, *base = b->base + p->rb;
    const uint8_t *d = dst + p->in;
    uint64_t n = p->len;
    uint8_t k = p->kind;
    if (k != BASE_WHOLE && (__atomic_load_n(&mi.force, __ATOMIC_ACQUIRE) & NVN_CHECK_FORCE_NO_BASE))
        k = BASE_NONE;
    if (k == BASE_WHOLE) {
        nvn_land_bytes(d, gpu, n);
    } else if (k == BASE_NONE) {
        /* counted as the eager landing counts it (land_piece): only when the device's bytes differ */
        if (memcmp(d, gpu, n)) {
            __atomic_add_fetch(&mi.stat_kept, 1, __ATOMIC_RELAXED);
            if (__atomic_add_fetch(&mi.od_dropped, 1, __ATOMIC_ACQ_REL) == 1)
                __atomic_store_n(&mi.od_dropped_at, m->guest + u * PAGE + p->in, __ATOMIC_RELEASE);
        }
    } else {
        merge_bytes(d, gpu, base, n);
    }
    if (p->chained) {
        memcpy(mi.banks[p->next_bank].base + p->next_rb, dst + p->next_in, p->next_len);
        p->chained = false;
    }
    __atomic_add_fetch(&mi.chk.land[cause], 1, __ATOMIC_RELAXED);
    __atomic_add_fetch(&mi.chk.landed_bytes, n, __ATOMIC_RELAXED);
    __atomic_add_fetch(&mi.stat_down, n, __ATOMIC_RELAXED);
}

static void land_unit(nvn_track_shadow *s, uint64_t u, const uint8_t *dst, int cause)
{
    mirror *m = (mirror *)((uint8_t *)s - offsetof(mirror, sh));
    pending_unit *unit = &m->pi[u];
    bank *b = &mi.banks[unit->last.bank];
    uint32_t count = unit->count;
    for (uint32_t i = 0; i < count; i++)
        land_one(s, u, dst, cause, &unit->earlier[i]);
    land_one(s, u, dst, cause, &unit->last);
    unit->count = 0;
    __atomic_store_n(&s->pend[u], 0, __ATOMIC_RELEASE);
    __atomic_sub_fetch(&b->live, count + 1, __ATOMIC_ACQ_REL);
}

static void mirror_transfer_release(mirror_transfer *t)
{
    if (t->pool)
        VK(vkDestroyCommandPool)(g.dev, t->pool, NULL);
    if (t->fence)
        VK(vkDestroyFence)(g.dev, t->fence, NULL);
    if (t->stage.buf)
        nvn_vk_staging_free(&t->stage);
}

static void residency_release(rlvk_retired *retired)
{
    mirror_residency *res = (void *)retired;
    mirror_transfer_release(&res->pending);
    if (res->late) {
        nvn_import buffer = { .buf = res->buffer };
        nvn_vk_unimport_late(&buffer);
    } else {
        VK(vkDestroyBuffer)(g.dev, res->buffer, NULL);
    }
    for (uint32_t a = 0; a < (res->count + RESIDENCY_ARENA - 1) / RESIDENCY_ARENA; ++a) {
        if (!res->arenas[a])
            continue;
        if (res->late) {
            nvn_import allocation = { .memory = res->arenas[a] };
            nvn_vk_unimport_late(&allocation);
        } else {
            VK(vkFreeMemory)(g.dev, res->arenas[a], NULL);
        }
    }
    free(res->arenas);
    free(res->loaded);
    free(res);
}

static void residency_close(mirror *m, bool late)
{
    mirror_residency *res = m->residency;
    if (!res)
        return;
    m->buf = NULL;
    m->residency = NULL;
    res->late = late;
    __atomic_sub_fetch(&resident_buffers, 1, __ATOMIC_RELEASE);
    if (res->pending.fence)
        rl_vkdev_retire(&res->retired, residency_release);
    else
        residency_release(&res->retired);
}

/** @brief Frees m and its shadow (taken from the tracker's hook first) and its device objects. */
static void mirror_destroy(mirror *m)
{
    residency_close(m, false);
    if (m->shadowed)
        nvn_track_shadow_set(m->guest, m->size, NULL);
    unreserve(m->sh.bytes, m->size);
    free(m->sh.state);
    free(m->sh.pend);
    for (uint64_t u = 0; m->pi && u * PAGE < m->size; u++)
        free(m->pi[u].earlier);
    free(m->pi);
    free(m->shadow_ver);
    if (m->buf)
        VK(vkDestroyBuffer)(g.dev, m->buf, NULL);
    if (m->mem)
        VK(vkFreeMemory)(g.dev, m->mem, NULL);
    free(m);
}

static void readback_change(uint64_t addr, uint64_t size, int content);
static bool owed_dirty(void);
static void owe_clear(void);

static bool mirror_make(uint64_t guest, uint64_t size, const nvn_import *again, nvn_import *out);

bool nvn_mirror_make(uint64_t guest, uint64_t size, nvn_import *out) { return mirror_make(guest, size, NULL, out); }

bool nvn_mirror_make_at(uint64_t guest, uint64_t size, const nvn_import *again, nvn_import *out)
{
    memset(out, 0, sizeof *out);
    if (!again || !again->mem_opaque || !nvn_vk_address_replay())
        return false;
    return mirror_make(guest, size, again, out);
}

static bool residency_open(mirror *m, VkBufferCreateInfo info)
{
    if (!g.sparse_mirrors || __atomic_load_n(&g.sparse_mirrors_wide, __ATOMIC_ACQUIRE) ||
        m->size <= RESIDENCY_BLOCK * RESIDENCY_ARENA || m->size > UINT32_MAX || (m->size & 3) ||
        !g.fns.f[VKG_vkQueueBindSparse])
        return false;
    info.flags |= VK_BUFFER_CREATE_SPARSE_BINDING_BIT | VK_BUFFER_CREATE_SPARSE_RESIDENCY_BIT;
    VkBuffer buffer = NULL;
    if (VK(vkCreateBuffer)(g.dev, &info, NULL, &buffer) != VK_SUCCESS)
        return false;
    VkMemoryRequirements req;
    VK(vkGetBufferMemoryRequirements)(g.dev, buffer, &req);
    int32_t type = nvn_vk_mem_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    VkDeviceSize stride = req.alignment > RESIDENCY_BLOCK ? req.alignment : RESIDENCY_BLOCK;
    mirror_residency *res = NULL;
    if (type >= 0 && req.alignment && stride % req.alignment == 0 && stride <= 1024 * 1024 &&
        req.size >= m->size && req.size <= UINT32_MAX + (uint64_t)stride) {
        res = calloc(1, sizeof *res);
        if (res) {
            res->buffer = buffer;
            res->stride = stride;
            res->allocation = req.size;
            res->count = (uint32_t)((req.size + stride - 1) / stride);
            res->type = (uint32_t)type;
            res->loaded = calloc(res->count, 1);
            res->arenas = calloc((res->count + RESIDENCY_ARENA - 1) / RESIDENCY_ARENA, sizeof *res->arenas);
        }
    }
    VkBufferDeviceAddressInfo address = { .sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO, .buffer = buffer };
    if (!res || !res->loaded || !res->arenas || !(m->gpu = VK(vkGetBufferDeviceAddress)(g.dev, &address))) {
        if (res) {
            free(res->arenas);
            free(res->loaded);
            free(res);
        }
        VK(vkDestroyBuffer)(g.dev, buffer, NULL);
        return false;
    }
    m->buf = buffer;
    m->residency = res;
    m->cleared = true;
    __atomic_add_fetch(&resident_buffers, 1, __ATOMIC_RELEASE);
    return true;
}

/** @brief Publish a fully tracked mirror under mi.lock. Lock-free presence checks pair with the release store. */
static bool mirror_track_locked(mirror *m)
{
    uint64_t guest = m->guest, size = m->size;
    m->marks = marks_wanted();
    if (!(m->marks ? nvn_track_add_marks(guest, size) : nvn_track_add(guest, size)))
        return false;
    if (!(m->shadowed = nvn_track_shadow_set(guest, size, &m->sh)))
        rl_log(RL_LOG_WARN, "nvn",
               "mirror 0x%llx: the write tracker cannot copy its pages before their first write: a readback that meets "
               "such a write keeps the guest's bytes whole",
               (unsigned long long)guest);
    if (m->marks)
        __atomic_store_n(&mi.marks, true, __ATOMIC_RELEASE);
    mi.indexed = false;
    mi.v[mi.n] = m;
    __atomic_store_n(&mi.n, mi.n + 1, __ATOMIC_RELEASE);
    return true;
}

/** @brief A mirror; with again, at again's device address by its opaque capture addresses (nvn_mirror_make_at). */
static bool mirror_make(uint64_t guest, uint64_t size, const nvn_import *again, nvn_import *out)
{
    memset(out, 0, sizeof *out);
    /* again: a pool's import is being replaced, so the device is up, and the caller may hold the NVN lock (the
     * replay's pool move), which nvn_vk_ready takes */
    if ((!again && !nvn_vk_ready()) || !size)
        return false;
    pthread_once(&mi_once, mi_init);
    pthread_mutex_lock(&mi.lock);
    /* fixed with the first mirror: pieces pending under one mode never meet the other */
    if (!mi.n && !mi.ondemand && ondemand_wanted()) {
        mi.ondemand = true;
        mi.rec_bank = -1;
        rl_log(RL_LOG_INFO, "nvn",
               "mirrors land the device's writes in guest memory on demand (RELIFT_NVN_MIRROR_ON_DEMAND)");
    } else if (!mi.n && mi.ondemand && !ondemand_wanted() && !any_live()) {
        mi.ondemand = false;
    }
    bool od = mi.ondemand;
    /* each time: a space made anew (a boot) forgets the change hook these install */
    if (od)
        nvn_track_pend_hook(land_unit);
    nvn_track_change_hook(readback_change);
    pthread_mutex_unlock(&mi.lock);
    mirror *m = calloc(1, sizeof *m);
    if (!m)
        return false;
    m->guest = guest;
    m->size = size;
    uint64_t units = (size + PAGE - 1) / PAGE;
    m->sh = (nvn_track_shadow){ .guest = guest, .size = size, .bytes = reserve(size) };
    m->sh.state = calloc(units, 1);
    m->shadow_ver = calloc(units, sizeof *m->shadow_ver);
    if (od) {
        m->sh.pend = calloc(units, 1);
        m->pi = calloc(units, sizeof *m->pi);
    }
    if (!m->sh.bytes || !m->sh.state || !m->shadow_ver || (od && (!m->sh.pend || !m->pi))) {
        mirror_destroy(m);
        return false;
    }
    VkBufferOpaqueCaptureAddressCreateInfo boc = { .sType = VK_STRUCTURE_TYPE_BUFFER_OPAQUE_CAPTURE_ADDRESS_CREATE_INFO,
                                                   .opaqueCaptureAddress = again ? again->buf_opaque : 0 };
    VkBufferCreateInfo bci = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                               .pNext = again && again->buf_opaque ? &boc : NULL,
                               .flags = again ? VK_BUFFER_CREATE_DEVICE_ADDRESS_CAPTURE_REPLAY_BIT : 0,
                               .size = size,
                               .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                                        VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT |
                                        VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                                        VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT |
                                        (g.transform_feedback ? NVN_BUFFER_USAGE_XFB | NVN_BUFFER_USAGE_XFB_COUNTER : 0) };
    uint64_t buf_opaque = 0, mem_opaque = 0;
    if (!again && g.sparse_mirrors) {
        pthread_mutex_lock(&mi.lock);
        if (residency_open(m, bci))
            goto publish;
        pthread_mutex_unlock(&mi.lock);
    }
    if (VK(vkCreateBuffer)(g.dev, &bci, NULL, &m->buf) != VK_SUCCESS) {
        m->buf = NULL;
        mirror_destroy(m);
        return false;
    }
    VkMemoryRequirements req;
    VK(vkGetBufferMemoryRequirements)(g.dev, m->buf, &req);
    int32_t t = nvn_vk_mem_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (t < 0)
        t = nvn_vk_mem_type(req.memoryTypeBits, 0);
    VkMemoryOpaqueCaptureAddressAllocateInfo moc = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_OPAQUE_CAPTURE_ADDRESS_ALLOCATE_INFO,
        .opaqueCaptureAddress = again ? again->mem_opaque : 0,
    };
    VkMemoryAllocateFlagsInfo fl = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO,
                                     .pNext = again ? &moc : NULL,
                                     .flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT |
                                              (again ? VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_CAPTURE_REPLAY_BIT : 0) };
    /* at an import's address: the import's allocation size (its range), as the replayed allocation had */
    VkMemoryAllocateInfo mai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                                 .pNext = &fl,
                                 .allocationSize = again && req.size <= size ? size : req.size,
                                 .memoryTypeIndex = (uint32_t)t };
    if (t < 0 || nvn_memsites_allocate(NVN_MEM_MIRROR, &mai, &m->mem) != VK_SUCCESS ||
        VK(vkBindBufferMemory)(g.dev, m->buf, m->mem, 0) != VK_SUCCESS) {
        mirror_destroy(m);
        return false;
    }
    VkBufferDeviceAddressInfo ai = { .sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO, .buffer = m->buf };
    m->gpu = VK(vkGetBufferDeviceAddress)(g.dev, &ai);
    if (again) {
        VkDeviceMemoryOpaqueCaptureAddressInfo mo = {
            .sType = VK_STRUCTURE_TYPE_DEVICE_MEMORY_OPAQUE_CAPTURE_ADDRESS_INFO,
            .memory = m->mem,
        };
        buf_opaque = VK(vkGetBufferOpaqueCaptureAddress)(g.dev, &ai);
        mem_opaque = VK(vkGetDeviceMemoryOpaqueCaptureAddress)(g.dev, &mo);
    }
    pthread_mutex_lock(&mi.lock);
publish:;
    bool ok = m->gpu && grow((void **)&mi.v, mi.n, &mi.cap, sizeof *mi.v);
    if (ok && !mi.n) {
        /* the first mirror: its pages are all to be copied, so map changes count from now, and past the changes
         * ring the region stamps name the ranges they touched (nvn_mirror_sync) */
        nvn_vm_region_changes_on();
        mi.map_gen = __atomic_load_n(&NVN_VM_MAP_GEN, __ATOMIC_ACQUIRE);
    }
    if (ok)
        ok = mirror_track_locked(m);
    pthread_mutex_unlock(&mi.lock);
    if (!ok) {
        mirror_destroy(m);
        return false;
    }
    out->buf = m->buf;
    out->memory = m->mem;
    out->gpu = m->gpu;
    out->buf_opaque = buf_opaque;
    out->mem_opaque = mem_opaque;
    return true;
}

static mirror *by_buf(const void *buf)
{
    for (uint32_t i = 0; i < mi.n; i++)
        if (mi.v[i]->buf == buf)
            return mi.v[i];
    return NULL;
}

void nvn_mirror_set_uncached(const void *buf, bool uncached)
{
    if (!nvn_mirror_land_at_invalidate())
        return;
    pthread_once(&mi_once, mi_init);
    pthread_mutex_lock(&mi.lock);
    mirror *m = by_buf(buf);
    if (m)
        m->uncached = uncached;
    pthread_mutex_unlock(&mi.lock);
}

void nvn_mirror_land_synced(void)
{
    if (!nvn_mirror_land_at_invalidate())
        return;
    pthread_once(&mi_once, mi_init);
    pthread_mutex_lock(&mi.lock);
    if (mi.ondemand && any_live()) {
        for (uint32_t i = 0; i < mi.n; i++) {
            mirror *m = mi.v[i];
            if (!m->uncached || !m->sh.pend)
                continue;
            for (uint64_t u = 0; u * PAGE < m->size; u++)
                if (__atomic_load_n(&m->sh.pend[u], __ATOMIC_ACQUIRE))
                    nvn_track_pend_land(m->guest + u * PAGE, 1, NVN_LAND_SYNC);
        }
    }
    pthread_mutex_unlock(&mi.lock);
}

/**
 * @brief Takes m (already out of mi.v) from the tracker: the pages no other mirror covers stop being tracked, and the
 * ones another mirror covers keep their state (armed or dirty: tracking them again made every page of every mirror
 * dirty, so each free uploaded all the mirrors again); the mirrors over m's range get their shadow slots back. Under
 * mi.lock.
 */
static void untrack(mirror *m)
{
    uint64_t a = m->guest, e = m->guest + m->size;
    for (uint64_t at = a; at < e;) {
        uint64_t next = e, cover = at;
        for (uint32_t k = 0; k < mi.n; k++) {
            const mirror *o = mi.v[k];
            if (o->guest <= at && at < o->guest + o->size && o->guest + o->size > cover)
                cover = o->guest + o->size;
            else if (o->guest > at && o->guest < next)
                next = o->guest;
        }
        if (cover > at) {
            at = cover;
            continue;
        }
        nvn_track_remove(at, next - at);
        at = next;
    }
    if (m->shadowed)
        nvn_track_shadow_set(m->guest, m->size, NULL);
    m->shadowed = false;
    for (uint32_t k = 0; k < mi.n; k++)
        if (mi.v[k]->shadowed && mi.v[k]->guest < e && a < mi.v[k]->guest + mi.v[k]->size)
            nvn_track_shadow_set(mi.v[k]->guest, mi.v[k]->size, &mi.v[k]->sh);
}

static void apply_older(void);
static uint64_t piece_len(const segment *s, uint64_t done);

/**
 * @brief Takes mirror m out of a readback whose batch is not submitted yet, as mirror_free does with what is only noted:
 * the staging still holds an earlier readback's bytes, so nothing of it can land. An older, submitted readback it was
 * appended to lands first; the other mirrors' segments land with their batch. The device is idle. Under mi.lock.
 */
static void unsent_forget(const mirror *m)
{
    if (mi.older.gen)
        apply_older();
    uint32_t segs = 0, kinds = 0, piece = 0;
    for (uint32_t i = 0; i < mi.nseg; i++) {
        segment s = mi.seg[i];
        for (uint64_t done = 0; done < s.len; done += piece_len(&s, done), piece++)
            if (s.m != m && piece < mi.nkind)
                mi.kind[kinds++] = mi.kind[piece];
        if (s.m != m)
            mi.seg[segs++] = s;
    }
    mi.nseg = segs;
    mi.nkind = kinds;
    __atomic_store_n(&mi.rec_live, segs != 0, __ATOMIC_RELEASE);
}

static void mirror_free(nvn_import *im, bool late)
{
    pthread_once(&mi_once, mi_init);
    pthread_mutex_lock(&mi.lock);
    mirror *m = by_buf(im->buf);
    if (m) {
        nvn_vk_wait_idle();
        /* A readback recorded in a batch still in flight (one a CPU read let run on, nvn_vk_reading_guest) has its
         * bytes in staging now: it lands before its mirrors can go. Its slot's own landing then finds nothing. */
        if (mi.live_gen > mi.landed_gen && !mi.gen_sent)
            unsent_forget(m);
        else if (mi.nseg || mi.marked_sent)
            nvn_mirror_apply_readback();
        /* its pending pieces land before its tracking goes */
        if (m->sh.pend)
            nvn_track_pend_land(m->guest, m->size, NVN_LAND_FREE);
        uint32_t i = 0;
        while (mi.v[i] != m)
            i++;
        memmove(&mi.v[i], &mi.v[i + 1], (mi.n - i - 1) * sizeof *mi.v);
        __atomic_store_n(&mi.n, mi.n - 1, __ATOMIC_RELEASE);
        mi.indexed = false;
        uint32_t keep = 0;
        for (uint32_t k = 0; k < mi.npending; k++)
            if (mi.pending[k].m != m)
                mi.pending[keep++] = mi.pending[k];
        mi.npending = keep;
        mi.cursor = 0;
        mi.cursor_off = 0;
        /* the bitmap chain's pages in this mirror go with it: none of them can land now */
        uint32_t kept = 0;
        for (uint32_t k = 0; k < mi.nowed; k++)
            if (mi.owed[k].hi <= m->guest || mi.owed[k].lo >= m->guest + m->size)
                mi.owed[kept++] = mi.owed[k];
        __atomic_store_n(&mi.nowed, kept, __ATOMIC_RELEASE);
        if (mi.owe_from && !mi.owe_gen && !mi.owe_bitmap && !kept && mi.cursor >= mi.npending)
            owe_clear();
        bool marks = false;
        for (uint32_t k = 0; k < mi.n; k++)
            marks |= mi.v[k]->marks;
        __atomic_store_n(&mi.marks, marks, __ATOMIC_RELEASE);
        untrack(m);
        /* Device idle covers submitted work, not a fill or upload in the open batch. A kept mirror loses its
         * guest tracking now, but its buffer and allocation follow the same retirement rule as a kept import. */
        if (late && m->residency) {
            residency_close(m, true);
        } else if (late) {
            nvn_vk_unimport_late(im);
            m->buf = NULL;
            m->mem = NULL;
        }
        mirror_destroy(m);
    }
    pthread_mutex_unlock(&mi.lock);
    memset(im, 0, sizeof *im);
}

void nvn_mirror_free(nvn_import *im) { mirror_free(im, false); }

void nvn_mirror_free_late(nvn_import *im) { mirror_free(im, true); }

bool nvn_mirror_buffer(const void *buf)
{
    if (!nvn_mirror_any())
        return false;
    if (!nvn_vk_range_worker())
        pthread_once(&mi_once, mi_init);
    pthread_mutex_lock(&mi.lock);
    bool is = by_buf(buf) != NULL;
    pthread_mutex_unlock(&mi.lock);
    return is;
}

/** @brief Room for n bytes in a staging chunk (in chunk *buf at *off, mapped at *map); false when memory is out. */
static bool stage_alloc(uint64_t n, VkBuffer *buf, uint64_t *off, uint8_t **map)
{
    n = (n + 15) & ~15ull;
    uint32_t owner = g.slot + 1;
    for (uint32_t i = 0; i < mi.nchunks; i++) {
        upload_chunk *c = &mi.chunks[i];
        if ((!c->owner || c->owner == owner) && c->s.size - c->used >= n) {
            c->owner = owner;
            *buf = c->s.buf;
            *off = c->used;
            *map = c->s.map + c->used;
            c->used += n;
            return true;
        }
    }
    if (!grow((void **)&mi.chunks, mi.nchunks, &mi.capchunks, sizeof *mi.chunks))
        return false;
    upload_chunk *c = &mi.chunks[mi.nchunks];
    memset(c, 0, sizeof *c);
    if (!nvn_vk_staging_new(&c->s, n > SLICE ? n : SLICE)) {
        snprintf(mi.fail, sizeof mi.fail, "a %llu MiB staging buffer could not be made (%u in use)",
                 (unsigned long long)((n > SLICE ? n : SLICE) >> 20), mi.nchunks);
        return false;
    }
    mi.stat_chunks++;
    mi.nchunks++;
    c->owner = owner;
    c->used = n;
    *buf = c->s.buf;
    *off = 0;
    *map = c->s.map;
    return true;
}

bool nvn_mirror_any(void) { return __atomic_load_n(&mi.n, __ATOMIC_ACQUIRE) != 0; }

void nvn_mirror_take(void)
{
    if (!__atomic_load_n(&mi.marks, __ATOMIC_ACQUIRE))
        return;
    nvn_track_harvest();
    __atomic_add_fetch(&mi.stat_takes, 1, __ATOMIC_RELAXED);
}

/** @brief The layer's own writes that dirtied mirror pages, bytes by the code that made them (nvn_mirror_wrote_sites). */
#define WROTE_SITES 128
static struct {
    pthread_mutex_t mu;
    const void *at[WROTE_SITES];
    uint64_t bytes[WROTE_SITES];
} ws = { .mu = PTHREAD_MUTEX_INITIALIZER };

void nvn_mirror_wrote(uint64_t addr, uint64_t size)
{
    if (!__atomic_load_n(&mi.marks, __ATOMIC_ACQUIRE) || !size)
        return;
    nvn_track_dirty_all(addr, size);
    const void *at = __builtin_return_address(0);
    pthread_mutex_lock(&ws.mu);
    uint32_t i = 0;
    while (i < WROTE_SITES && ws.at[i] && ws.at[i] != at)
        i++;
    if (i < WROTE_SITES) {
        ws.at[i] = at;
        ws.bytes[i] += size;
    }
    pthread_mutex_unlock(&ws.mu);
}

void nvn_mirror_wrote_sites(char *out, size_t size, double frames)
{
    size_t o = 0;
    out[0] = 0;
    pthread_mutex_lock(&ws.mu);
    for (uint32_t k = 0; k < 8 && o + 48 < size; k++) {
        uint32_t i = WROTE_SITES;
        for (uint32_t j = 0; j < WROTE_SITES && ws.at[j]; j++)
            if (ws.bytes[j] && (i == WROTE_SITES || ws.bytes[j] > ws.bytes[i]))
                i = j;
        if (i == WROTE_SITES)
            break;
        uintptr_t off = rl_crash_os_module_offset(ws.at[i], NULL, NULL);
        o += (size_t)snprintf(out + o, size - o, "%s0x%llx %.1f KiB", o ? ", " : "", (unsigned long long)off,
                              (double)ws.bytes[i] / 1024 / frames);
        ws.bytes[i] = 0;
    }
    for (uint32_t j = 0; j < WROTE_SITES; j++)
        ws.bytes[j] = 0;
    pthread_mutex_unlock(&ws.mu);
}

uint64_t nvn_mirror_takes(void) { return __atomic_load_n(&mi.stat_takes, __ATOMIC_RELAXED); }

void nvn_mirror_stage_retire(uint32_t slot)
{
    pthread_once(&mi_once, mi_init);
    pthread_mutex_lock(&mi.lock);
    uint32_t idle = 0;
    for (uint32_t i = 0; i < mi.nchunks;) {
        upload_chunk *c = &mi.chunks[i];
        if (c->owner == slot + 1) {
            c->owner = 0;
            c->used = 0;
        }
        if (!c->owner && (c->s.size > SLICE || idle++ >= KEEP_CHUNKS)) {
            nvn_vk_staging_free(&c->s);
            memmove(c, c + 1, (mi.nchunks - i - 1) * sizeof *c);
            mi.nchunks--;
        } else {
            i++;
        }
    }
    pthread_mutex_unlock(&mi.lock);
}

/** @brief Copy regions recorded as one vkCmdCopyBuffer, from one staging chunk into one mirror. */
#define REGIONS 256u

typedef struct sync_ctx {
    replay *r;
    bool can_flush, ok;
    uint64_t bytes;
    /** @brief The copy being gathered: from sb into dst, nreg regions. */
    VkBuffer sb, dst;
    uint32_t nreg;
    VkBufferCopy reg[REGIONS];
} sync_ctx;

/** @brief Records the gathered copy, if any, in the batch being recorded. */
static void copies_out(sync_ctx *c)
{
    if (c->nreg)
        VK(vkCmdCopyBuffer)(g.cb, c->sb, c->dst, c->nreg, c->reg);
    c->nreg = 0;
}

static bool zero_page(const uint8_t *p, uint64_t n)
{
    for (uint64_t i = 0; i < n; i += 8)
        if (*(const uint64_t *)(p + i))
            return false;
    return true;
}

/** @brief Bytes of mirror unit u: PAGE, less for the last unit of a mirror whose size is not a multiple. */
static uint64_t unit_size(const mirror *m, uint64_t u)
{
    return m->size - u * PAGE < PAGE ? m->size - u * PAGE : PAGE;
}

/**
 * @brief The shadow of mirror unit u, made (held, its bytes for the caller to write) when make; NULL when there is
 * none. Waits while the tracker's fault hook copies the unit.
 */
static uint8_t *shadow_unit(mirror *m, uint64_t u, bool make)
{
    uint8_t *st = &m->sh.state[u];
    for (;;) {
        uint8_t now = __atomic_load_n(st, __ATOMIC_ACQUIRE);
        if (now == NVN_SHADOW_HELD)
            return m->sh.bytes + u * PAGE;
        if (now == NVN_SHADOW_BUSY)
            continue;
        if (!make)
            return NULL;
        /* held before its bytes are written: a fault meanwhile leaves the unit to the upload that writes them */
        __atomic_add_fetch(&m->sh.held, PAGE, __ATOMIC_RELAXED);
        if (__atomic_compare_exchange_n(st, &now, NVN_SHADOW_HELD, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
            return m->sh.bytes + u * PAGE;
        __atomic_sub_fetch(&m->sh.held, PAGE, __ATOMIC_RELAXED);
    }
}

/**
 * @brief Stages len guest bytes at guest of m into map. A unit with a shadow, or (keep) one this copy covers whole,
 * goes through its shadow: guest to shadow, then shadow to staging, so the shadow holds exactly what the device gets
 * even when a guest write lands during the copy.
 */
static void stage_copy(mirror *m, uint8_t *map, uint64_t guest, uint64_t len, bool keep)
{
    const uint8_t *host = rl_mem_base();
    /* the memory check: an upload must never carry guest bytes older than a pending GPU write */
    for (uint64_t u = (guest - m->guest) / PAGE; m->sh.pend && mi.check && u * PAGE < guest - m->guest + len; u++)
        if (__atomic_load_n(&m->sh.pend[u], __ATOMIC_ACQUIRE))
            violation(&mi.chk.stale_upload, "an upload of a unit with a pending GPU write", m->guest + u * PAGE);
    if (!keep && !__atomic_load_n(&m->sh.held, __ATOMIC_ACQUIRE)) {
        memcpy(map, host + guest, len);
        return;
    }
    for (uint64_t done = 0; done < len;) {
        uint64_t off = guest + done - m->guest, u = off / PAGE, in = off % PAGE, n = PAGE - in;
        if (n > len - done)
            n = len - done;
        uint8_t *sh = shadow_unit(m, u, keep && in == 0 && n == unit_size(m, u));
        if (sh) {
            memcpy(sh + in, host + guest + done, n);
            memcpy(map + done, sh + in, n);
            m->shadow_ver[u] = ++mi.up_seq;
        } else {
            memcpy(map + done, host + guest + done, n);
        }
        done += n;
    }
}

static bool residency_seed(mirror *m, const VkSparseMemoryBind *binding)
{
    mirror_transfer t = { 0 };
    VkCommandBuffer cb = NULL;
    bool ok = false, pending = false;
    uint64_t off = binding->resourceOffset, bytes = binding->size;
    if (bytes > m->size - off)
        bytes = m->size - off;
    VkCommandPoolCreateInfo pi = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = g.family };
    VkFenceCreateInfo fi = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    if (!nvn_vk_staging_new(&t.stage, bytes) || VK(vkCreateCommandPool)(g.dev, &pi, NULL, &t.pool) != VK_SUCCESS ||
        VK(vkCreateFence)(g.dev, &fi, NULL, &t.fence) != VK_SUCCESS)
        goto done;
    VkCommandBufferAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                      .commandPool = t.pool, .commandBufferCount = 1 };
    VkCommandBufferBeginInfo bi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                    .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
    if (VK(vkAllocateCommandBuffers)(g.dev, &ai, &cb) != VK_SUCCESS || VK(vkBeginCommandBuffer)(cb, &bi) != VK_SUCCESS)
        goto done;
    uint64_t first = m->guest + off;
    nvn_track_pend_land(first, bytes, NVN_LAND_SYNC);
    for (uint64_t i = 0; i < bytes;) {
        uint64_t page = NVN_VM_HOST_PAGE;
        uint64_t n = page - (first + i) % page;
        if (n > bytes - i)
            n = bytes - i;
        if (nvn_vm_host_prot(first + i) & PROT_READ)
            stage_copy(m, t.stage.map + i, first + i, n, true);
        else
            memset(t.stage.map + i, 0, n);
        i += n;
    }
    VkBufferCopy copy = { .dstOffset = off, .size = bytes };
    VK(vkCmdCopyBuffer)(cb, t.stage.buf, m->buf, 1, &copy);
    nvn_vk_barrier(cb);
    if (VK(vkEndCommandBuffer)(cb) != VK_SUCCESS)
        goto done;
    VkSparseBufferMemoryBindInfo range = { .buffer = m->buf, .bindCount = 1, .pBinds = binding };
    VkBindSparseInfo bind = { .sType = VK_STRUCTURE_TYPE_BIND_SPARSE_INFO, .bufferBindCount = 1, .pBufferBinds = &range };
    VkSubmitInfo submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cb };
    for (unsigned phase = 0; phase < 2; ++phase) {
        rl_vkdev_guest_queue_lock();
        VkResult rc = phase ? VK(vkQueueSubmit)(g.queue, 1, &submit, t.fence) :
                              VK(vkQueueBindSparse)(g.queue, 1, &bind, t.fence);
        rl_vkdev_guest_queue_unlock();
        if (rl_vkdev_result(rc) != VK_SUCCESS)
            goto done;
        pending = rl_vkdev_result(VK(vkWaitForFences)(g.dev, 1, &t.fence, VK_TRUE, 10000000000ull)) != VK_SUCCESS;
        if (pending || (!phase && VK(vkResetFences)(g.dev, 1, &t.fence) != VK_SUCCESS))
            goto done;
    }
    mi.stat_up += bytes;
    mi.why.up_fresh += bytes;
    rl_gpumem_count(RL_GPUMEM_MIRROR_UPLOAD_BYTES, bytes);
    ok = true;
done:
    if (pending)
        m->residency->pending = t;
    else
        mirror_transfer_release(&t);
    return ok;
}

static bool residency_back(mirror *m, uint64_t offset, uint64_t size)
{
    mirror_residency *res = m->residency;
    if (!res)
        return true;
    if (res->unusable || offset > m->size || size > m->size - offset)
        return false;
    if (!size)
        return true;
    uint32_t first = (uint32_t)(offset / res->stride);
    uint32_t last = (uint32_t)((offset + size - 1) / res->stride);
    for (uint32_t i = first; i <= last; ++i) {
        if (res->loaded[i])
            continue;
        if (NVN_OWNER("first use of a sparse mirror range"))
            return false;
        uint32_t arena = res->bound / RESIDENCY_ARENA, slot = res->bound % RESIDENCY_ARENA;
        if (!res->arenas[arena]) {
            uint32_t left = res->count - res->bound;
            VkMemoryAllocateFlagsInfo flags = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO,
                                                .flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT };
            VkMemoryAllocateInfo info = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = &flags,
                                          .allocationSize = (left < RESIDENCY_ARENA ? left : RESIDENCY_ARENA) * res->stride,
                                          .memoryTypeIndex = res->type };
            VkDeviceMemory memory = NULL;
            if (nvn_memsites_allocate(NVN_MEM_MIRROR, &info, &memory) != VK_SUCCESS)
                goto failed;
            res->arenas[arena] = memory;
        }
        VkDeviceSize at = (uint64_t)i * res->stride, remaining = res->allocation - at;
        VkSparseMemoryBind binding = { .resourceOffset = at,
                                       .size = remaining < res->stride ? remaining : res->stride,
                                       .memory = res->arenas[arena], .memoryOffset = slot * res->stride };
        if (!residency_seed(m, &binding))
            goto failed;
        res->loaded[i] = 1;
        ++res->bound;
    }
    return true;
failed:
    res->unusable = true;
    snprintf(mi.fail, sizeof mi.fail, "could not initialize sparse mirror at 0x%llx+0x%llx",
             (unsigned long long)(m->guest + offset), (unsigned long long)size);
    return false;
}

bool nvn_mirror_back(const void *buffer, uint64_t guest, uint64_t size)
{
    if (!__atomic_load_n(&resident_buffers, __ATOMIC_ACQUIRE))
        return true;
    pthread_mutex_lock(&mi.lock);
    mirror *m = by_buf(buffer);
    bool ok = !m || !m->residency || (guest >= m->guest && residency_back(m, guest - m->guest, size));
    pthread_mutex_unlock(&mi.lock);
    return ok;
}

bool nvn_mirror_sparse_anywhere(void)
{
    if (!g.sparse_mirrors || __atomic_load_n(&g.sparse_mirrors_wide, __ATOMIC_ACQUIRE))
        return true;
    if (NVN_OWNER("unbounded use of sparse mirrors"))
        return false;
    pthread_once(&mi_once, mi_init);
    pthread_mutex_lock(&mi.lock);
    bool ok = true;
    for (uint32_t i = 0; ok && i < mi.n; ++i)
        ok = residency_back(mi.v[i], 0, mi.v[i]->size);
    if (ok)
        __atomic_store_n(&g.sparse_mirrors_wide, true, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&mi.lock);
    return ok;
}

static uint64_t residency_run(const mirror *m, uint64_t off, uint64_t size, bool *resident)
{
    mirror_residency *res = m->residency;
    *resident = true;
    if (!res || !size)
        return size;
    uint64_t i = off / res->stride;
    *resident = res->loaded[i] != 0;
    do {
        ++i;
        if (i * res->stride >= off + size)
            return size;
    } while ((res->loaded[i] != 0) == *resident);
    return i * res->stride - off;
}

bool nvn_mirror_resident(const void *buffer, uint64_t guest, uint64_t size)
{
    pthread_once(&mi_once, mi_init);
    pthread_mutex_lock(&mi.lock);
    const mirror *m = by_buf(buffer);
    bool ok = m && guest >= m->guest && guest - m->guest <= m->size && size <= m->size - (guest - m->guest);
    if (ok && m->residency) {
        bool resident;
        ok = !m->residency->unusable && residency_run(m, guest - m->guest, size, &resident) == size && resident;
    }
    pthread_mutex_unlock(&mi.lock);
    return ok;
}

/**
 * @brief Copies n guest bytes at guest into m: staged, then a copy command in the batch being recorded. keep: the bytes
 * are uploaded again after a CPU write, so their units get a shadow (see the file comment).
 */
static void upload_piece(sync_ctx *c, mirror *m, uint64_t guest, uint64_t n, bool keep)
{
    bool shadow = keep || m->marks;
    while (n && c->ok) {
        uint64_t len = n > SLICE ? SLICE : n;
        VkBuffer sb;
        uint64_t so;
        uint8_t *map;
        if (!nvn_vk_begin(c->r) || !stage_alloc(len, &sb, &so, &map)) {
            if (!mi.fail[0])
                snprintf(mi.fail, sizeof mi.fail, "a batch could not be started for the upload");
            c->ok = false;
            return;
        }
        stage_copy(m, map, guest, len, shadow);
        nvn_xfb_stride_written(guest, len);
        if (c->nreg && (c->sb != sb || c->dst != m->buf || c->nreg == REGIONS))
            copies_out(c);
        c->sb = sb;
        c->dst = m->buf;
        c->reg[c->nreg++] = (VkBufferCopy){ .srcOffset = so, .dstOffset = guest - m->guest, .size = len };
        mi.stat_up += len;
        rl_gpumem_count(RL_GPUMEM_MIRROR_UPLOAD_BYTES, len);
        if (keep)
            mi.why.up_written += len;
        else
            mi.why.up_fresh += len;
        c->bytes += len;
        guest += len;
        n -= len;
        if (c->can_flush && c->bytes >= SLICE) {
            copies_out(c);
            nvn_vk_barrier(g.cb);
            c->ok = nvn_vk_flush(c->r);
            if (!c->ok)
                snprintf(mi.fail, sizeof mi.fail, "the device failed a batch of uploads");
            c->bytes = 0;
        }
    }
}

/**
 * @brief Gives unit u of a mirror tracked by marks a shadow of zeros, the device's bytes after its clear, when a fresh
 * upload passes it over as zero: no fault copies a unit before its first write there, so a readback that meets a CPU
 * write on it later has its base.
 */
static void zero_shadow(mirror *m, uint64_t u)
{
    uint8_t *sh = shadow_unit(m, u, true);
    if (!sh)
        return;
    uint64_t n = unit_size(m, u);
    if (!zero_page(sh, n & ~7ull) || (n & 7))
        memset(sh, 0, n);
    m->shadow_ver[u] = ++mi.up_seq;
}

static void upload_resident(sync_ctx *c, mirror *m, uint64_t a, uint64_t b, bool fresh)
{
    if (!fresh) {
        upload_piece(c, m, a, b - a, true);
        return;
    }
    const uint8_t *host = rl_mem_base();
    for (uint64_t p = a; p < b && c->ok;) {
        uint64_t e = p + PAGE < b ? p + PAGE : b;
        if (zero_page(host + p, e - p)) {
            if (m->marks)
                zero_shadow(m, (p - m->guest) / PAGE);
            p = e;
            continue;
        }
        uint64_t s = p;
        while (e < b && !zero_page(host + e, (e + PAGE < b ? e + PAGE : b) - e) && e - s < SLICE)
            e = e + PAGE < b ? e + PAGE : b;
        upload_piece(c, m, s, e - s, false);
        p = e;
    }
}

static void upload_run(sync_ctx *c, mirror *m, uint64_t a, uint64_t b, bool fresh)
{
    while (a < b && c->ok) {
        bool resident;
        uint64_t bytes = residency_run(m, a - m->guest, b - a, &resident);
        if (resident)
            upload_resident(c, m, a, a + bytes, fresh && !m->residency);
        a += bytes;
    }
}

static void on_run(void *user, uint64_t addr, uint64_t size, bool fresh);

/**
 * @brief Splits [addr, addr + size) at host pages the host cannot read (a transfer memory with permission 0 makes them
 * PROT_NONE) and runs on_run over the readable pieces only. A skipped page keeps the device's last copy; closing the
 * transfer memory is a map change, so map_dirty marks the page dirty again and the next sync uploads it.
 */
static void on_readable_run(void *user, uint64_t addr, uint64_t size, bool fresh)
{
    uint64_t hp = NVN_VM_HOST_PAGE, end = addr + size;
    for (uint64_t p = addr; p < end;) {
        uint64_t e = (p / hp + 1) * hp;
        if (e > end)
            e = end;
        if (!(nvn_vm_host_prot(p) & PROT_READ)) {
            p = e;
            continue;
        }
        uint64_t s = p;
        while (e < end && (nvn_vm_host_prot(e) & PROT_READ))
            e = e + hp < end ? e + hp : end;
        on_run(user, s, e - s, fresh);
        p = e;
    }
}

/** @brief Find uploads in creation order. No allocation is required for correctness. */
static uint32_t upload_hits(uint64_t lo, uint64_t hi, uint32_t *hits, uint32_t cap)
{
    static int cache = -1;
    static int8_t ab = -1;
    if (mi.n < 32 || !nvn_flag_on("RELIFT_NVN_MIRROR_INDEX", &cache, &ab))
        return UINT32_MAX;
    if (!mi.indexed) {
        if (mi.range_cap < mi.n) {
            nvn_mirror_range *v = realloc(mi.ranges, mi.cap * sizeof *v);
            if (!v)
                return UINT32_MAX;
            mi.ranges = v;
            mi.range_cap = mi.cap;
        }
        for (uint32_t i = 0; i < mi.n; i++) {
            const mirror *m = mi.v[i];
            mi.ranges[i] = (nvn_mirror_range){ m->guest, m->guest + m->size, 0, i };
        }
        nvn_mirror_index_build(mi.ranges, mi.n);
        mi.indexed = true;
    }
    return nvn_mirror_index_find(mi.ranges, mi.n, lo, hi, hits, cap);
}

static void on_run(void *user, uint64_t addr, uint64_t size, bool fresh)
{
    sync_ctx *c = user;
    if (!fresh)
        nvn_memrep_cpu_run(addr, size);
    uint32_t hits[16];
    uint32_t count = upload_hits(addr, addr + size, hits, 16);
    for (uint32_t i = 0; i < (count == UINT32_MAX ? mi.n : count); i++) {
        mirror *m = mi.v[count == UINT32_MAX ? i : hits[i]];
        uint64_t a = addr > m->guest ? addr : m->guest, b = addr + size < m->guest + m->size ? addr + size : m->guest + m->size;
        if (a < b)
            upload_run(c, m, a, b, fresh);
    }
}

/** @brief Makes [addr, addr + size), touched by a map change, dirty for the next upload (rl_vm_changes_since). */
static void map_dirty(void *user, uint64_t addr, uint64_t size)
{
    (void)user;
    nvn_track_dirty_all(addr, size);
    mi.why.map_dirtied += size;
    mi.why.map_mirrors++;
}

bool nvn_mirror_sync_idle(void)
{
    if (!nvn_mirror_any() && (nvn_vk_range_worker() || !rl_gpumem_on()))
        return true;
    if (!nvn_vk_range_worker())
        pthread_once(&mi_once, mi_init);
    pthread_mutex_lock(&mi.lock);
    /* nvn_mirror_sync would change nothing: no map change, no new writes, no fresh page bitmap, no check stop, and the
     * stamp it keeps is the current one */
    bool idle = __atomic_load_n(&NVN_VM_MAP_GEN, __ATOMIC_ACQUIRE) == mi.map_gen && nvn_track_epoch() == mi.epoch &&
                !mi.pages_fresh && check_mode() != 2 && mi.sync_stamp == nvn_track_stamp() &&
                !(__atomic_load_n(&mi.force, __ATOMIC_ACQUIRE) & NVN_CHECK_FORCE_SKIP_SYNC);
    pthread_mutex_unlock(&mi.lock);
    return idle;
}

bool nvn_mirror_sync(replay *r, bool may_flush)
{
    /* A discarded segment cannot own an epoch transition, even on a no-flush sync. */
    if (nvn_vk_range_worker()) {
        nvn_vk_range_fail("a mirror sync on a range worker");
        return false;
    }
    if (!nvn_mirror_any() && !rl_gpumem_on())
        return true;
    pthread_once(&mi_once, mi_init);
    pthread_mutex_lock(&mi.lock);
    uint64_t gen = __atomic_load_n(&NVN_VM_MAP_GEN, __ATOMIC_ACQUIRE);
    if (gen != mi.map_gen) {
        /* A change of the map sets the host protection of the pages it touched again, which drops their write
         * tracking: those pages are copied whole, the rest of each pool keeps its tracking and moves only its written
         * pages. Past the vm's changes ring the region stamps (on since the first mirror) name the 2 MiB regions a
         * change touched; only when they cannot tell is a pool copied whole. */
        uint64_t at;
        for (uint32_t i = 0; i < mi.n; i++)
            if (!nvn_vm_changes_since(mi.map_gen, mi.v[i]->guest, mi.v[i]->size, &at, map_dirty, NULL))
                map_dirty(NULL, mi.v[i]->guest, mi.v[i]->size);
        mi.map_gen = gen;
    }
    uint64_t epoch = nvn_track_epoch();
    bool ok = true;
    mi.fail[0] = 0;
    if (__atomic_load_n(&resident_buffers, __ATOMIC_ACQUIRE)) {
        for (uint32_t i = 0; i < mi.n; ++i) {
            mirror_residency *res = mi.v[i]->residency;
            if (res && res->unusable) {
                snprintf(mi.fail, sizeof mi.fail, "sparse mirror backing failed at 0x%llx",
                         (unsigned long long)mi.v[i]->guest);
                pthread_mutex_unlock(&mi.lock);
                return false;
            }
        }
    }
    mi.check = check_mode();
    if (mi.check == 2 && mi.check_first[0]) {
        snprintf(mi.fail, sizeof mi.fail, "%s (RELIFT_NVN_MEM_CHECK=stop)", mi.check_first);
        pthread_mutex_unlock(&mi.lock);
        return false;
    }
    mi.sync_stamp = nvn_track_stamp();
    /* a test's forced violation: this sync uploads nothing, so a bind after it meets pages it should have uploaded */
    if (__atomic_load_n(&mi.force, __ATOMIC_ACQUIRE) & NVN_CHECK_FORCE_SKIP_SYNC)
        epoch = mi.epoch;
    if (mi.pages_fresh && nvn_vk_begin(r)) {
        VK(vkCmdFillBuffer)(g.cb, mi.pages_dev, 0, VK_WHOLE_SIZE, 0);
        nvn_vk_barrier(g.cb);
        mi.pages_fresh = false;
    }
    if (epoch != mi.epoch && mi.landed_gen < mi.live_gen && mi.gen_sent)
        nvn_vk_land_note(NVN_LANDRULE_UPLOAD);
    if (epoch != mi.epoch && !nvn_vk_land_mirrors()) {
        snprintf(mi.fail, sizeof mi.fail, "the device failed a batch whose mirror readback was in flight");
        pthread_mutex_unlock(&mi.lock);
        return false;
    }
    /* Pages a landed bitmap marked and no readback holds yet (the bitmap chain). One the guest wrote since must land
     * before it is staged, or the upload would put the guest's bytes without the device's over them: the chain lands
     * now (a wait, as a read's). Else their copies back are recorded here, ahead of the upload, and land with this
     * batch. The flush is the one a read of guest memory makes, legal wherever a command reads guest memory. */
    if (epoch != mi.epoch && (mi.owe_bitmap || (mi.nowed && owed_dirty()))) {
        nvn_vk_land_note(NVN_LANDRULE_UPLOAD);
        if (!nvn_vk_land_complete_here()) {
            pthread_mutex_unlock(&mi.lock);
            return false;
        }
    }
    if (epoch != mi.epoch && mi.nowed && mi.landed_gen >= mi.live_gen && nvn_vk_begin(r) &&
        nvn_mirror_record_readback(g.cb))
        nvn_vk_land_note(NVN_LANDRULE_RULES + 2);
    if (epoch != mi.epoch && (mi.owe_bitmap || (mi.nowed && owed_dirty()))) {
        nvn_vk_land_note(NVN_LANDRULE_UPLOAD);
        if (!nvn_vk_land_complete_here()) {
            pthread_mutex_unlock(&mi.lock);
            return false;
        }
    }
    if (epoch != mi.epoch) {
        mi.epoch = epoch;
        sync_ctx c = { .r = r, .can_flush = may_flush, .ok = true };
        for (uint32_t i = 0; i < mi.n && c.ok; i++) {
            mirror *m = mi.v[i];
            if (m->cleared)
                continue;
            c.ok = nvn_vk_begin(r);
            if (c.ok) {
                c.ok = nvn_vk_fill(g.cb, m->buf, 0, m->size & ~3ull, 0);
                m->cleared = c.ok;
            }
        }
        if (c.ok && nvn_vk_recording())
            nvn_vk_barrier(g.cb);
        if (mi.marks)
            nvn_track_collect_taken(on_readable_run, &c);
        else
            nvn_track_collect(on_readable_run, &c);
        if (nvn_vk_recording())
            copies_out(&c);
        if (c.ok && nvn_vk_recording())
            nvn_vk_barrier(g.cb);
        mi.stat_syncs++;
        ok = c.ok;
    }
    pthread_mutex_unlock(&mi.lock);
    return ok;
}

/** A report replaces earlier device bytes even when it writes the old guest value.
 * A three-way merge cannot detect that case. Trim only unsent spans: later writes
 * enqueue their own ranges and supersede the corresponding report bytes. */
void nvn_mirror_supersede(uint64_t guest, uint64_t size)
{
    if (!nvn_mirror_any())
        return;
    pthread_mutex_lock(&mi.lock);
    uint64_t end = guest + size;
    for (uint32_t i = mi.cursor; i < mi.npending;) {
        span s = mi.pending[i];
        uint64_t lo = s.m->guest + s.off, hi = lo + s.len;
        if (lo >= end || hi <= guest) {
            i++;
            continue;
        }
        if (i == mi.cursor && mi.cursor_off) {
            s.off += mi.cursor_off;
            lo += mi.cursor_off;
            s.len = hi - lo;
            mi.cursor_off = 0;
        }
        if (lo < guest && end < hi) {
            if (!grow((void **)&mi.pending, mi.npending, &mi.cappending, sizeof *mi.pending)) {
                i++;
                continue;
            }
            mi.pending[mi.npending] = s;
            mi.pending[mi.npending++].len = guest - lo;
        }
        if (hi > end) {
            if (lo < end)
                s.off += end - lo;
            s.len = hi - (s.m->guest + s.off);
        } else if (lo < guest) {
            s.len = guest - lo;
        } else {
            mi.pending[i] = mi.pending[--mi.npending];
            continue;
        }
        mi.pending[i++] = s;
    }
    pthread_mutex_unlock(&mi.lock);
}

void nvn_mirror_written(uint64_t gpu, uint64_t size) { nvn_mirror_written_by(gpu, size, NVN_MW_OTHER); }

/** The dirty spans, like the epoch, belong to the owner. A range cannot roll them back. */
#define mirror_owner() (!NVN_OWNER("a mirror write mark on a range worker"))

void nvn_mirror_written_by(uint64_t gpu, uint64_t size, int cause)
{
    if (!nvn_mirror_any() || !size || !mirror_owner())
        return;
    pthread_once(&mi_once, mi_init);
    pthread_mutex_lock(&mi.lock);
    for (uint32_t i = 0; i < mi.n; i++) {
        mirror *m = mi.v[i];
        if (gpu < m->gpu || gpu - m->gpu >= m->size)
            continue;
        uint64_t off = gpu - m->gpu, len = size < m->size - off ? size : m->size - off;
        if (grow((void **)&mi.pending, mi.npending, &mi.cappending, sizeof *mi.pending))
            mi.pending[mi.npending++] = (span){ m, off, len, false, (uint8_t)cause };
        mi.why.noted[cause] += len;
        break;
    }
    pthread_mutex_unlock(&mi.lock);
}

void nvn_mirror_binding_by(uint64_t gpu, uint64_t size, int cause, bool marked)
{
    if (!nvn_mirror_any() || !size || !mirror_owner())
        return;
    pthread_once(&mi_once, mi_init);
    pthread_mutex_lock(&mi.lock);
    for (uint32_t i = 0; i < mi.n; i++) {
        mirror *m = mi.v[i];
        if (gpu < m->gpu || gpu - m->gpu >= m->size)
            continue;
        uint64_t off = gpu - m->gpu, len = size < m->size - off ? size : m->size - off;
        if (marked) {
            /* Skipping the whole binding commits this batch to reading its bitmap. Ranged global stores
             * need not have a bound store that would request the bitmap separately. */
            mi.marked = true;
            mi.why.bind_marked++;
        } else {
            if (grow((void **)&mi.pending, mi.npending, &mi.cappending, sizeof *mi.pending))
                mi.pending[mi.npending++] = (span){ m, off, len, false, (uint8_t)cause };
            mi.why.noted[cause] += len;
            mi.why.bind_fallback++;
            mi.why.fallback_bytes += len;
        }
        break;
    }
    pthread_mutex_unlock(&mi.lock);
}

void nvn_mirror_written_guest(uint64_t guest, uint64_t size)
{
    if (!nvn_mirror_any() || !size || !mirror_owner())
        return;
    pthread_once(&mi_once, mi_init);
    pthread_mutex_lock(&mi.lock);
    for (uint32_t i = 0; i < mi.n; i++) {
        mirror *m = mi.v[i];
        if (guest < m->guest || guest - m->guest >= m->size)
            continue;
        uint64_t off = guest - m->guest, len = size < m->size - off ? size : m->size - off;
        if (grow((void **)&mi.pending, mi.npending, &mi.cappending, sizeof *mi.pending))
            mi.pending[mi.npending++] = (span){ m, off, len, false, NVN_MW_TEXTURE };
        mi.why.noted[NVN_MW_TEXTURE] += len;
        break;
    }
    pthread_mutex_unlock(&mi.lock);
}

/** @brief Program keys nvn_mirror_written_all has logged this run (the first 16 hex digits; a full table logs no more). */
#define ALL_LOGGED 1024u

/** @brief Whether key is logged already, noting it when it is not (call under mi.lock). */
static bool all_logged(const char *key)
{
    static char seen[ALL_LOGGED][17];
    static uint32_t n;
    for (uint32_t i = 0; i < n; i++)
        if (!strncmp(seen[i], key, 16))
            return true;
    if (n == ALL_LOGGED)
        return true;
    snprintf(seen[n++], sizeof seen[0], "%.16s", key);
    return false;
}

void nvn_mirror_written_all(const char *key, uint32_t stage, uint32_t unmarked)
{
    if (!nvn_mirror_any() || !mirror_owner())
        return;
    pthread_once(&mi_once, mi_init);
    pthread_mutex_lock(&mi.lock);
    if (key && !all_logged(key)) {
        char paths[160];
        snprintf(paths, sizeof paths, "%s%s%s%s%s", unmarked & NVN_UNMARKED_ADDRESS ? " buffer-device-address" : "",
                 unmarked & NVN_UNMARKED_SLOT ? " storage-slot" : "", unmarked & NVN_UNMARKED_POOL ? " pool-table" : "",
                 unmarked & NVN_UNMARKED_SEGMENT ? " segment" : "",
                 unmarked & ~(NVN_UNMARKED_ADDRESS | NVN_UNMARKED_SLOT | NVN_UNMARKED_POOL | NVN_UNMARKED_SEGMENT)
                     ? " unknown"
                     : unmarked ? "" : " unrecorded (a table from before the record named them)");
        rl_log(RL_LOG_WARN, "nvn",
               "program %s stage %u stores and atomics through built addresses without page marks (paths:%s): every "
               "mirror is read back after each of its batches; %s",
               key, stage, paths,
               unmarked & NVN_UNMARKED_SEGMENT ? "the host has no buffer device address to reach the written-page bitmap"
                                               : "its table was translated for a device that does not mirror guest "
                                                 "memory (guestMemoryMirrored false in table.device)");
    }
    for (uint32_t i = 0; i < mi.n; i++) {
        if (grow((void **)&mi.pending, mi.npending, &mi.cappending, sizeof *mi.pending))
            mi.pending[mi.npending++] = (span){ mi.v[i], 0, mi.v[i]->size, true, NVN_MW_ALL };
        mi.why.noted[NVN_MW_ALL] += mi.v[i]->size;
    }
    mi.stat_all_calls++;
    mi.all_now = true;
    pthread_mutex_unlock(&mi.lock);
}

void nvn_mirror_all_stats(uint64_t *calls, uint64_t *batches, uint64_t *read)
{
    *calls = __atomic_load_n(&mi.stat_all_calls, __ATOMIC_RELAXED);
    *batches = __atomic_load_n(&mi.stat_all_batches, __ATOMIC_RELAXED);
    *read = __atomic_load_n(&mi.stat_all_read, __ATOMIC_RELAXED);
}

bool nvn_mirror_guest(uint64_t guest, uint64_t size)
{
    if (!nvn_mirror_any() || !size)
        return false;
    if (!nvn_vk_range_worker())
        pthread_once(&mi_once, mi_init);
    pthread_mutex_lock(&mi.lock);
    bool in = false;
    for (uint32_t i = 0; i < mi.n && !in; i++)
        in = guest < mi.v[i]->guest + mi.v[i]->size && mi.v[i]->guest < guest + size;
    pthread_mutex_unlock(&mi.lock);
    return in;
}

/** @brief Makes pages_dev, the device-local bitmap programs mark, and returns its device address, 0 on failure. */
static uint64_t device_bitmap(void)
{
    VkBufferCreateInfo bci = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                               .size = WRITTEN_PAGE_BITS / 8,
                               .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT |
                                        VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT };
    if (VK(vkCreateBuffer)(g.dev, &bci, NULL, &mi.pages_dev) != VK_SUCCESS)
        return 0;
    VkMemoryRequirements req;
    VK(vkGetBufferMemoryRequirements)(g.dev, mi.pages_dev, &req);
    int32_t t = nvn_vk_mem_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    VkMemoryAllocateFlagsInfo fl = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO,
                                     .flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT };
    VkMemoryAllocateInfo mai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                                 .pNext = &fl,
                                 .allocationSize = req.size,
                                 .memoryTypeIndex = (uint32_t)t };
    if (t < 0 || VK(vkAllocateMemory)(g.dev, &mai, NULL, &mi.pages_dev_mem) != VK_SUCCESS ||
        VK(vkBindBufferMemory)(g.dev, mi.pages_dev, mi.pages_dev_mem, 0) != VK_SUCCESS)
        return 0;
    VkBufferDeviceAddressInfo ai = { .sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO, .buffer = mi.pages_dev };
    return VK(vkGetBufferDeviceAddress)(g.dev, &ai);
}

uint64_t nvn_mirror_written_pages_address(void)
{
    /* Made even with no mirror: a table translated for a mirroring host marks pages from any program that stores
     * through a pointer, and a mark through address 0 faults on the device. */
    uint64_t made = __atomic_load_n(&mi.pages_gpu, __ATOMIC_ACQUIRE);
    if (made)
        return made;
    if (NVN_OWNER("make the mirror pages bitmap"))
        return 0;
    pthread_once(&mi_once, mi_init);
    pthread_mutex_lock(&mi.lock);
    if (!mi.pages_gpu && g.ok) {
        VkBufferCreateInfo bci = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                                   .size = WRITTEN_PAGE_BITS / 8,
                                   .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT };
        VkMemoryRequirements req = { 0 };
        int32_t t = -1;
        if (VK(vkCreateBuffer)(g.dev, &bci, NULL, &mi.pages_buf) == VK_SUCCESS) {
            VK(vkGetBufferMemoryRequirements)(g.dev, mi.pages_buf, &req);
            t = nvn_vk_mem_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                                        VK_MEMORY_PROPERTY_HOST_COHERENT_BIT |
                                                        VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
            if (t < 0)
                t = nvn_vk_mem_type(req.memoryTypeBits,
                                    VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        }
        VkMemoryAllocateInfo mai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                                     .allocationSize = req.size,
                                     .memoryTypeIndex = (uint32_t)t };
        void *p = NULL;
        if (t >= 0 && VK(vkAllocateMemory)(g.dev, &mai, NULL, &mi.pages_mem) == VK_SUCCESS &&
            VK(vkBindBufferMemory)(g.dev, mi.pages_buf, mi.pages_mem, 0) == VK_SUCCESS &&
            VK(vkMapMemory)(g.dev, mi.pages_mem, 0, VK_WHOLE_SIZE, 0, &p) == VK_SUCCESS) {
            memset(p, 0, WRITTEN_PAGE_BITS / 8);
            mi.pages_map = p;
            uint64_t dev = device_bitmap();
            if (dev) {
                mi.pages_fresh = true;
                __atomic_store_n(&mi.pages_gpu, dev, __ATOMIC_RELEASE);
            } else {
                rl_log(RL_LOG_ERROR, "nvn", "cannot make the written-page bitmap in device memory");
            }
        } else {
            rl_log(RL_LOG_ERROR, "nvn", "cannot make the written-page bitmap");
        }
    }
    uint64_t a = mi.pages_gpu;
    pthread_mutex_unlock(&mi.lock);
    return a;
}

bool nvn_mirror_marks_take(void (*each)(uint64_t gpu_page, void *user), void *user)
{
    pthread_once(&mi_once, mi_init);
    pthread_mutex_lock(&mi.lock);
    uint32_t *bits = mi.pages_map ? malloc(WRITTEN_PAGE_BITS / 8) : NULL;
    if (mi.pages_map) {
        if (!bits || rl_vkdev_read_begin(NULL, NULL) != RLVK_SUCCESS) {
            free(bits);
            pthread_mutex_unlock(&mi.lock);
            return false;
        }
        for (uint32_t w = 0; w < WRITTEN_PAGE_BITS / 32; w++)
            bits[w] = __atomic_exchange_n(&mi.pages_map[w], 0u, __ATOMIC_ACQ_REL);
        rl_vkdev_read_end();
    }
    for (uint32_t w = 0; bits && w < WRITTEN_PAGE_BITS / 32; w++) {
        uint32_t v = bits[w];
        for (; v; v &= v - 1)
            each((uint64_t)w * 32u + (uint64_t)__builtin_ctz(v), user);
    }
    free(bits);
    pthread_mutex_unlock(&mi.lock);
    return true;
}

void nvn_mirror_written_marked(void)
{
    if (!nvn_mirror_any() || !mirror_owner())
        return;
    pthread_once(&mi_once, mi_init);
    pthread_mutex_lock(&mi.lock);
    mi.marked = true;
    pthread_mutex_unlock(&mi.lock);
}

/**
 * @brief Notes as written the mirror pages whose bit the batch set in the bitmap, and clears it. A bit stands for every
 * page whose GPU page number is equal modulo the bitmap's size, so a page can be noted that the batch did not write;
 * the readback copies only the bytes that differ.
 */
static void note_marked_pages(void)
{
    uint32_t *bits = nvn_vk_snapshot(mi.pages_map, WRITTEN_PAGE_BITS / 8);
    if (!bits)
        rl_stop("nvn", "cannot capture the committed mirror write bitmap");
    /* compared only as the batch's own wait lands it; an early landing (readback_change) has no batch named */
    bool proof = nvn_vk_wr_proof_on() && nvn_vk_wr_proof_seq(), anywhere = false;
    uint64_t marked = 0, outside = 0, first_out = 0;
    for (uint32_t i = 0; i < mi.n; i++) {
        mirror *m = mi.v[i];
        uint64_t run = 0, run_len = 0;
        const uint64_t base = m->gpu / PAGE, np = (m->size + PAGE - 1) / PAGE;
        for (uint64_t k = 0; k < np; k++) {
            uint64_t b = (base + k) & (WRITTEN_PAGE_BITS - 1);
            uint32_t v = bits[b / 32] >> (b % 32);
            if (!v) {
                k += 31 - b % 32;
                continue;
            }
            k += (uint64_t)__builtin_ctz(v);
            if (k >= np)
                break;
            const uint64_t off = k * PAGE;
            const bool set = true;
            if (proof) {
                uint64_t lo = m->guest + off, hi = lo + (m->size - off < PAGE ? m->size - off : PAGE);
                marked++;
                if (!nvn_vk_wr_predicted(lo, hi, &anywhere) && !outside++)
                    first_out = lo;
            }
            if (set && run_len && run + run_len == off) {
                run_len += PAGE;
            } else if (set) {
                if (run_len && grow((void **)&mi.pending, mi.npending, &mi.cappending, sizeof *mi.pending)) {
                    mi.pending[mi.npending++] = (span){ m, run, run_len, false, NVN_MW_MARKED };
                    mi.why.noted[NVN_MW_MARKED] += run_len;
                }
                run = off;
                run_len = PAGE;
            }
            mi.stat_marked_pages += set;
        }
        if (run_len) {
            if (run + run_len > m->size)
                run_len = m->size - run;
            if (grow((void **)&mi.pending, mi.npending, &mi.cappending, sizeof *mi.pending))
                mi.pending[mi.npending++] = (span){ m, run, run_len, false, NVN_MW_MARKED };
            mi.why.noted[NVN_MW_MARKED] += run_len;
        }
    }
    if (proof && marked)
        rl_log(RL_LOG_INFO, "nvn",
               "write proof: batch %llu%s: %llu pages marked, %llu outside the ranges predicted (first at 0x%llx)",
               (unsigned long long)nvn_vk_wr_proof_seq(), anywhere ? " (may write anywhere)" : "",
               (unsigned long long)marked, (unsigned long long)outside, (unsigned long long)first_out);
    free(bits);
    memset(mi.pages_map, 0, WRITTEN_PAGE_BITS / 8);
}

static int span_cmp(const void *a, const void *b)
{
    const span *x = a, *y = b;
    if (x->m != y->m)
        return x->m < y->m ? -1 : 1;
    return x->off < y->off ? -1 : x->off > y->off;
}

/** @brief Sorts and merges the pending spans of the batch that completes, so each byte is read back once. */
static void coalesce(void)
{
    if (mi.npending < 2)
        return;
    qsort(mi.pending, mi.npending, sizeof *mi.pending, span_cmp);
    uint32_t keep = 0;
    for (uint32_t i = 1; i < mi.npending; i++) {
        span *k = &mi.pending[keep], *s = &mi.pending[i];
        if (s->m == k->m && s->off <= k->off + k->len) {
            if (s->off + s->len > k->off + k->len)
                k->len = s->off + s->len - k->off;
            k->all = k->all || s->all;
        } else {
            mi.pending[++keep] = *s;
        }
    }
    mi.npending = keep + 1;
}

bool nvn_mirror_readback_pending(void)
{
    if (!nvn_vk_range_worker())
        pthread_once(&mi_once, mi_init);
    else if (!__atomic_load_n(&mi_ready, __ATOMIC_ACQUIRE))
        return false;
    pthread_mutex_lock(&mi.lock);
    bool more = mi.cursor < mi.npending || mi.marked || mi.marked_sent;
    pthread_mutex_unlock(&mi.lock);
    return more;
}

/** @brief The length of the piece of segment s at done: up to the end of its mirror unit or of the segment. */
static uint64_t piece_len(const segment *s, uint64_t done)
{
    uint64_t n = PAGE - (s->off + done) % PAGE;
    return n < s->len - done ? n : s->len - done;
}

/**
 * @brief Gives each piece of the recorded segments its base (the file comment): the guest's bytes now, kept as the base
 * while the tracker has the piece's pages clean after the copy (a CPU write to a clean page faults and dirties it
 * before it lands); else the unit's shadow; else none. Without room for the bases, a clean piece is marked BASE_CLEAN
 * and judged at the readback by the CPU stamps alone.
 */
/**
 * @brief On demand, before piece [off, off + n) of m (in one unit) gets its base: an older piece still pending on the
 * unit is chained (the new piece covers it and the page is clean: its landing will write the new base, kind
 * BASE_CHAINED returned) or landed now (cause record), after which the base is taken as for any piece (-1 returned).
 */
static int chain_or_land(mirror *m, uint64_t off, uint64_t n, uint64_t rb)
{
    uint64_t u = off / PAGE, in = off % PAGE, guest = m->guest + off;
    if (!m->sh.pend || !__atomic_load_n(&m->sh.pend[u], __ATOMIC_ACQUIRE))
        return -1;
    if (nvn_track_pend_claim(guest)) {
        pending_unit *unit = &m->pi[u];
        pinfo *p = &unit->last;
        bool chain = __atomic_load_n(&m->sh.pend[u], __ATOMIC_ACQUIRE) && !p->chained && !nvn_track_page_dirty(guest);
        bool covers = in <= p->in && in + n >= (uint64_t)p->in + p->len;
        if (chain && (!covers || unit->count))
            chain = p->bank == mi.rec_bank && (covers || grow((void **)&unit->earlier, unit->count, &unit->capacity,
                                                               sizeof *unit->earlier));
        if (chain) {
            p->chained = true;
            p->next_bank = (uint8_t)mi.rec_bank;
            p->next_rb = (uint32_t)rb;
            p->next_in = (uint16_t)in;
            p->next_len = (uint16_t)n;
        }
        nvn_track_pend_release(guest, false);
        if (chain)
            return BASE_CHAINED;
    }
    nvn_track_pend_land(guest, n, NVN_LAND_RECORD);
    return -1;
}

static void record_bases(void)
{
    mi.nkind = mi.older.nkind;
    mi.rec_stamp = nvn_track_stamp();
    mi.rec_up = mi.up_seq;
    if (!mi.base && !mi.ondemand)
        mi.base = malloc(READBACK);
    uint8_t *bases = mi.ondemand ? (mi.rec_bank >= 0 ? mi.banks[mi.rec_bank].base : NULL) : mi.base;
    const uint8_t *host = rl_mem_base();
    for (uint32_t i = mi.older.nseg; i < mi.nseg; i++) {
        segment *s = &mi.seg[i];
        for (uint64_t done = 0; done < s->len;) {
            uint64_t n = piece_len(s, done), off = s->off + done, guest = s->m->guest + off;
            if (!grow((void **)&mi.kind, mi.nkind, &mi.capkind, 1)) {
                mi.nkind = mi.older.nkind;
                return;
            }
            if (mi.ondemand && chain_or_land(s->m, off, n, s->rb + done) == BASE_CHAINED) {
                mi.kind[mi.nkind++] = BASE_CHAINED;
                done += n;
                continue;
            }
            uint8_t *b = bases ? bases + s->rb + done : NULL;
            if (b)
                memcpy(b, host + guest, n);
            __atomic_thread_fence(__ATOMIC_SEQ_CST);
            bool dirty = nvn_track_page_dirty(guest) || nvn_track_page_dirty(guest + n - 1);
            uint8_t k = b ? BASE_GUEST : BASE_CLEAN;
            if (dirty) {
                const uint8_t *sh = shadow_unit(s->m, off / PAGE, false);
                k = sh && b ? BASE_SHADOW : BASE_NONE;
                if (k == BASE_SHADOW)
                    memcpy(b, sh + off % PAGE, n);
            }
            mi.kind[mi.nkind++] = k;
            done += n;
        }
    }
}

void nvn_mirror_apply_hook(void (*fn)(void)) { mi.apply_hook = fn; }

void nvn_mirror_merge_stats(uint64_t *merged, uint64_t *both, uint64_t *kept, uint64_t *shadow_bytes)
{
    *merged = __atomic_load_n(&mi.stat_merged, __ATOMIC_RELAXED);
    *both = __atomic_load_n(&mi.stat_both, __ATOMIC_RELAXED);
    *kept = __atomic_load_n(&mi.stat_kept, __ATOMIC_RELAXED);
    pthread_once(&mi_once, mi_init);
    pthread_mutex_lock(&mi.lock);
    *shadow_bytes = 0;
    for (uint32_t i = 0; i < mi.n; i++)
        *shadow_bytes += __atomic_load_n(&mi.v[i]->sh.held, __ATOMIC_RELAXED);
    pthread_mutex_unlock(&mi.lock);
}

/**
 * @brief Lands every pending piece of bank b (cause NVN_LAND_REUSE), so its space can be handed out again. Under
 * mi.lock; the landing takes no lock.
 */
static void bank_drain(uint32_t b)
{
    for (uint32_t i = 0; i < mi.n && __atomic_load_n(&mi.banks[b].live, __ATOMIC_ACQUIRE); i++) {
        mirror *m = mi.v[i];
        for (uint64_t u = 0; m->sh.pend && u * PAGE < m->size; u++)
            if (__atomic_load_n(&m->sh.pend[u], __ATOMIC_ACQUIRE) && m->pi[u].last.bank == b)
                nvn_track_pend_land(m->guest + u * PAGE, unit_size(m, u), NVN_LAND_REUSE);
    }
}

/**
 * @brief The bank the next readback copies into, with room (bank size minus its used) for at least a unit: the one
 * last used while it has room; else one with no live piece (reset); else a new one; else the one with the fewest
 * live pieces, drained (cause staging reuse). -1 when no bank can be made.
 */
static int bank_pick(void)
{
    int last = mi.rec_bank;
    if (last >= 0 && mi.banks[last].used + PAGE <= BANK)
        return last;
    for (uint32_t b = 0; b < mi.nbank; b++)
        if (!__atomic_load_n(&mi.banks[b].live, __ATOMIC_ACQUIRE)) {
            mi.banks[b].used = 0;
            return (int)b;
        }
    if (mi.nbank < BANKS) {
        bank *k = &mi.banks[mi.nbank];
        memset(k, 0, sizeof *k);
        k->base = reserve(BANK);
        k->landed = reserve(BANK);
        if (k->base && k->landed && nvn_vk_readback_new(&k->rb, BANK))
            return (int)mi.nbank++;
        unreserve(k->landed, BANK);
        unreserve(k->base, BANK);
        k->base = NULL;
        if (!mi.nbank)
            return -1;
    }
    uint32_t best = 0;
    for (uint32_t b = 1; b < mi.nbank; b++)
        if (mi.banks[b].live < mi.banks[best].live)
            best = b;
    bank_drain(best);
    mi.banks[best].used = 0;
    return (int)best;
}

bool nvn_mirror_defer_inputs(const nvn_store_input *v, uint32_t n, uint64_t seq)
{
    pthread_once(&mi_once, mi_init);
    pthread_mutex_lock(&mi.lock);
    bool ok = mi.gen_sent && mi.landed_gen < mi.live_gen && !mi.marked && !mi.marked_sent &&
              !mi.owe_from && mi.cursor >= mi.npending && n <= 4 * NVN_SLOTS - mi.ninputs;
    if (ok) {
        if (!mi.ninputs)
            mi.input_seq = seq;
        memcpy(mi.inputs + mi.ninputs, v, n * sizeof *v);
        mi.ninputs += n;
    }
    pthread_mutex_unlock(&mi.lock);
    return ok;
}

/** @brief Append when the second batch needs neither the first batch's base bytes nor its staging space.
 * Bitmap chains use a single host bitmap and must still serialize. Under mi.lock. */
static bool appendable(void)
{
    if (mi.ninputs || !mi.ondemand || mi.older.gen || !mi.gen_sent || !mi.rec_fence || !mi.nseg || mi.rec_bank < 0 ||
        mi.owe_from || mi.marked_sent || mi.marked || mi.cursor_off || mi.cursor >= mi.npending)
        return false;
    uint64_t room = BANK - mi.banks[mi.rec_bank].used;
    if (room < PAGE)
        return false;
    uint64_t unit = NVN_VM_HOST_PAGE > PAGE ? NVN_VM_HOST_PAGE : PAGE;
    for (uint32_t i = mi.cursor; i < mi.npending; i++) {
        const span *s = &mi.pending[i];
        uint64_t a = s->m->guest + s->off, n = (s->len + 15) & ~15ull;
        if (n > room || (a / unit <= (mi.rec_hi - 1) / unit && (a + s->len - 1) / unit >= mi.rec_lo / unit))
            return false;
        room -= n;
    }
    return true;
}

bool nvn_mirror_append_readback(VkCommandBuffer cb)
{
    pthread_once(&mi_once, mi_init);
    pthread_mutex_lock(&mi.lock);
    bool ok = appendable();
    if (ok) {
        mi.older.gen = mi.live_gen;
        mi.older.stamp = mi.rec_stamp;
        mi.older.up = mi.rec_up;
        mi.older.nseg = mi.nseg;
        mi.older.nkind = mi.nkind;
        mi.older.fence = mi.rec_fence;
        ok = nvn_mirror_record_readback(cb);
    }
    pthread_mutex_unlock(&mi.lock);
    return ok;
}

bool nvn_mirror_record_readback(VkCommandBuffer cb)
{
    pthread_once(&mi_once, mi_init);
    pthread_mutex_lock(&mi.lock);
    if (mi.cursor == 0 && mi.cursor_off == 0)
        coalesce();
    bool ok = true;
    mi.nseg = mi.older.nseg;
    if (mi.all_now) {
        mi.stat_all_batches++;
        mi.all_now = false;
    }
    if (mi.cursor < mi.npending) {
        /* On demand the copies go to a bank whose pieces wait there until they land; else to the one buffer. */
        VkBuffer dst = NULL;
        uint64_t at = 0, cap = READBACK;
        if (mi.ondemand) {
            mi.rec_bank = bank_pick();
            ok = mi.rec_bank >= 0;
            if (ok) {
                dst = mi.banks[mi.rec_bank].rb.buf;
                at = mi.banks[mi.rec_bank].used;
                cap = BANK;
            }
        } else {
            if (!mi.rb.buf)
                ok = nvn_vk_readback_new(&mi.rb, READBACK);
            dst = mi.rb.buf;
        }
        uint64_t first = at;
        while (ok && mi.cursor < mi.npending && at < cap) {
            /* Preserve the gaps: the guest can have newer bytes there. If growth fails, submit what
             * fits and continue with the next bank, just as when the byte budget runs out. */
            if (!grow((void **)&mi.seg, mi.nseg, &mi.capseg, sizeof *mi.seg)) {
                ok = mi.nseg != 0;
                break;
            }
            span *s = &mi.pending[mi.cursor];
            bool resident;
            uint64_t len = residency_run(s->m, s->off + mi.cursor_off, s->len - mi.cursor_off, &resident);
            if (!resident) {
                mi.cursor_off += len;
                if (mi.cursor_off == s->len) {
                    ++mi.cursor;
                    mi.cursor_off = 0;
                }
                continue;
            }
            if (len > cap - at)
                len = cap - at;
            if (at == first)
                nvn_vk_barrier(cb);
            VkBufferCopy bc = { .srcOffset = s->off + mi.cursor_off, .dstOffset = at, .size = len };
            VK(vkCmdCopyBuffer)(cb, s->m->buf, dst, 1, &bc);
            mi.seg[mi.nseg++] = (segment){ s->m, s->off + mi.cursor_off, len, at };
            mi.stat_read += len;
            mi.why.read[s->cause] += len;
            if (s->all)
                mi.stat_all_read += len;
            /* on demand, a piece keeps its own bytes in the bank: the next one starts on a fresh 16-byte step */
            at += mi.ondemand ? (len + 15) & ~15ull : len;
            if (at > cap)
                at = cap;
            mi.cursor_off += len;
            if (mi.cursor_off == s->len) {
                mi.cursor++;
                mi.cursor_off = 0;
            }
        }
        if (mi.ondemand && mi.rec_bank >= 0)
            mi.banks[mi.rec_bank].used = at;
        if (at != first)
            nvn_vk_barrier(cb);
    }
    record_bases();
    if (mi.marked && mi.pages_dev) {
        nvn_vk_barrier(cb);
        VkBufferCopy bc = { .size = WRITTEN_PAGE_BITS / 8 };
        VK(vkCmdCopyBuffer)(cb, mi.pages_dev, mi.pages_buf, 1, &bc);
        nvn_vk_barrier(cb);
        VK(vkCmdFillBuffer)(cb, mi.pages_dev, 0, VK_WHOLE_SIZE, 0);
        nvn_vk_barrier(cb);
    }
    /* a readback is numbered when it lands anything: copied segments or a page bitmap */
    bool numbered = mi.nseg || (mi.marked && mi.pages_dev);
    if (mi.marked) {
        mi.marked = false;
        mi.marked_sent = true;
    }
    mi.rec_fence = NULL;
    mi.gen_sent = false;
    uint64_t lo = UINT64_MAX, hi = 0;
    for (uint32_t i = 0; i < mi.nseg; i++) {
        uint64_t a = mi.seg[i].m->guest + mi.seg[i].off;
        lo = a < lo ? a : lo;
        hi = a + mi.seg[i].len > hi ? a + mi.seg[i].len : hi;
    }
    __atomic_store_n(&mi.rec_lo, lo, __ATOMIC_RELAXED);
    __atomic_store_n(&mi.rec_hi, hi, __ATOMIC_RELAXED);
    if (numbered)
        __atomic_store_n(&mi.live_gen, ++mi.rec_gen, __ATOMIC_RELEASE);
    /* the marked pages a landed bitmap queued are all in this readback: the chain ends when it lands */
    if (numbered && mi.owe_from && !mi.owe_gen && mi.cursor >= mi.npending) {
        mi.owe_gen = mi.rec_gen;
        __atomic_store_n(&mi.owe_bitmap, false, __ATOMIC_RELEASE);
        __atomic_store_n(&mi.nowed, 0, __ATOMIC_RELEASE);
    }
    __atomic_store_n(&mi.rec_live, mi.nseg != 0, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&mi.lock);
    return ok;
}

void nvn_mirror_readback_sent(VkFence fence)
{
    pthread_once(&mi_once, mi_init);
    pthread_mutex_lock(&mi.lock);
    if (mi.rec_live)
        mi.rec_fence = fence;
    if (fence) {
        mi.rec_seq = mi.rec_seq_next;
        mi.gen_sent = mi.landed_gen < mi.live_gen;
    }
    if (!fence) {
        /* A failed submission does not cancel its predecessor. */
        if (mi.older.gen && rl_vkdev_result(VK(vkWaitForFences)(g.dev, 1, &mi.older.fence, VK_TRUE, UINT64_MAX)) == VK_SUCCESS)
            apply_older();
        memset(&mi.older, 0, sizeof mi.older);
        mi.nseg = 0;
        mi.nkind = 0;
        __atomic_store_n(&mi.rec_live, 0, __ATOMIC_RELEASE);
        __atomic_store_n(&mi.landed_gen, mi.live_gen, __ATOMIC_RELEASE);
        if (!mi.owe_from)
            __atomic_store_n(&mi.settled_gen, mi.live_gen, __ATOMIC_RELEASE);
    }
    pthread_mutex_unlock(&mi.lock);
}

bool nvn_mirror_batch_writes(void (*note)(uint64_t guest, uint64_t size))
{
    pthread_once(&mi_once, mi_init);
    pthread_mutex_lock(&mi.lock);
    for (uint32_t i = mi.older.nseg; i < mi.nseg; i++)
        note(mi.seg[i].m->guest + mi.seg[i].off, mi.seg[i].len);
    /* Pages marked by stores through built addresses are known only when the batch that sent them completes. */
    bool bitmap = mi.marked_sent;
    pthread_mutex_unlock(&mi.lock);
    return bitmap;
}

bool nvn_mirror_lands(void)
{
    pthread_once(&mi_once, mi_init);
    pthread_mutex_lock(&mi.lock);
    bool lands = mi.nseg || mi.marked_sent;
    pthread_mutex_unlock(&mi.lock);
    return lands;
}

bool nvn_mirror_queued(uint64_t guest, uint64_t size)
{
    if (!size)
        size = 1;
    pthread_once(&mi_once, mi_init);
    pthread_mutex_lock(&mi.lock);
    bool in = false;
    for (uint32_t i = mi.cursor; i < mi.npending && !in; i++) {
        const span *p = &mi.pending[i];
        uint64_t skip = i == mi.cursor ? mi.cursor_off : 0, lo = p->m->guest + p->off + skip, n = p->len - skip;
        in = n && lo < guest + size && guest < lo + n;
    }
    pthread_mutex_unlock(&mi.lock);
    return in;
}

/** @brief Readback pieces kept whole so far that were named in the log; the first ones are. */
#define KEPT_LOGGED 32u

/**
 * @brief Lands n readback bytes gpu on guest bytes dst at guest, against the piece's base of kind k (the file
 * comment); a byte the guest changed from the base keeps the guest's value.
 */
static void land_piece(const uint8_t *dst, const uint8_t *gpu, const uint8_t *base, uint8_t k, uint64_t guest, uint64_t n)
{

    if (!memcmp(dst, gpu, n))
        return;
    if (__atomic_load_n(&mi.force, __ATOMIC_ACQUIRE) & NVN_CHECK_FORCE_NO_BASE)
        k = BASE_NONE;
    bool keep_whole = k == BASE_NONE || (k == BASE_CLEAN && nvn_track_cpu_since(guest, n, mi.rec_stamp));
    if (keep_whole) {
        /* The tracker's hook copies every page before its first write, and device writes into a mirror follow a
         * sync, so this is a page dirtied otherwise (a map change, a raced write of the layer's own) or no room for
         * the bases: it should not happen. */
        mi.stat_kept++;
        if (check_mode())
            violation(&mi.chk.dropped_gpu, "a readback piece whose device bytes were dropped (no base to merge with)",
                      guest);
        if (mi.stat_kept <= KEPT_LOGGED)
            rl_log(RL_LOG_WARN, "nvn",
                   "mirror readback: the guest wrote [0x%llx, 0x%llx) before the device's bytes came back and there is "
                   "no copy of its bytes before the batch (it was dirtied without a fault): the guest's bytes are "
                   "kept, the device's dropped%s",
                   (unsigned long long)guest, (unsigned long long)(guest + n),
                   mi.stat_kept == KEPT_LOGGED ? " (the last such line)" : "");
        return;
    }
    nvn_wwatch_note(guest, n, "a mirror readback");
    if (k == BASE_CLEAN || !memcmp(dst, base, n)) {
        nvn_land_bytes(dst, gpu, n);
        mi.stat_down += n;
        return;
    }
    mi.stat_merged++;
    for (uint64_t i = 0; i < n; i++) {
        if (dst[i] != base[i]) {
            mi.stat_both += gpu[i] != base[i];
            continue;
        }
        if (dst[i] != gpu[i]) {
            nvn_land_bytes(dst + i, gpu + i, 1);
            mi.stat_down++;
        }
    }
}

/**
 * @brief Makes the shadow of mirror unit u from the guest's bytes while the tracker has its pages clean (the guest's
 * bytes are then the device's before the batch), as the readback is about to land on it: the landing write dirties
 * the pages, and a readback that follows before the next upload needs the unit's base. NULL when the pages are not
 * clean through the copy or memory is out.
 */
static uint8_t *shadow_clean_unit(mirror *m, uint64_t u)
{
    uint64_t a = m->guest + u * PAGE, n = unit_size(m, u);
    if (nvn_track_page_dirty(a) || nvn_track_page_dirty(a + n - 1))
        return NULL;
    /* Claimed busy through the copy and the check: a fault on the unit meanwhile waits, so it cannot dirty the page
     * (the hook dirties after the unit is settled) and its write cannot land in the copy. */
    uint8_t *st = &m->sh.state[u], want = NVN_SHADOW_NONE;
    if (!__atomic_compare_exchange_n(st, &want, NVN_SHADOW_BUSY, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
        return shadow_unit(m, u, false);
    uint8_t *sh = m->sh.bytes + u * PAGE;
    memcpy(sh, rl_mem_base() + a, n);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    if (nvn_track_page_dirty(a) || nvn_track_page_dirty(a + n - 1)) {
        __atomic_store_n(st, NVN_SHADOW_NONE, __ATOMIC_RELEASE);
        return NULL;
    }
    m->shadow_ver[u] = mi.rec_up;
    __atomic_add_fetch(&m->sh.held, PAGE, __ATOMIC_RELAXED);
    __atomic_store_n(st, NVN_SHADOW_HELD, __ATOMIC_RELEASE);
    return sh;
}

/**
 * @brief On demand: registers piece [off, off + n) of m (one unit) as pending, kind k, its bytes at rb of the
 * recorded bank: an older piece still pending there is superseded by a chained one (it lands whole: the page was no
 * access since the record, so the guest's bytes are its base) or landed first; the unit's held shadow takes the
 * device's bytes now, as a landing would. The caller makes the pages no access (nvn_track_pend_protect).
 */
static void register_piece(mirror *m, uint64_t off, uint64_t n, uint64_t rb, uint8_t k)
{
    uint64_t u = off / PAGE, guest = m->guest + off;
    bank *b = &mi.banks[mi.rec_bank];
    uint8_t *sh = shadow_unit(m, u, false);
    bool refresh_shadow = sh && m->shadow_ver[u] <= mi.rec_up;
    nvn_wwatch_note(guest, n, "a mirror readback (pending until the CPU touches it)");
    if (k != BASE_CHAINED && __atomic_load_n(&m->sh.pend[u], __ATOMIC_ACQUIRE))
        nvn_track_pend_land(guest, n, NVN_LAND_RECORD);
    if (!nvn_track_pend_claim(guest))
        return;
    pending_unit *unit = &m->pi[u];
    pinfo *p = &unit->last;
    if (k != BASE_CHAINED && __atomic_load_n(&m->sh.pend[u], __ATOMIC_ACQUIRE)) {
        /* pending again since the landing above (it cannot be: registrations hold mi.lock): land it once more */
        nvn_track_pend_release(guest, false);
        nvn_track_pend_land(guest, n, NVN_LAND_RECORD);
        if (!nvn_track_pend_claim(guest))
            return;
    }
    if (__atomic_load_n(&m->sh.pend[u], __ATOMIC_ACQUIRE)) {
        if (off % PAGE <= p->in && off % PAGE + n >= (uint64_t)p->in + p->len) {
            __atomic_sub_fetch(&mi.banks[p->bank].live, 1, __ATOMIC_ACQ_REL);
            __atomic_add_fetch(&mi.chk.superseded_bytes, p->len, __ATOMIC_RELAXED);
        } else {
            p->chained = false;
            unit->earlier[unit->count++] = *p;
        }
        k = BASE_WHOLE;
    } else if (k == BASE_CHAINED) {
        /* the older piece landed after the record and wrote this piece's base */
        k = BASE_GUEST;
    }
    *p = (pinfo){ .rb = (uint32_t)rb, .in = (uint16_t)(off % PAGE), .len = (uint16_t)n, .bank = (uint8_t)mi.rec_bank,
                  .kind = k, .refresh_shadow = refresh_shadow };
    __atomic_add_fetch(&b->live, 1, __ATOMIC_ACQ_REL);
    __atomic_add_fetch(&mi.chk.registered_bytes, n, __ATOMIC_RELAXED);
    __atomic_store_n(&m->sh.pend[u], 1, __ATOMIC_RELEASE);
    nvn_track_pend_release(guest, true);
}

/**
 * @brief Whether a piece at guest of m can wait as pending: the tracker gives m shadow slots and the guest may write
 * the page.
 */
static bool can_pend(const mirror *m, uint64_t guest)
{
    return mi.ondemand && mi.rec_bank >= 0 && m->shadowed && m->sh.pend && nvn_vm_host_writable(guest);
}

/**
 * @brief Lands readback piece [off, off + n) of m (one unit) in guest memory now: n device bytes src on guest bytes
 * dst, against its base of kind k; the unit's shadow follows the device (see the file comment).
 */
/** @brief A piece for land_at: its device bytes, base and kind, guest address and length. */
typedef struct land_job {
    const uint8_t *src, *base;
    uint64_t guest, n;
    uint8_t k;
} land_job;

/** @brief Lands the piece of job (a land_job) at dst, its place in the guest page (nvn_track_write_quiet). */
static void land_at(const uint8_t *dst, void *job)
{
    const land_job *j = job;
    land_piece(dst, j->src, j->base, j->k, j->guest, j->n);
}

static void land_now(mirror *m, uint64_t off, uint64_t n, const uint8_t *dst, const uint8_t *src, const uint8_t *base,
                     uint8_t k)
{
    if (!memcmp(dst, src, n))
        return;
    uint64_t u = off / PAGE;
    uint8_t *sh = shadow_unit(m, u, false);
    if (!sh && k == BASE_GUEST)
        sh = shadow_clean_unit(m, u);
    uint64_t down = mi.stat_down;
    /* The device holds these bytes: written past the tracker, a clean page stays clean and is not uploaded again
     * (written in place, its fault dirtied the page and its group, and the next sync sent them back to the device). */
    land_job j = { src, base, m->guest + off, n, k };
    if (!nvn_track_write_quiet(m->guest + off, land_at, &j)) {
        land_piece(dst, src, base, k, m->guest + off, n);
        nvn_notify_write(m->guest + off, n, NVN_WRITE_LANDING, NULL);
    }
    if (mi.stat_down != down)
        rl_gpumem_count(RL_GPUMEM_READBACK_BYTES, mi.stat_down - down);
    /* The landing's own write can fault and make the shadow (with the bytes before it): it follows the device too,
     * unless an upload recorded after this readback wrote the unit since. */
    if (!sh)
        sh = shadow_unit(m, u, false);
    if (sh && m->shadow_ver[u] <= mi.rec_up)
        memcpy(sh + off % PAGE, src, n);
}

/** @brief Mirror units a window of land_window takes at most (within the run scratch's 72 host pages). */
#define WINDOW 64u
/**
 * @brief Unchanged pieces in a row after which land_window ends its window: the quiet write moves every host page of
 * a window's range aside (an armed one costs a remap per page), changed or not, so a long unchanged gap is left out.
 */
#define WINDOW_GAP 8u

/** @brief A window's pieces to land (land_window): where each lies in the segment, its kind, and its shadow. */
typedef struct window {
    const segment *s;
    const uint8_t *src;
    uint32_t n;
    uint64_t done[WINDOW], len[WINDOW];
    uint8_t kind[WINDOW];
    uint8_t *sh[WINDOW];
} window;

/** @brief nvn_track_write_quiet_range's fn: lands the window's pieces in [guest, guest + n), now at dst. */
static void land_run(const uint8_t *dst, uint64_t guest, uint64_t n, void *user)
{
    const window *w = user;
    const segment *s = w->s;
    for (uint32_t i = 0; i < w->n; i++) {
        uint64_t at = s->m->guest + s->off + w->done[i];
        if (at < guest || at + w->len[i] > guest + n)
            continue;
        land_piece(dst + (at - guest), w->src + w->done[i], mi.base ? mi.base + s->rb + w->done[i] : NULL, w->kind[i],
                   at, w->len[i]);
    }
}

/**
 * @brief Lands the pieces of segment s from done on, up to WINDOW of them, as land_now does each, with one quiet write
 * over their guest range (an armed run is moved aside once, not a page at a time); returns where the next window
 * starts. A range the quiet write cannot take lands a piece at a time.
 */
static uint64_t land_window(const segment *s, uint64_t done, uint32_t *piece, const uint8_t *dst, const uint8_t *src)
{
    static int gaps_cache;
    static int8_t gaps_ab = -1;
    bool gaps = nvn_flag_on("RELIFT_NVN_RBACK_GAPS", &gaps_cache, &gaps_ab) > 0;
    window w = { .s = s, .src = src };
    mirror *m = s->m;
    uint64_t lo = 0, hi = 0;
    uint32_t same = 0;
    for (; done < s->len && w.n < WINDOW; (*piece)++) {
        uint64_t n = piece_len(s, done);
        uint8_t k = *piece < mi.nkind ? mi.kind[*piece] : BASE_NONE;
        uint64_t off = s->off + done;
        bool differs = k != BASE_DROP && memcmp(dst + done, src + done, n);
        if (!differs && w.n && gaps && ++same > WINDOW_GAP)
            break;
        if (differs) {
            same = 0;
            uint64_t u = off / PAGE;
            uint8_t *sh = shadow_unit(m, u, false);
            if (!sh && k == BASE_GUEST)
                sh = shadow_clean_unit(m, u);
            if (!w.n)
                lo = m->guest + off;
            hi = m->guest + off + n;
            w.done[w.n] = done;
            w.len[w.n] = n;
            w.kind[w.n] = k;
            w.sh[w.n++] = sh;
        }
        done += n;
    }
    if (!w.n)
        return done;
    uint64_t down = mi.stat_down;
    if (!nvn_track_write_quiet_range(lo, hi - lo, land_run, &w)) {
        for (uint32_t i = 0; i < w.n; i++) {
            uint64_t off = s->off + w.done[i];
            land_job j = { src + w.done[i], mi.base ? mi.base + s->rb + w.done[i] : NULL, m->guest + off, w.len[i],
                           w.kind[i] };
            if (!nvn_track_write_quiet(m->guest + off, land_at, &j)) {
                land_piece(dst + w.done[i], j.src, j.base, j.k, j.guest, j.n);
                nvn_notify_write(j.guest, j.n, NVN_WRITE_LANDING, NULL);
            }
        }
    }
    if (mi.stat_down != down)
        rl_gpumem_count(RL_GPUMEM_READBACK_BYTES, mi.stat_down - down);
    for (uint32_t i = 0; i < w.n; i++) {
        uint64_t off = s->off + w.done[i], u = off / PAGE;
        uint8_t *sh = w.sh[i] ? w.sh[i] : shadow_unit(m, u, false);
        if (sh && m->shadow_ver[u] <= mi.rec_up)
            memcpy(sh + off % PAGE, src + w.done[i], w.len[i]);
    }
    return done;
}

/**
 * @brief The bitmap chain's state after readback live_gen landed, with the spans from before (index) on queued by its
 * bitmap (mi.owe_*). Under mi.lock.
 */
static void owe_landed(uint32_t before)
{
    uint64_t gen = mi.live_gen;
    if (mi.owe_gen && gen >= mi.owe_gen && mi.npending == before) {
        mi.owe_from = mi.owe_gen = 0;
        __atomic_store_n(&mi.owe_seq, 0, __ATOMIC_RELEASE);
    }
    if (mi.npending > before) {
        if (!mi.owe_from) {
            mi.owe_from = gen;
            __atomic_store_n(&mi.owe_seq, mi.rec_seq, __ATOMIC_RELEASE);
        }
        mi.owe_gen = 0;
        /* The marked pages are read back later than their bitmap, maybe after the guest wrote them: each clean unit
         * keeps its bytes now (the device's before the batch, as the guest knows them) as its shadow, the base its
         * readback merges a later CPU write against. A unit dirty already and without a shadow has no base. */
        const uint8_t *host = rl_mem_base();
        for (uint32_t i = before; i < mi.npending; i++) {
            mirror *m = mi.pending[i].m;
            for (uint64_t u = mi.pending[i].off / PAGE; u * PAGE < mi.pending[i].off + mi.pending[i].len; u++) {
                uint64_t guest = m->guest + u * PAGE, n = unit_size(m, u);
                if (shadow_unit(m, u, false))
                    continue;
                if (nvn_track_page_dirty(guest) || nvn_track_page_dirty(guest + n - 1)) {
                    mi.stat_owe_nobase++;
                    continue;
                }
                uint8_t *sh = shadow_unit(m, u, true);
                if (sh)
                    memcpy(sh, host + guest, n);
                __atomic_thread_fence(__ATOMIC_SEQ_CST);
                if (nvn_track_page_dirty(guest) || nvn_track_page_dirty(guest + n - 1))
                    mi.stat_owe_nobase++;
            }
        }
        for (uint32_t i = before; i < mi.npending; i++)
            if (grow((void **)&mi.owed, mi.nowed, &mi.capowed, sizeof *mi.owed)) {
                uint64_t lo = mi.pending[i].m->guest + mi.pending[i].off;
                mi.owed[mi.nowed].lo = lo;
                mi.owed[mi.nowed].hi = lo + mi.pending[i].len;
                __atomic_store_n(&mi.nowed, mi.nowed + 1, __ATOMIC_RELEASE);
            }
    }
    __atomic_store_n(&mi.settled_gen, mi.owe_from ? mi.owe_from - 1 : gen, __ATOMIC_RELEASE);
}

uint64_t nvn_mirror_owe_nobase(void) { return __atomic_exchange_n(&mi.stat_owe_nobase, 0, __ATOMIC_RELAXED); }

/** @brief Whether the guest wrote a page of the bitmap chain no readback holds yet. Under mi.lock. */
static bool owed_dirty(void)
{
    for (uint32_t i = 0; i < mi.nowed; i++)
        for (uint64_t a = mi.owed[i].lo / PAGE * PAGE; a < mi.owed[i].hi; a += PAGE)
            if (nvn_track_page_dirty(a))
                return true;
    return false;
}

static void owe_clear(void)
{
    mi.owe_from = mi.owe_gen = 0;
    mi.ninputs = 0;
    __atomic_store_n(&mi.owe_bitmap, false, __ATOMIC_RELEASE);
    __atomic_store_n(&mi.owe_seq, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&mi.nowed, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&mi.settled_gen, mi.live_gen, __ATOMIC_RELEASE);
}

uint64_t nvn_mirror_settled_gen(void) { return __atomic_load_n(&mi.settled_gen, __ATOMIC_ACQUIRE); }

uint64_t nvn_mirror_owe_seq(void) { return __atomic_load_n(&mi.owe_seq, __ATOMIC_ACQUIRE); }

bool nvn_mirror_owed_at(uint64_t guest, uint64_t size)
{
    if (__atomic_load_n(&mi.owe_bitmap, __ATOMIC_ACQUIRE) && nvn_mirror_guest(guest, size))
        return true;
    if (!__atomic_load_n(&mi.nowed, __ATOMIC_ACQUIRE))
        return false;
    if (!nvn_vk_range_worker())
        pthread_once(&mi_once, mi_init);
    else if (!__atomic_load_n(&mi_ready, __ATOMIC_ACQUIRE))
        return false;
    pthread_mutex_lock(&mi.lock);
    bool in = false;
    for (uint32_t i = 0; i < mi.nowed && !in; i++)
        in = mi.owed[i].lo < guest + (size ? size : 1) && guest < mi.owed[i].hi;
    pthread_mutex_unlock(&mi.lock);
    return in;
}

bool nvn_mirror_owes_unrecorded(void)
{
    return __atomic_load_n(&mi.owe_bitmap, __ATOMIC_ACQUIRE) || __atomic_load_n(&mi.nowed, __ATOMIC_ACQUIRE);
}

void nvn_mirror_readback_seq(uint64_t seq) { mi.rec_seq_next = seq; }

bool nvn_mirror_unsent_readback(void)
{
    if (!nvn_vk_range_worker())
        pthread_once(&mi_once, mi_init);
    else if (!__atomic_load_n(&mi_ready, __ATOMIC_ACQUIRE))
        return false;
    pthread_mutex_lock(&mi.lock);
    bool unsent = mi.live_gen > mi.landed_gen && !mi.gen_sent;
    pthread_mutex_unlock(&mi.lock);
    return unsent;
}

bool nvn_mirror_spans_pending(void)
{
    pthread_once(&mi_once, mi_init);
    pthread_mutex_lock(&mi.lock);
    bool more = mi.cursor < mi.npending || mi.marked;
    pthread_mutex_unlock(&mi.lock);
    return more;
}

/** @brief Publish the first count segments under mi.lock. */
static void apply_segments(uint32_t count)
{
    if (!count)
        return;
    /* Read only completed slices: a later batch may be appending to this
     * bank already. No fault, callback or guest store under the reader.
     * Never publish an event for data we couldn't capture. */
    bank *b = mi.ondemand ? &mi.banks[mi.rec_bank] : NULL;
    uint64_t end = mi.seg[count - 1].rb + mi.seg[count - 1].len;
    uint8_t *bytes = b ? b->landed : malloc(end);
    const uint8_t *map = b ? b->rb.map : mi.rb.map;
    if (!bytes || rl_vkdev_read_begin(NULL, NULL) != RLVK_SUCCESS)
        rl_stop("nvn", "cannot capture committed mirror readback bytes");
    for (uint32_t i = 0; i < count; i++) {
        const segment *s = &mi.seg[i];
        memcpy(bytes + s->rb, map + s->rb, s->len);
    }
    rl_vkdev_read_end();
    /* the readback is the layer's own write: an exactly watched page it opens is armed again after it */
    bool was = nvn_watch_internal(true);
    uint64_t faults0, starts;
    nvn_watch_stats(&faults0, &starts);
    uint32_t piece = 0;
    for (uint32_t i = 0; i < count; i++) {
        segment *s = &mi.seg[i];
        const uint8_t *dst = rl_mem_base() + s->m->guest + s->off;
        const uint8_t *src = bytes + s->rb;
        if (mi.ondemand) {
            bool pended = false;
            for (uint64_t done = 0, n; done < s->len; done += n, piece++) {
                n = piece_len(s, done);
                uint64_t off = s->off + done;
                uint8_t k = piece < mi.nkind ? mi.kind[piece] : BASE_NONE;
                if (k == BASE_DROP)
                    continue;
                if (can_pend(s->m, s->m->guest + off)) {
                    register_piece(s->m, off, n, s->rb + done, k);
                    pended = true;
                    continue;
                }
                /* lands now, as without the setting (a chained base was never written: none) */
                nvn_track_pend_land(s->m->guest + off, n, NVN_LAND_RECORD);
                land_now(s->m, off, n, dst + done, src + done, mi.banks[mi.rec_bank].base + s->rb + done,
                         k == BASE_CHAINED ? BASE_NONE : k);
            }
            /* Debug/compatibility mode: leave committed guest bytes readable until explicit invalidation. */
            if (pended && !nvn_mirror_land_at_invalidate())
                nvn_track_pend_protect(s->m->guest + s->off, s->len);
            continue;
        }
        for (uint64_t done = 0; done < s->len;)
            done = land_window(s, done, &piece, dst, src);
    }
    if (!b)
        free(bytes);
    uint64_t faults1;
    nvn_watch_stats(&faults1, &starts);
    mi.why.land_faults += faults1 - faults0;
    nvn_watch_rearm_layer_opened();
    nvn_watch_internal(was);
}

/** @brief Publish the older generation before any later bytes or event signals. */
static void apply_older(void)
{
    uint64_t stamp = mi.rec_stamp, up = mi.rec_up;
    mi.rec_stamp = mi.older.stamp;
    mi.rec_up = mi.older.up;
    apply_segments(mi.older.nseg);
    mi.rec_stamp = stamp;
    mi.rec_up = up;
    mi.nseg -= mi.older.nseg;
    mi.nkind -= mi.older.nkind;
    memmove(mi.seg, mi.seg + mi.older.nseg, mi.nseg * sizeof *mi.seg);
    if (mi.nkind)
        memmove(mi.kind, mi.kind + mi.older.nkind, mi.nkind);
    uint64_t gen = mi.older.gen;
    memset(&mi.older, 0, sizeof mi.older);
    __atomic_store_n(&mi.settled_gen, gen, __ATOMIC_RELEASE);
    nvn_vk_land_fire_now();
    __atomic_store_n(&mi.landed_gen, gen, __ATOMIC_RELEASE);
}

/** Check the prediction after applying *all* the landing's pieces. No replay slot
 * access from this thread. The device bitmap accumulates marks until its copy;
 * a changed input therefore needs no stall here, just a debt to the next reader. */
static void verify_inputs(void)
{
    for (uint32_t i = 0; i < mi.ninputs; i++) {
        const nvn_store_input *v = &mi.inputs[i];
        nvn_mirror_resolve(v->addr, v->size);
        if (!nvn_watch_cpu_after(v->addr, v->size, v->stamp) && !memcmp(rl_mem_base() + v->addr, v->b, v->size))
            continue;
        mi.marked = true;
        mi.owe_from = mi.live_gen;
        __atomic_store_n(&mi.owe_seq, mi.input_seq, __ATOMIC_RELEASE);
        __atomic_store_n(&mi.owe_bitmap, true, __ATOMIC_RELEASE);
        break;
    }
    mi.ninputs = 0;
}

/** @brief Queue completion covers both generations in order. Under mi.lock. */
static void apply_locked(void)
{
    if (mi.older.gen)
        apply_older();
    apply_segments(mi.nseg);
    mi.nseg = 0;
    mi.nkind = 0;
    if (mi.cursor >= mi.npending) {
        mi.npending = 0;
        mi.cursor = 0;
        mi.cursor_off = 0;
    }
    uint32_t before = mi.npending;
    if (mi.marked_sent && mi.pages_map) {
        mi.marked_sent = false;
        note_marked_pages();
    }
    verify_inputs();
    owe_landed(before);
    mi.rec_fence = NULL;
    /* whoever landed it (the landing thread, a slot's wait, a map change, a mirror's free), the event signals queued
     * behind it are written now, while the memory they point at is the guest's */
    nvn_vk_land_fire_now();
    __atomic_store_n(&mi.rec_live, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&mi.landed_gen, mi.live_gen, __ATOMIC_RELEASE);
}

uint64_t nvn_mirror_recorded_gen(void) { return __atomic_load_n(&mi.live_gen, __ATOMIC_ACQUIRE); }

uint64_t nvn_mirror_landed_gen(void) { return __atomic_load_n(&mi.landed_gen, __ATOMIC_ACQUIRE); }

bool nvn_mirror_land_gen(uint64_t gen)
{
    pthread_once(&mi_once, mi_init);
    if (mi.apply_hook)
        mi.apply_hook();
    pthread_mutex_lock(&mi.lock);
    bool landed = false;
    if (gen && mi.older.gen == gen) {
        apply_older();
        landed = true;
    } else if (mi.gen_sent && mi.live_gen == gen && mi.landed_gen < gen) {
        apply_locked();
        landed = true;
    }
    pthread_mutex_unlock(&mi.lock);
    return landed;
}

void nvn_mirror_apply_readback_gen(uint64_t gen)
{
    pthread_once(&mi_once, mi_init);
    if (mi.apply_hook)
        mi.apply_hook();
    pthread_mutex_lock(&mi.lock);
    if (gen && mi.older.gen == gen)
        apply_older();
    else if (mi.live_gen == gen && mi.landed_gen < gen)
        apply_locked();
    pthread_mutex_unlock(&mi.lock);
}

void nvn_mirror_apply_readback(void)
{
    pthread_once(&mi_once, mi_init);
    if (mi.apply_hook)
        mi.apply_hook();
    pthread_mutex_lock(&mi.lock);
    apply_locked();
    pthread_mutex_unlock(&mi.lock);
}

/**
 * @brief Over the recorded readback's pieces that [addr, addr + size) touches: one on a host page the change takes
 * away whole (content not RL_VM_KEEP) becomes BASE_DROP, its bytes counted as dropped; whether any other is there,
 * which must land before the change. Under mi.lock.
 */
static bool drop_or_find(uint64_t addr, uint64_t size, int content)
{
    uint64_t hp = NVN_VM_HOST_PAGE, end = addr + size;
    bool keep = false;
    uint32_t piece = 0;
    for (uint32_t i = 0; i < mi.nseg; i++) {
        const segment *s = &mi.seg[i];
        for (uint64_t done = 0, n; done < s->len; done += n, piece++) {
            n = piece_len(s, done);
            uint64_t at = s->m->guest + s->off + done, page = at / hp * hp;
            if (at >= end || at + n <= addr)
                continue;
            if (content != RL_VM_KEEP && piece < mi.nkind && page >= addr && page + hp <= end) {
                if (mi.kind[piece] != BASE_DROP)
                    __atomic_add_fetch(&mi.chk.dropped_bytes, n, __ATOMIC_RELAXED);
                mi.kind[piece] = BASE_DROP;
            } else {
                keep = true;
            }
        }
    }
    return keep;
}

/**
 * @brief The tracker's change function (nvn_track_change_fn; the file comment): before a change over a piece of a
 * readback recorded and not landed, its batch is waited for and the whole readback lands now (the later landing at
 * the batch's wait finds nothing left), or the piece is dropped where its host page goes away. A readback recorded and
 * not yet submitted is waited for until its submit names the fence. A few atomic looks, no lock, when none is recorded
 * or the change is outside the guest range its segments span (the code watch's fault hook makes such changes). The wait
 * holds mi.lock, so the batch's slot cannot be reused (its fence reset) before the landing; the device's progress
 * needs no lock the caller can hold.
 */
static void readback_change(uint64_t addr, uint64_t size, int content)
{
    /* marked pages of a landed bitmap not yet read back (the bitmap chain): a guest change over them waits for the
     * chain; the layer's own changes (internal) are its landings and uploads, which keep the order themselves */
    if (size && nvn_mirror_owes_unrecorded()) {
        bool was = nvn_watch_internal(true);
        nvn_watch_internal(was);
        if (!was && nvn_mirror_owed_at(addr, size))
            nvn_vk_land_for_change();
    }
    if (!size || !__atomic_load_n(&mi.rec_live, __ATOMIC_ACQUIRE) ||
        addr >= __atomic_load_n(&mi.rec_hi, __ATOMIC_RELAXED) ||
        addr + size <= __atomic_load_n(&mi.rec_lo, __ATOMIC_RELAXED))
        return;
    pthread_once(&mi_once, mi_init);
    for (;;) {
        pthread_mutex_lock(&mi.lock);
        if (!mi.rec_live || !drop_or_find(addr, size, content)) {
            pthread_mutex_unlock(&mi.lock);
            return;
        }
        if (mi.rec_fence) {
            if (rl_vkdev_result(VK(vkWaitForFences)(g.dev, 1, &mi.rec_fence, VK_TRUE, UINT64_MAX)) == VK_SUCCESS) {
                apply_locked();
                __atomic_add_fetch(&mi.chk.map_early, 1, __ATOMIC_RELAXED);
                nvn_vk_land_note(NVN_LANDRULE_MAP);
            } else {
                rl_log(RL_LOG_ERROR, "nvn", "the host device failed the batch whose mirror readback a change of the "
                                            "guest map waited for");
            }
            pthread_mutex_unlock(&mi.lock);
            return;
        }
        uint64_t generation = mi.live_gen;
        pthread_mutex_unlock(&mi.lock);
        int depth = hos_lock_drop();
        bool leave = depth && !nvn_core_left();
        if (leave)
            nvn_core_leave();
        bool waiting;
        do {
            rl_host_yield();
            pthread_mutex_lock(&mi.lock);
            waiting = mi.rec_live && mi.live_gen == generation && !mi.rec_fence;
            pthread_mutex_unlock(&mi.lock);
        } while (waiting);
        if (leave)
            nvn_core_return();
        hos_lock_retake(depth);
    }
}

void nvn_mirror_drop_readback(void)
{
    pthread_once(&mi_once, mi_init);
    pthread_mutex_lock(&mi.lock);
    memset(&mi.older, 0, sizeof mi.older);
    mi.rec_fence = NULL;
    __atomic_store_n(&mi.rec_live, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&mi.landed_gen, mi.live_gen, __ATOMIC_RELEASE);
    owe_clear();
    nvn_vk_land_fire_now();
    mi.npending = 0;
    mi.cursor = 0;
    mi.cursor_off = 0;
    mi.nseg = 0;
    mi.nkind = 0;
    mi.all_now = false;
    if (mi.marked_sent && mi.pages_map)
        memset(mi.pages_map, 0, WRITTEN_PAGE_BITS / 8);
    mi.marked_sent = false;
    pthread_mutex_unlock(&mi.lock);
}

void nvn_mirrors_held(uint32_t *n, uint64_t *bytes, uint64_t *staging_bytes)
{
    pthread_mutex_lock(&mi.lock);
    *n = mi.n;
    *bytes = 0;
    for (uint32_t i = 0; i < mi.n; i++)
        *bytes += mi.v[i]->size;
    *staging_bytes = mi.rb.size;
    for (uint32_t i = 0; i < mi.nchunks; i++)
        *staging_bytes += mi.chunks[i].s.size;
    pthread_mutex_unlock(&mi.lock);
}

void nvn_mirror_why_take(nvn_mirror_why *out)
{
    pthread_once(&mi_once, mi_init);
    pthread_mutex_lock(&mi.lock);
    *out = mi.why;
    pthread_mutex_unlock(&mi.lock);
}

void nvn_mirror_stats(uint64_t *up, uint64_t *down, uint64_t *syncs, uint64_t *read, uint64_t *marked)
{
    *read = mi.stat_read;
    *up = mi.stat_up;
    *down = mi.stat_down;
    *syncs = mi.stat_syncs;
    *marked = mi.stat_marked_pages;
}

uint64_t nvn_mirror_staging_made(void) { return mi.stat_chunks; }

const char *nvn_mirror_failure(void) { return mi.fail[0] ? mi.fail : "the device failed"; }

void nvn_mirror_resolve(uint64_t guest, uint64_t size)
{
    if (mi.ondemand)
        nvn_track_pend_land(guest, size, NVN_LAND_SYNC);
}

bool nvn_mirror_on_demand(void) { return mi.ondemand; }

void nvn_mirror_invalidate(uint64_t guest, uint64_t size)
{
    if (size && nvn_mirror_land_at_invalidate())
        nvn_mirror_resolve(guest, size);
}

void nvn_mirror_check_bind(const void *buf, uint64_t guest, uint64_t size)
{
    if (nvn_vk_range_worker())
        return;
    if (!check_mode() || !size)
        return;
    pthread_once(&mi_once, mi_init);
    pthread_mutex_lock(&mi.lock);
    if (by_buf(buf) && nvn_track_dirty_before(guest, size, mi.sync_stamp))
        violation(&mi.chk.stale_bind, "a bind of a mirror range with CPU writes the last sync did not upload", guest);
    pthread_mutex_unlock(&mi.lock);
}

bool nvn_mirror_check_null(const char *what, const char *key, uint32_t stage, uint32_t slot, uint64_t gpu,
                           uint64_t size, const replay *r)
{
    if (nvn_vk_range_worker())
        return false;
    if (!size || !check_mode() || !nvn_mirror_any())
        return false;
    bool null = gpu == 0;
    if (!null && nvn_gpu_mapped(gpu, 1))
        return false;
    char where[300];
    nvn_gpu_describe(gpu, where, sizeof where);
    pthread_once(&mi_once, mi_init);
    pthread_mutex_lock(&mi.lock);
    __atomic_add_fetch(null ? &mi.chk.null_bind : &mi.chk.unmapped_bind, 1, __ATOMIC_RELAXED);
    if (!mi.check_first[0]) {
        snprintf(mi.check_first, sizeof mi.check_first,
                 "the memory check found %s: %s of program %s stage %u slot or c[0] offset 0x%x at GPU 0x%llx+0x%llx "
                 "(submit %llu command %u); the address: %s",
                 null ? "a null bind" : "an unmapped bind", what, key ? key : "-", stage, slot, (unsigned long long)gpu,
                 (unsigned long long)size, (unsigned long long)(r ? r->submit : 0), r ? r->pos : 0, where);
        rl_log(RL_LOG_ERROR, "nvn", "%s", mi.check_first);
    }
    pthread_mutex_unlock(&mi.lock);
    return check_mode() == 2;
}

const char *nvn_mirror_check_first(void) { return mi.check_first; }

void nvn_mirror_check_take(nvn_mirror_check *out)
{
    pthread_once(&mi_once, mi_init);
    pthread_mutex_lock(&mi.lock);
    if (check_mode()) {
        uint64_t pending, open = nvn_track_pend_probe(&pending);
        mi.chk.pending_pages = pending;
        /* Open pending pages are intentional in invalidate mode, not an unresolved landing error. */
        if (!nvn_mirror_land_at_invalidate())
            for (uint64_t k = 0; k < open; k++)
                violation(&mi.chk.unresolved, "a pending page a CPU read reaches without landing", 0);
    }
    for (uint64_t n = nvn_track_pend_map_unlanded(); mi.chk.stale_map < n;)
        violation(&mi.chk.stale_map, "a map or permission change over a pending page that left it pending", 0);
    /* as the eager landing: a piece kept whole while the check was off is not counted */
    uint64_t dropped = __atomic_load_n(&mi.od_dropped, __ATOMIC_ACQUIRE);
    if (!check_mode())
        mi.od_counted = dropped;
    while (mi.od_counted < dropped) {
        mi.od_counted++;
        violation(&mi.chk.dropped_gpu, "a readback piece whose device bytes were dropped (no base to merge with)",
                  __atomic_load_n(&mi.od_dropped_at, __ATOMIC_ACQUIRE));
    }
    mi.chk.inplace = nvn_track_pend_inplace();
    mi.chk.kept = __atomic_load_n(&mi.stat_kept, __ATOMIC_RELAXED);
    *out = mi.chk;
    pthread_mutex_unlock(&mi.lock);
}

void nvn_mirror_check_report(uint64_t frames)
{
    if (!mi.ondemand && !check_mode())
        return;
    static nvn_mirror_check last;
    nvn_mirror_check now;
    nvn_mirror_check_take(&now);
    double f = frames ? (double)frames : 1.0;
    uint64_t land = 0;
    for (int c = 0; c < NVN_LAND_CAUSES; c++)
        land += now.land[c] - last.land[c];
    rl_log(RL_LOG_INFO, "nvn",
           "per present: mirror on demand: %.1f KiB written by the device, %.1f KiB landed in guest memory, %.1f KiB "
           "superseded, %.1f KiB dropped with their pages; %.1f pieces landed (read %.1f, write %.1f, fault %.1f, "
           "sync %.1f, upload %.1f, record %.1f, staging reuse %.1f, free %.1f, map change %.1f); %llu pages pending; "
           "%llu readbacks landed early for a map change; %.1f KiB read from staging for pending shadows",
           (double)(now.registered_bytes - last.registered_bytes) / 1024 / f,
           (double)(now.landed_bytes - last.landed_bytes) / 1024 / f,
           (double)(now.superseded_bytes - last.superseded_bytes) / 1024 / f,
           (double)(now.dropped_bytes - last.dropped_bytes) / 1024 / f, (double)land / f,
           (double)(now.land[NVN_LANDRULE_READ] - last.land[NVN_LANDRULE_READ]) / f,
           (double)(now.land[NVN_LAND_WRITE] - last.land[NVN_LAND_WRITE]) / f,
           (double)(now.land[NVN_LAND_FAULT] - last.land[NVN_LAND_FAULT]) / f,
           (double)(now.land[NVN_LAND_SYNC] - last.land[NVN_LAND_SYNC]) / f,
           (double)(now.land[NVN_LANDRULE_UPLOAD] - last.land[NVN_LANDRULE_UPLOAD]) / f,
           (double)(now.land[NVN_LAND_RECORD] - last.land[NVN_LAND_RECORD]) / f,
           (double)(now.land[NVN_LAND_REUSE] - last.land[NVN_LAND_REUSE]) / f,
           (double)(now.land[NVN_LAND_FREE] - last.land[NVN_LAND_FREE]) / f,
           (double)(now.land[NVN_LANDRULE_MAP] - last.land[NVN_LANDRULE_MAP]) / f, (unsigned long long)now.pending_pages,
           (unsigned long long)now.map_early, (double)(now.pending_shadow_bytes - last.pending_shadow_bytes) / 1024 / f);
    if (check_mode())
        rl_log(now.unresolved || now.stale_upload || now.stale_bind || now.stale_map || now.null_bind ||
                       now.unmapped_bind || now.dropped_gpu
                   ? RL_LOG_ERROR
                   : RL_LOG_INFO,
               "nvn",
               "mem check (totals, all must be 0): %llu pending pages a read reaches, %llu stale uploads, %llu stale "
               "binds, %llu map changes over a pending page, %llu null binds, %llu unmapped binds, %llu device writes "
               "dropped; %llu pages landed "
               "in place, %llu pieces kept whole without a base",
               (unsigned long long)now.unresolved, (unsigned long long)now.stale_upload,
               (unsigned long long)now.stale_bind, (unsigned long long)now.stale_map, (unsigned long long)now.null_bind,
               (unsigned long long)now.unmapped_bind, (unsigned long long)now.dropped_gpu, (unsigned long long)now.inplace,
               (unsigned long long)now.kept);
    last = now;
}

#ifdef NVN_SPEC_CHECK
uint64_t nvn_spec_mirror(void)
{
    uint64_t h = 0;
    SNAP(mi.chk);
    SNAP(mi.check_first);
    return h;
}
#endif
